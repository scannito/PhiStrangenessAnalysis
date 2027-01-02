#pragma once

#include "AnalysisSettings.h"
#include "AnalysisStructures.h"
#include "BinningUtils.h"
#include "CorrelationCalculator.h"
#include "ExtrapConfigManager.h"
#include "ExtrapolationModelFactory.h"
#include "FeedDown.h"
#include "HistogramUtils.h"
#include "IAnalysisTask.h"
#include "IONames.h"
#include "JsonConfigHelpers.h"
#include "Logger.h"
#include "PlotSummaries.h"
#include "RootIOHelpers.h"
#include "SpectrumExtrapolator.h"
#include "TrainConfig.h"

#include "TDirectory.h"
#include "TF1.h"
#include "TFile.h"
#include "TH1.h"
#include "THnSparse.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <format>
#include <initializer_list>
#include <iterator>
#include <map>
#include <memory>
#include <numeric>
#include <optional>
#include <ranges>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Shared logic between CorrelationTask and CorrelationWPDGTask.
// Init() and Run() stay pure virtual: the data source and correlation
// extraction strategy differ enough between derived tasks that forcing
// a shared implementation would just mean flags to switch behavior off.
// Everything else (corrections loading, trend bookkeeping, spectra/extrap
// generation, and Terminate) is identical or near-identical and lives here.
class CorrelationTaskBase : public IAnalysisTask
{
 public:
  void Init(const rapidjson::Value& taskConfig, const AnalysisSettings& globalSettings) override = 0;
  void Run() override = 0;

  void Terminate() override
  {
    Logger::Info("{}: TERMINATING AND CLEANING UP...", GetName());

    const std::vector<std::string> baseLogicalPath = SectionPath();

    // =========================================================================
    // 1. Write Yield Trends, Ratios Extrap/Meas, and Canvases PER SPECIES
    // =========================================================================
    for (size_t pIdx = 0; pIdx < assocParticles.size(); ++pIdx) {
      const std::string& pName = assocParticles[pIdx].name;

      // One directory per particle, split by what the objects are: the spectra on
      // one side, everything that lives on the multiplicity axis on the other. The
      // spectra used to sit flat in the scheme directory while only the trends had a
      // per-particle folder, so a reader had to know the naming convention to tell
      // which spectrum belonged to which species. This makes the layout say it.
      const std::vector<std::string> particlePath = IONames::SpeciesPath(globalCfgs.binningName, SectionDirName(), pName);
      const std::vector<std::string> trendsPath = IONames::TrendsPath(globalCfgs.binningName, SectionDirName(), pName);

      TDirectory* trendsDir = RootIO::MakePath(outputFile.get(), trendsPath);

      // The associated pT binning, with the particle it belongs to rather than
      // encoded in the object name. What it guards is the Trends directory next to
      // it: those are integrals over pT, so a disagreement there does not show up in
      // any axis. See the note by the scheme-level stamps below.
      TDirectory* particleDir = RootIO::MakePath(outputFile.get(), particlePath);
      RootIO::WriteBinningStamp(particleDir, RootIO::kStampPtAssoc, assocParticles[pIdx].binning);
      // What was applied to these spectra (IONames::kAppliedDir).
      RootIO::WriteFacts(RootIO::MakePath(particleDir, {IONames::kAppliedDir}),
                         {{IONames::kAppliedPurity, AppliedPurityKey(assocParticles[pIdx]).value_or(IONames::kNotApplied)},
                          {IONames::kAppliedFeedDown, AppliedFeedDown(pName)}});
      trendsDir->cd();

      // --- Save measured trends ---
      for (size_t yIdx = 0; yIdx < deltaYLimits.size(); ++yIdx) {
        trendsDir->cd();
        h1MultTrends[pIdx][yIdx]->Write(nullptr, TObject::kOverwrite);
      }

      // --- Save extrapolated trends ---
      bool hasExtrapTrend = !h1MultTrendsExtrap.empty() && !h1MultTrendsExtrap[pIdx].empty();
      if (hasExtrapTrend) {
        for (size_t yIdx = 0; yIdx < deltaYLimits.size(); ++yIdx) {
          trendsDir->cd();
          h1MultTrendsExtrap[pIdx][yIdx]->Write(nullptr, TObject::kOverwrite);
        }
      }

      // --- Save Extrapolated/Measured ratios for this species ---
      if (hasExtrapTrend) {
        for (size_t yIdx = 0; yIdx < deltaYLimits.size(); ++yIdx) {
          double dyLimit = deltaYLimits[yIdx];

          std::string ratioName = IONames::Trend(pName, dyLimit, IONames::TrendKind::ExtrapOverMeas);
          std::string title = std::format("Extrap/Measured Contribution {} |#Delta y| < {}; Multiplicity percentile (%); Yield_{{Extrap}} / Yield_{{Meas}}",
                                          pName, BinningUtils::FormatDeltaY(dyLimit));

          std::unique_ptr<TH1> hRatioExtrapMeas = HistogramUtils::MakeRatioHist(h1MultTrendsExtrap[pIdx][yIdx].get(), h1MultTrends[pIdx][yIdx].get(),
                                                                                ratioName, title);

          trendsDir->cd();
          hRatioExtrapMeas->Write(nullptr, TObject::kOverwrite);
        }
      }
    }

    // The binnings this file was produced with. Unlike the provenance below, these
    // ARE a check, and each is here for a reason that comparing axes would not cover.
    //
    // Multiplicity is in the NAMES of the spectra, not an axis of anything being divided
    // (RootIO::RequireMatchingBinningStamp). Trigger pT is integrated away everywhere, so it
    // is not an axis either: two productions summing over different trigger ranges would
    // compare cleanly and mean different things.
    //
    // The associated pT is stamped per particle, next to that particle's objects -
    // see the loop in the section above. It is NOT here, and it is not redundant with
    // RequireSameAxis either: for the spectra it would be, since pT is their X axis,
    // but the TRENDS are integrated over pT and carry multiplicity on theirs, so two
    // productions with different pT binnings would produce trends whose axes agree
    // perfectly and whose contents are integrals over different ranges.
    TDirectory* schemeDir = RootIO::MakePath(outputFile.get(), {globalCfgs.binningName});
    RootIO::WriteBinningStamp(schemeDir, RootIO::kStampMult, multBinning);
    RootIO::WriteBinningStamp(schemeDir, RootIO::kStampPtPhi, ptPhiBinning);

    // Next to the trends and not in their errors: two trends that share the triggers - two species of this
    // task, or the same species in two files divided by each other - share this uncertainty, and a
    // ratio would count it twice where it cancels. Whoever builds a total error adds it, once per class.
    // It could be derived from what is already stored (h2TriggerSignal in the PhiFitTask file, the phi
    // efficiency and hEventLoss in the corrections file), and it is written all the same: it holds choices -
    // which errors enter, the phi efficiency's not, how they combine - that a reader would otherwise have to
    // re-implement outside the framework. The trigger count itself is not written, for the opposite reason:
    // it is those inputs and a sum, with nothing to choose.
    TDirectory* sectionDir = RootIO::MakePath(outputFile.get(), baseLogicalPath);
    sectionDir->cd();
    hNormalisationRelError->Write(nullptr, TObject::kOverwrite);
    // The |dy| limits of this section, for a reader that lists what the file holds.
    RootIO::WriteTable(sectionDir, IONames::kDeltaYLimits, deltaYLimits);

    // The spectra leave this task and, once the trends and ratios move to a task
    // of their own, this is what will say which method produced them. In the section, which is what this run owns:
    // the sections of one file are separate runs (until 15 December 2026 it was the scheme's, the last run's).
    RootIO::WriteProvenance(sectionDir, "", provenance);

    // Last, as the projections are complete: a run that stops halfway leaves a cache section with no stamps, which a
    // reuse refuses, and not one that claims a build it does not hold.
    if (RebuildsProjections())
      StampProjectionCaches();

    // =========================================================================
    // 2. Write Yield Ratios across species (into a dedicated "Ratios" directory)
    // =========================================================================
    if (!requestedRatios.empty()) {
      // Create or access the "Ratios" directory inside Extract1D/2D
      const std::vector<std::string> ratioPath = IONames::RatiosPath(globalCfgs.binningName, SectionDirName());
      TDirectory* ratioDir = RootIO::MakePath(outputFile.get(), ratioPath);

      ratioDir->cd();

      for (const auto& ratioCfg : requestedRatios) {
        const std::string numName = ratioCfg.NumName(), denName = ratioCfg.DenName();
        for (size_t yIdx = 0; yIdx < deltaYLimits.size(); ++yIdx) {
          double dyLimit = deltaYLimits[yIdx];

          std::string ratioMeasName = IONames::ParticleRatio(numName, denName, dyLimit, IONames::TrendKind::Measured);
          std::string ratioMeasTitle = std::format("Measured Ratio; Multiplicity percentile (%);{}", ratioCfg.label);
          const auto numMeas = SumOfTrends(h1MultTrends, ratioCfg.numIdx, yIdx);
          const auto denMeas = SumOfTrends(h1MultTrends, ratioCfg.denIdx, yIdx);
          std::unique_ptr<TH1> hRatioMeas = HistogramUtils::MakeRatioHist(numMeas.get(), denMeas.get(), ratioMeasName, ratioMeasTitle, ratioCfg.factor);

          ratioDir->cd();
          hRatioMeas->Write(nullptr, TObject::kOverwrite);

          std::unique_ptr<TH1> hRatioExtrap{nullptr};
          if (ratioCfg.extrapolated) {
            const auto hNumTrend = SumOfTrends(h1MultTrendsExtrap, ratioCfg.numIdx, yIdx);
            const auto hDenTrend = SumOfTrends(h1MultTrendsExtrap, ratioCfg.denIdx, yIdx);

            std::string ratioExtrapName = IONames::ParticleRatio(numName, denName, dyLimit, IONames::TrendKind::Extrapolated);
            std::string ratioExtrapTitle = std::format("Extrapolated Ratio; Multiplicity percentile (%);{}", ratioCfg.label);
            hRatioExtrap = HistogramUtils::MakeRatioHist(hNumTrend.get(), hDenTrend.get(), ratioExtrapName, ratioExtrapTitle, ratioCfg.factor);

            ratioDir->cd();
            hRatioExtrap->Write(nullptr, TObject::kOverwrite);
          }
        }
      }
    } else {
      Logger::Info("{}: No yield ratios requested. Skipping.", GetName());
    }
    // The ratios of this section, by the sides of their names, for a reader that lists what the file holds.
    std::vector<std::tuple<std::vector<std::string>, std::vector<std::string>>> ratioRows;
    for (const auto& ratioCfg : requestedRatios)
      ratioRows.emplace_back(ratioCfg.num, ratioCfg.den);
    RootIO::WriteTable(sectionDir, IONames::kSpeciesRatios, ratioRows);

    // =========================================================================
    // 3. Close Files, then draw the summaries of this section from the output, as anyone else would read it
    // (PlotSummaries)
    // =========================================================================
    if (outputFile) {
      const std::string fileName = outputFile->GetName();
      outputFile->Close();
      PlotSummaries::WriteInto(fileName, GetName(), {globalCfgs.binningName, SectionDirName()});
    }

    for (auto& file : projectionFiles) {
      file->Close();
    }

    for (auto& file : qaFiles) {
      file->Close();
    }

    Logger::Info("{}: DONE.", GetName());
  }

 protected:
  AnalysisSettings globalCfgs;

  bool applyME{false}, applyExtrapolation{false};
  bool use2DEngine{false};
  // projection_cache: what the projection files give this run. "rebuild" projects the THnSparse and rewrites them (the
  // projections and, in run_mode "optimized", the final signals); "projections" reads the projections and runs the
  // calculator; "signals" reads the final signals and skips it (CorrelationTask in run_mode "optimized" only).
  enum class ProjectionCache { Rebuild,
                               Projections,
                               Signals };
  ProjectionCache projectionCache{ProjectionCache::Rebuild};        // always set from projection_cache, required
  std::optional<AnalysisStructures::CorrectionsConfig> corrections; // Empty: no correction is applied here

  std::unique_ptr<TH1> hEventLoss;

  std::vector<AnalysisStructures::AssocParticleConfig> assocParticles;

  // Filled in Init, written into the spectra file in Terminate
  std::map<std::string, std::string> provenance;
  // What it held when the binnings were resolved (ResolveBinningAndCache), before what does not shape the projections
  // and signals (the extrapolation): written into each rebuilt projection cache in Terminate
  std::map<std::string, std::string> cacheProvenance;
  // Per associated species, the mass window it was kept in online (CheckOnlineMassWindows):
  //  - no map (nullopt): not known, no train configuration (no device read); nothing can be compared.
  //  - a map without the species: the species has no mass window to have (the pion, cut online in n sigma).
  //  - at(name).value empty: known, no window. The device had select...InSigRegion off and counted the pairs at every
  //    mass of the species; a purity, integrated in a window, describes none of those outside it.
  //  - at(name).value filled: known, one window per pT, the fixed one of rangeM...Signal or the one of n widths of the
  //    peak the train wrote; a purity applied to these pairs must have been integrated in it
  //    (CorrelationTask::CheckPurityWindow).
  // at(name).source says where it was read (record, wagon, device), for the messages; the same on every device read,
  // or CheckOnlineMassWindows has stopped the run (TrainConfig::SameOnAllDevices).
  std::optional<std::map<std::string, TrainConfig::Sourced<std::optional<TrainConfig::PtWindows>>>> onlineMassWindows;
  // The phi mass windows the pairs were split into signal and sideband with (CheckOnlineMassWindows), the same on every
  // device read; empty when not known (no train configuration) or for generator-level containers, which have none.
  // Compared by CorrelationTask with the windows of its triggers.
  std::optional<TrainConfig::Sourced<TrainConfig::PhiMassWindows>> onlinePhiMassWindows;
  // The selection the pion pairs were counted with (CheckOnlineMassWindows), the same on every device read; read whenever
  // the pion is analysed, since what corrects it (the map, here or online, the window efficiency, the primary fraction)
  // is compared with it (CheckPionWindowCorrectedOnce, CheckOnlinePionWindow, CheckPrimaryFractionSelection). Empty when
  // the pion is not analysed, when not known (no train configuration), or for generator-level containers.
  std::optional<TrainConfig::Sourced<TrainConfig::PionSelection>> onlinePionSelection;
  // The cuts of the phi and of each associated species but the pion in the pairs, by name (CheckOnlineMassWindows), the
  // same on every device read; a species is missing when they are not known, and all are for generator-level containers.
  // Compared with those stamped in the files of the triggers, the maps and the purities (RequirePairsCuts).
  std::map<std::string, TrainConfig::CandidateCuts> onlineCuts;
  std::vector<AnalysisStructures::LoadedAssocData> loadedDataCollection;

  // Read from the input files in Init(), never from the configuration
  std::vector<double> multBinning;
  std::vector<double> ptPhiBinning;

  std::map<std::string, AnalysisStructures::LoadedCorrections> correctionCollection;

  // Always set from their required keys at Init: initialised only so that they are never indeterminate, not defaults.
  CorrelationCalculator::AxisTarget projectionAxis{CorrelationCalculator::AxisTarget::DeltaY_Y};
  CorrelationCalculator::MENormalization meNormalization{CorrelationCalculator::MENormalization::BinsAtZero};
  std::optional<double> rapidityCut; // of the phi and of the associated particles, from the train (ReadRapidityCut)

  // The particles extrapolated: those with a section in extrapConfig.json, and none when applyExtrapolation is off.
  std::set<std::string> extrapolatedParticles;

  std::vector<std::vector<std::vector<std::unique_ptr<TH1>>>> h1PhiAssocNoPtPhi;

  std::vector<double> deltaYLimits;

  std::vector<std::vector<std::unique_ptr<TH1>>> h1MultTrends;
  std::vector<std::vector<std::unique_ptr<TH1>>> h1MultTrendsExtrap;
  std::unique_ptr<TH1> hNormalisationRelError; // filled in GenerateSpectraAndTrends, written in Terminate

  std::unique_ptr<ExtrapConfigManager> extrapConfigManager;

  std::unique_ptr<TFile> outputFile;
  std::vector<std::unique_ptr<TFile>> projectionFiles;
  std::vector<std::unique_ptr<TFile>> qaFiles;

  std::vector<AnalysisStructures::YieldRatioConfig> requestedRatios;

  // -------------------------------------------------------------------------
  // Hooks for derived-class-specific behavior in Terminate()
  // -------------------------------------------------------------------------
  // Hook for GenerateSpectraAndTrends: returns a purity correction histogram
  // for this particle/multBin, or nullptr if none should be applied.
  // CorrelationTask overrides this; CorrelationWPDGTask leaves the default.
  virtual const TH1* GetPurityHist(const std::string& /*particle*/, int /*multBin*/) const { return nullptr; }
  // The key of the purity GetPurityHist multiplied the spectra of a species by, in every class; none when it did not.
  // Recorded with the spectra (IONames::kAppliedDir). Overridden with GetPurityHist.
  virtual std::optional<std::string> AppliedPurityKey(const AnalysisStructures::AssocParticleConfig& /*assoc*/) const { return std::nullopt; }
  // The file of data_correction_task this task reads, none for a task that reads no purity (the WPDG task)
  virtual std::optional<std::string> PurityFilePath() const { return std::nullopt; }

  // The files maps are read from: mc_correction_task's corrections files, on the MC without trigger and on the WTrigger
  // MC, and data_correction_task's purity file.
  enum class MapFileKind { Corrections,
                           WTriggerCorrections,
                           Purity };
  // The file each correction is read from, the one statement of it: InitCorrections requires the keys by it
  // (MapFilesRead) and LoadCorrections reads by it. The signal and the event loss from the WTrigger MC, measured in
  // events with a phi; the window efficiency and the primary fraction from the file of their source; the efficiency
  // from the corrections file.
  static MapFileKind FileOf(const AnalysisStructures::EfficiencyCorrection&) { return MapFileKind::Corrections; }
  static MapFileKind FileOf(const AnalysisStructures::SignalLossCorrection&) { return MapFileKind::WTriggerCorrections; }
  static constexpr MapFileKind kEventLossFile = MapFileKind::WTriggerCorrections;
  static MapFileKind FileOfSource(AnalysisStructures::CorrectionSource source)
  {
    return source == AnalysisStructures::CorrectionSource::Data ? MapFileKind::Purity : MapFileKind::Corrections;
  }
  static MapFileKind FileOf(const AnalysisStructures::WindowEfficiencyCorrection& correction) { return FileOfSource(correction.source); }
  static MapFileKind FileOf(const AnalysisStructures::PrimaryFractionCorrection& correction) { return FileOfSource(correction.source); }
  static MapFileKind FileOf(const AnalysisStructures::FeedDownCorrection&) { return MapFileKind::Corrections; }
  // The files a configuration's corrections read maps from, so that the key of each is required where read, and only
  // there (InitCorrections)
  static std::set<MapFileKind> MapFilesRead(const AnalysisStructures::CorrectionsConfig& cfg)
  {
    std::set<MapFileKind> files;
    if (cfg.eventLoss)
      files.insert(kEventLossFile);
    auto add = [&](const auto& correction) {
      if (correction)
        files.insert(FileOf(*correction));
    };
    for (const auto& [particle, pc] : cfg.perParticle) {
      add(pc.efficiency);
      add(pc.signalLoss);
      add(pc.windowEfficiency);
      add(pc.primaryFraction);
      add(pc.feedDown);
    }
    return files;
  }
  // A map file, opened with its provenance printed and its multiplicity binning checked; 'where' names it in the
  // messages. 'pionSelectionCompared': its pion stamp compared with the pairs (RequirePairsPionSelection), once for
  // everything stamped with it. Its kind is its key in mapFiles.
  struct MapFile {
    std::unique_ptr<TFile> file;
    std::string path;
    std::string where;
    bool pionSelectionCompared{false};
  };
  // The task that writes a map file of 'kind', for the messages
  static const char* WriterOf(MapFileKind kind) { return kind == MapFileKind::Purity ? "data_correction_task" : "mc_correction_task"; }
  // Each opened the first time it is asked for in Init (MapFileOf), so that a file nothing is read from is not required,
  // and a file read by both LoadCorrections and LoadPurities is opened, and checked, once; released at the end of Init.
  std::map<MapFileKind, MapFile> mapFiles;
  MapFile& MapFileOf(MapFileKind kind)
  {
    auto mapFile = mapFiles.find(kind);
    if (mapFile == mapFiles.end()) {
      // Each kind: its path as declared, and what it is called in the messages
      std::optional<std::string> path;
      const char* what = "";
      switch (kind) {
        case MapFileKind::Corrections:
          path = corrections->file;
          what = "corrections file";
          break;
        case MapFileKind::WTriggerCorrections:
          path = corrections->wtriggerFile;
          what = "WTrigger corrections file";
          break;
        case MapFileKind::Purity:
          path = PurityFilePath();
          what = "purity file";
          break;
      }
      // Required where read when the configuration is parsed: none here is a map read that the parsing did not foresee
      if (!path)
        throw std::runtime_error(std::format("[FATAL] {}: a map is read from the {}, and the configuration declares none.", GetName(), what));
      MapFile opened{RootIO::OpenOrThrow(*path, "READ", GetName()), *path, std::format("{} '{}'", what, *path)};
      RootIO::PrintProvenance(opened.file.get(), globalCfgs.binningName, opened.where);
      RootIO::RequireMatchingBinningStamp(RootIO::FindPath(opened.file.get(), {globalCfgs.binningName}), RootIO::kStampMult,
                                          multBinning, opened.where);
      if (kind != MapFileKind::Purity)
        RequireMCOfKind(opened, kind);
      mapFile = mapFiles.emplace(kind, std::move(opened)).first;
    }
    return mapFile->second;
  }

  // A corrections file holds the maps of one kind of MC, stamped by mc_correction_task (IONames::kPhiTriggeredMC):
  // corrections_file of an MC without the phi trigger, wtrigger_corrections_file of one with it. Swapped, or the same
  // file in both, the signal and event loss would come from the one and the efficiencies from the other, with no error.
  // Unstamped (written before 9 December 2026, or from an MC without a train configuration), a warning.
  void RequireMCOfKind(const MapFile& file, MapFileKind kind) const
  {
    const bool phiTriggered = kind == MapFileKind::WTriggerCorrections;
    const char* key = phiTriggered ? "wtrigger_corrections_file" : "corrections_file";
    const std::optional<bool> stamped = RootIO::TryReadParameter<bool>(RootIO::FindPath(file.file.get(), {globalCfgs.binningName}),
                                                                       IONames::kPhiTriggeredMC, file.where, GetName());
    if (!stamped) {
      Logger::Warn(
        "{}: the {} does not say whether its MC counted only the events with a phi, so it is not checked to be "
        "what '{}' must be. Re-run mc_correction_task on it.",
        GetName(), file.where, key);
      return;
    }
    if (*stamped != phiTriggered) {
      throw std::runtime_error(std::format(
        "[FATAL] {}: '{}' is the {}, whose MC counted {}; it must be of an MC that counted {}. corrections_file is the MC "
        "without trigger, wtrigger_corrections_file the WTrigger one (CLAUDE.md, \"The correction consumers\").",
        GetName(), key, file.where, TrainConfig::DescribePhiTriggered(*stamped), TrainConfig::DescribePhiTriggered(phiTriggered)));
    }
  }

  // Which facts of a pion selection a stamp is compared on: all, or the producer's alone (PionProducerSelection)
  // (the window of a pion map is RequireWindowCorrectedOnce's, and the primary fraction is counted without it)
  enum class PionFacts { All,
                         Producer };
  // A pion selection stamped next to 'what' in the 'where', against that of the pairs, on 'facts'. Different, the run
  // stops: it describes other pions than the pairs hold, by a few percent and silently ("The π"); 'remedy' says what to
  // do. What is not stamped, in a file written before it was (the track cuts 10 December 2026, their pT threshold and the
  // rejection of the other species 23 December), is taken as the pairs': a warning, and re-running 'writer' stamps it.
  void RequirePairsSelection(const TrainConfig::PionSelection& stamped, PionFacts facts, std::string_view what, std::string_view where,
                             std::string_view writer, std::string_view remedy) const
  {
    const TrainConfig::PionSelection& pairs = onlinePionSelection->value;
    TrainConfig::PionProducerSelection known = stamped.producer;
    if (!known.cuts)
      known.cuts = pairs.producer.cuts;
    else if (!known.cuts->minPt)
      known.cuts->minPt = pairs.producer.cuts->minPt;
    if (!known.rejection)
      known.rejection = pairs.producer.rejection;
    const bool all = facts == PionFacts::All;
    auto describe = [&](const TrainConfig::PionSelection& selection) {
      return all ? TrainConfig::DescribePionSelection(selection) : TrainConfig::DescribeProducerSelection(selection.producer);
    };
    if (known != pairs.producer || (all && stamped.window != pairs.window)) {
      throw std::runtime_error(std::format("[FATAL] {}: the {} of the {} was counted with\n  {}\nand the pairs with\n  {} ({}).\n{}",
                                           GetName(), what, where, describe(stamped), describe(pairs), onlinePionSelection->source, remedy));
    }
    if (known != stamped.producer) {
      Logger::Warn(
        "{}: the selection of the {} of the {} does not hold every cut of the pions: what is not stamped is not compared with that "
        "of the pairs. Re-run {}. Stamped: {}.",
        GetName(), what, where, writer, describe(stamped));
    }
    Logger::Info("{}: The {} was counted with the selection of the pairs: {}.", GetName(), what, describe(stamped));
  }

  // The cuts stamped in 'file' against those of the pairs (onlineCuts), for the candidates of 'speciesOfKeys': the species
  // by the key they are stamped with, the particle or the purity key (IONames::OnlineSelectionPath). A cut with another value
  // stops the run, once for the file, naming every one: what was counted there is of other candidates than the pairs
  // hold. A cut on one side only, or a species whose cuts one of the two does not know (written before 23 December 2026,
  // no train configuration), is a warning. 'ofMC': TrainConfig::CompareCuts. The pion has its own (RequirePairsSelection).
  void RequirePairsCuts(TDirectory* file, const std::map<std::string, std::string>& speciesOfKeys, std::string_view where, std::string_view writer, bool ofMC) const
  {
    std::string differing, notCompared;
    std::vector<std::string> compared;
    for (const auto& [key, species] : speciesOfKeys) {
      if (!TrainConfig::FindCutGroup(species))
        continue;
      const auto pairs = onlineCuts.find(species);
      const TrainConfig::CandidateCuts stamped = RootIO::ReadFacts(RootIO::FindPath(file, IONames::OnlineSelectionPath(globalCfgs.binningName, key)));
      if (pairs == onlineCuts.end() || stamped.empty()) {
        notCompared += std::format("\n  {}: not known {}", key, stamped.empty() ? "there" : "for the pairs");
        continue;
      }
      const TrainConfig::CutsComparison comparison = TrainConfig::CompareCuts(stamped, pairs->second, ofMC);
      if (!comparison.differing.empty())
        differing += std::format("\n  {}: {}", key, Logger::Join(comparison.differing));
      if (!comparison.notCompared.empty())
        notCompared += std::format("\n  {}: {}", key, Logger::Join(comparison.notCompared));
      compared.push_back(key);
    }
    if (!differing.empty()) {
      throw std::runtime_error(std::format(
        "[FATAL] {}: the candidates of the {} were selected with other cuts than those of the pairs:{}\n"
        "Run {} on a production with the cuts of the pairs, or read the file of one.",
        GetName(), where, differing, writer));
    }
    if (!notCompared.empty())
      Logger::Warn("{}: cuts of the {} not compared with those of the pairs (re-run {} if they are not stamped):{}", GetName(), where, writer, notCompared);
    else if (!compared.empty())
      Logger::Info("{}: The candidates of the {} were selected with the cuts of the pairs: {}.", GetName(), where, Logger::Join(compared));
  }
  // The same for a map file, whose maps are counted in an MC, but the purities
  void RequirePairsCuts(MapFileKind kind, const std::map<std::string, std::string>& speciesOfKeys)
  {
    const MapFile& from = MapFileOf(kind);
    RequirePairsCuts(from.file.get(), speciesOfKeys, from.where, WriterOf(kind), /*ofMC=*/kind != MapFileKind::Purity);
  }

  // The selection stamped at IONames::CorrectionStampPath of the map file of 'kind', which must be that of the pairs,
  // and known. The pion's window efficiency and its purity as counted are both stamped there, so it is compared once
  // per file; 'what' is what asked.
  void RequirePairsPionSelection(MapFileKind kind, std::string_view what)
  {
    MapFile& from = MapFileOf(kind);
    if (from.pionSelectionCompared) {
      return;
    }
    const bool purityFile = kind == MapFileKind::Purity;
    const char* writer = WriterOf(kind);
    const std::optional<TrainConfig::PionSelection> stamp =
      TrainConfig::ReadPionSelection(from.file.get(), IONames::CorrectionStampPath(globalCfgs.binningName, IONames::CorrectionMap::WindowEfficiency), from.where, writer, GetName());
    if (!stamp) {
      throw std::runtime_error(std::format("[FATAL] {}: the {} has no {} stamped with the selection it was counted with (or no {} at all). Re-run {} with {}.",
                                           GetName(), from.where, what, what,
                                           writer, purityFile ? "'pion_window'" : "'nsigma_window' in the pion's block"));
    }
    RequirePairsSelection(*stamp, PionFacts::All, what, from.where, writer,
                          purityFile ? std::format("Run {} on the production of the pairs, whose train record gives the window.", writer)
                                     : std::format("Set 'nsigma_window' of {} to the window of the pairs, on an MC whose pions were selected like those of the data.", writer));
    from.pionSelectionCompared = true;
  }

  // Trigger yield, with its error, for a given (multBin, ptPhiBin), read by CountTriggers; background
  // ratio, read by RunLegacy(). Every derived task MUST provide GetTriggerSignal;
  // GetTriggerBkgRatio defaults to "no background subtraction" (WPDG's case).
  virtual std::pair<double, double> GetTriggerSignal(int multBin, int ptPhiBin) = 0;
  virtual double GetTriggerBkgRatio(int /*multBin*/, int /*ptPhiBin*/) { return 0.0; }

  // The (multiplicity, trigger pT) axes of whatever container GetTriggerSignal
  // reads from. Asked for as axes and not as a histogram because the two tasks
  // hold different things: a TH2 read from PhiFitTask in one case, a TH3
  // projected in place in the other.
  virtual std::pair<const TAxis*, const TAxis*> TriggerAxes() const = 0;

  // Content, which is the one thing the binning machinery structurally cannot see:
  // an empty histogram has impeccable axes, so every check in this framework passes
  // over it. Both tasks need this and for the same reason - every spectrum is divided
  // by a sum over this container, and if the sum is zero the normalisation is skipped
  // and raw counts are left in an object labelled as a per-trigger yield.
  //
  // It is a call the DERIVED task makes, not something GetUniqueOrThrow does, because
  // whether empty is impossible is a statement about the physics and not about the
  // file. A spectrum of a rare species in a small sample may legitimately be empty; a
  // trigger container may not.
  //
  // Tested on the contents and not on GetEntries(): PhiFitTask fills its trigger
  // matrices with SetBinContent, which leaves fEntries saying nothing about whether
  // any of them is non-zero. GetMaximum/GetMinimum work whichever way it was filled.
  // Not null-checked, like every other helper here that takes a histogram: the callers
  // get theirs from GetUniqueOrThrow, which has already refused a missing object.
  // A guard here would only be able to pass silently on a case that cannot arise.
  static void RequireNonEmptyTrigger(const TH1* trigger, std::string_view what,
                                     std::string_view origin, std::string_view remedy)
  {
    if (trigger->GetMaximum() != 0.0 || trigger->GetMinimum() != 0.0)
      return;

    throw std::runtime_error(std::format(
      "[FATAL] the trigger container {} in '{}' holds nothing but zeros. Its axes and binning are "
      "fine, which is why nothing else objects - but every spectrum is normalised by a sum over "
      "it, so with no triggers the normalisation is skipped and the spectra come out as raw "
      "counts rather than per-trigger yields. {}",
      what, origin, remedy));
  }

  // -------------------------------------------------------------------------
  // Shared JSON parsing for flags common to both derived Init() implementations.
  // Call this first thing from each derived Init().
  // -------------------------------------------------------------------------
  void InitCommonFlags(const rapidjson::Value& taskConfig, const AnalysisSettings& globalSettings)
  {
    globalCfgs = globalSettings;

    applyME = JsonConfig::RequireBool(taskConfig, "apply_mixed_events", GetName());
    applyExtrapolation = JsonConfig::RequireBool(taskConfig, "apply_extrapolation", GetName());

    provenance = RootIO::StartProvenance(JsonConfig::Serialize(taskConfig));

    // Required, as every key a rename left behind (CLAUDE.md, Configuration): it replaced use_projection_cache and
    // use_signal_cache on 27 November 2026, and a configuration still using them stops here by name.
    projectionCache = JsonConfig::RequireEnum<ProjectionCache>(
      taskConfig, "projection_cache",
      {{"rebuild", ProjectionCache::Rebuild}, {"projections", ProjectionCache::Projections}, {"signals", ProjectionCache::Signals}},
      GetName());
    use2DEngine = JsonConfig::RequireBool(taskConfig, "use_2d_engine", GetName());
    // Required, with no default: it changes the numbers (CLAUDE.md, Configuration).
    meNormalization = JsonConfig::RequireEnum<CorrelationCalculator::MENormalization>(
      taskConfig, "me_normalization",
      {{"area", CorrelationCalculator::MENormalization::Area},
       {"bins_at_zero", CorrelationCalculator::MENormalization::BinsAtZero},
       {"bins_at_zero_corrected", CorrelationCalculator::MENormalization::BinsAtZeroCorrected},
       {"fit", CorrelationCalculator::MENormalization::Fit}},
      GetName());
    if (applyME && meNormalization == CorrelationCalculator::MENormalization::BinsAtZero)
      Logger::Warn(
        "{}: me_normalization 'bins_at_zero' takes the mean of the bins at zero as the value at zero, and every "
        "yield comes out low (5% with bins of 0.1): it is there to repeat the results made before 2 January 2027.",
        GetName());

    // Required, with no default: it changes the numbers (CLAUDE.md, Configuration).
    using AxisTarget = CorrelationCalculator::AxisTarget;
    projectionAxis = JsonConfig::RequireEnum<AxisTarget>(taskConfig, "projection_axis",
                                                         {{"delta_phi", AxisTarget::DeltaPhi_X}, {"delta_y", AxisTarget::DeltaY_Y}},
                                                         GetName());
    // Delta phi is supported in principle, the 2D engine projects on it, but a spectrum in Delta phi has never been
    // defined: each cell is integrated over |x| < delta_y_limits and GenerateSpectraAndTrends divides by 2 * limit, the
    // Delta y acceptance. Refused in every engine until that is decided (DESIGN_NOTES.md section 6, "Spectra in Delta
    // phi: to be looked at"; the owner, 30 October 2026); Supports, below, is the engine's rule once it is lifted.
    if (projectionAxis == AxisTarget::DeltaPhi_X)
      throw std::runtime_error(std::format(
        "[FATAL] {}: projection_axis 'delta_phi' is not supported yet: the spectra are integrated over |x| < "
        "delta_y_limits and normalised as for Delta y, which has no meaning in Delta phi. See DESIGN_NOTES.md "
        "section 6, \"Spectra in Delta phi: to be looked at\".",
        GetName()));
    Logger::Info("{}: Physics projection axis set to {}.",
                 GetName(), (projectionAxis == AxisTarget::DeltaPhi_X ? "Delta Phi (X)" : "Delta Y (Y)"));

    if (auto yieldRatios = JsonConfig::TryArray(taskConfig, "yield_ratios", GetName())) {
      int idx = 0;
      for (const auto& r : *yieldRatios) {
        // The index is in the context because the entries have no name of their
        // own: without it a missing key only says "somewhere in yield_ratios".
        const std::string ctx = std::format("{} yield_ratios[{}]", GetName(), idx++);
        JsonConfig::RequireKnownKeys(r, {"numerator", "denominator", "factor", "label"}, ctx);

        AnalysisStructures::YieldRatioConfig ratio;
        ratio.num = ReadRatioSide(r, "numerator", ctx);
        ratio.den = ReadRatioSide(r, "denominator", ctx);
        ratio.factor = JsonConfig::RequireDouble(r, "factor", ctx);
        if (!(ratio.factor > 0.0))
          throw std::runtime_error(std::format("[FATAL] {}: 'factor' is {:g}; a ratio of yields needs a positive one.", ctx, ratio.factor));
        const std::string plain = std::format("{}/{}", ratio.NumName(), ratio.DenName());
        ratio.label = JsonConfig::OptionalString(r, "label", ratio.factor == 1.0 ? plain : std::format("{:g}#times{}", ratio.factor, plain), ctx);
        requestedRatios.push_back(ratio);
      }
    }

    // Required, with no default: the windows every spectrum and trend is integrated over (CLAUDE.md, Configuration).
    // Empty would meet "required" and compute nothing, with no error.
    deltaYLimits = JsonConfig::ReadNumberArray(JsonConfig::RequireArray(taskConfig, "delta_y_limits", GetName()),
                                               "delta_y_limits", GetName());
    if (deltaYLimits.empty())
      throw std::runtime_error(std::format("[FATAL] {}: 'delta_y_limits' is empty: no spectrum would be built.", GetName()));
    // A limit the object names cannot hold stops here, before the projections, and not at the first name written
    for (double dyLimit : deltaYLimits)
      (void)IONames::DyTag(dyLimit);
  }

  // -------------------------------------------------------------------------
  // Which engine of CorrelationCalculator runs, decided once. A task says whether this run goes through
  // RunOptimized (CorrelationTask in run_mode "optimized"), which builds the engine use_2d_engine asks for and
  // writes and reads the final signals of projection_cache "signals"; RunLegacy, which the WPDG task always runs,
  // builds the 1D one and has no final signals. Everything that depends on the engine - the calculators,
  // SectionDirName, the checks below - asks Engine2D().
  // -------------------------------------------------------------------------
  virtual bool RunsOptimized() const { return false; }
  bool Engine2D() const { return use2DEngine && RunsOptimized(); }

  // Whether the containers read are ones the train can weight with the efficiency: not those at generator level (the
  // WPDG task with is_pure_gen, filled by processMCGenClosure... without any weight), which nothing online corrects
  // whatever the train's options, and which no efficiency must correct here either.
  virtual bool ReadsOnlineWeightedContainers() const { return true; }

  // Whether the pion pairs read can hold secondary pions, which the primary fraction removes: those of the data. Not
  // those of the WPDG task, whose pions are the true primary ones in both of its modes (pion-track-producer fills
  // pionTracksMcReco with the primaries alone, and the generated ones are primary), so that nothing is to remove there.
  virtual bool PairsHoldSecondaries() const { return true; }

  // Whether a particle was weighted online, and by which train or file that is known.
  struct OnlineWeighting {
    bool weighted;
    std::string source;
  };

  // The particles of the analysis: the trigger and the associated species.
  std::vector<std::string> AnalysedParticles() const
  {
    std::vector<std::string> particles{"Phi"};
    for (const auto& p : assocParticles)
      particles.push_back(p.name);
    return particles;
  }

  // The inputs of the associated-particle containers, by role: the same event, and the mixed event when it is applied.
  // One table for the loading and for the online check, so that a role is read from the same keys in both.
  struct AssocInput {
    const char* fileKey;
    const char* basePathKey;
    const char* role;
  };

  std::vector<AssocInput> AssocInputs() const
  {
    std::vector<AssocInput> inputs{{"input_data_file", "base_path_data", "data"}};
    if (applyME)
      inputs.push_back({"input_me_file", "base_path_me", "mixed_event"});
    return inputs;
  }

  // The options of CorrelationCalculator, from the task's switches, built once for both run modes: a switch added to
  // Options and set in one place only would stay off in the other. doMoreQA is CorrelationTask's alone.
  CorrelationCalculator::Options CalculatorOptions(bool doMoreQA = false) const
  {
    return {.applyME = applyME, .readProjectionCache = !RebuildsProjections(), .engine2D = Engine2D(), .doMoreQA = doMoreQA, .meNormalization = meNormalization, .rapidityCut = rapidityCut, .projectionAxis = projectionAxis};
  }

  // The settings that need what this run will not do: projection_cache "signals", whose final signals only RunOptimized
  // writes and reads (with RunLegacy it was ignored in silence until 27 November 2026), and the engine settings. Both of
  // these used to pass in silence:
  // use_2d_engine true where only the 1D engine runs (the results went under
  // "Extract2D"), and projection_axis "delta_phi" with the 1D engine, which projects on Delta y
  // only and gave Delta y spectra (Delta phi in the 1D engine is open: DESIGN_NOTES.md section 6). Delta phi is, for
  // now, refused in every engine before this, in InitCommonFlags.
  // Refused at Init, before any data is loaded.
  void RequireEngineSettingsSupported() const
  {
    if (projectionCache == ProjectionCache::Signals && !RunsOptimized())
      throw std::runtime_error(std::format(
        "[FATAL] {}: projection_cache 'signals' reads the final signals that run_mode 'optimized' of correlation_task "
        "caches, and this run (run_mode 'legacy', or the WPDG task) has none. Use 'projections'.",
        GetName()));
    if (use2DEngine && !RunsOptimized())
      throw std::runtime_error(std::format(
        "[FATAL] {}: use_2d_engine is true, but this run builds the 1D engine (run_mode 'legacy', "
        "or the WPDG task, which always does). Set it to false, or use run_mode 'optimized' for the 2D engine.",
        GetName()));
    if (!CorrelationCalculator::Supports(Engine2D(), projectionAxis))
      throw std::runtime_error(std::format(
        "[FATAL] {}: projection_axis 'delta_phi' needs the 2D engine (run_mode 'optimized' with "
        "use_2d_engine true); with this configuration the 1D engine runs, and it projects on "
        "Delta y only. See DESIGN_NOTES.md section 6.",
        GetName()));
  }

  // -------------------------------------------------------------------------
  // Shared parsing of "associated_particles". Requires globalCfgs already set.
  // -------------------------------------------------------------------------
  void InitAssocParticles(const rapidjson::Value& taskConfig)
  {
    assocParticles.clear();
    // purity_key only where a purity can be read: in the WPDG task it would be a key that changes nothing. A derived
    // task sets its purity file before calling this (CorrelationTask::Init).
    std::set<std::string> knownKeys{"name", "dir_name", "me_mult"};
    if (PurityFilePath())
      knownKeys.insert("purity_key");

    int idx = 0;
    for (const auto& sp : JsonConfig::RequireArray(taskConfig, "associated_particles", GetName())) {
      // The index is in the context because a missing 'name' leaves nothing else to
      // identify the entry by.
      const std::string ctx = std::format("{} associated_particles[{}]", GetName(), idx++);
      JsonConfig::RequireKnownKeys(sp, knownKeys, ctx);

      std::string particle = JsonConfig::RequireString(sp, "name", ctx);

      // The directory name is derived from the species unless the configuration
      // overrides it - see AssocParticleConfig for the rule. The binning stays
      // empty: it is resolved from the input files in ResolveBinningAndCache(),
      // once the containers are open.
      // me_mult: required, with no default, since it changes the numbers. The shape was found independent of
      // multiplicity in Delta y, with the 1D engine only (DESIGN_NOTES.md section 6).
      const auto& config = assocParticles.emplace_back(particle, RequireMultDependence(sp, "me_mult", ctx), JsonConfig::TryString(sp, "dir_name", ctx),
                                                       JsonConfig::TryString(sp, "purity_key", ctx));
      if (config.meMult == AnalysisStructures::MultDependence::Integrated && Engine2D())
        throw std::runtime_error(std::format(
          "[FATAL] {}: 'me_mult: integrated' is not supported with the 2D engine: the shape of the mixed "
          "event in (Delta phi, Delta y) has not been checked against multiplicity. Use 'me_mult: binned'.",
          ctx));
    }
  }

  // -------------------------------------------------------------------------
  // Shared efficiency loading + extrapolation config setup.
  // Requires assocParticles already populated.
  // -------------------------------------------------------------------------
  // The corrections block parsed, and compared with how the trains ran: right after the associated particles, which is
  // all they need, so that a block that cannot be right stops before the containers are loaded, and so that the train
  // configurations are in the provenance the projection cache writes. triggerPhi: how the triggers' phi was weighted
  // online, when the triggers come from a file of their own (CorrelationTask: phi_fit_task's); the WPDG task's come
  // from its own input, so from the device of its pairs, and it passes nothing.
  void InitCorrectionsAndCheckOnline(const rapidjson::Value& taskConfig, const std::optional<OnlineWeighting>& triggerPhi = std::nullopt)
  {
    InitCorrections(taskConfig);
    const TrainInputs inputs = LoadTrainInputs(taskConfig);
    // The mass windows first: they read the selection of the pion pairs, which CheckOnlineCorrections compares with
    // the online pion map
    CheckOnlineMassWindows(inputs.devices);
    ReadRapidityCut(inputs.devices);
    CheckOnlineCorrections(inputs.devices, triggerPhi);
  }

  void LoadCorrectionsAndExtrapolation(const rapidjson::Value& taskConfig)
  {
    if (corrections)
      LoadCorrections();

    if (applyExtrapolation) {
      std::string extrapFile = JsonConfig::RequireString(taskConfig, "extrapolation_config_file", GetName());
      extrapConfigManager = std::make_unique<ExtrapConfigManager>(extrapFile);

      // Recorded only when extrapolation is on: a file that was not used has no
      // business in the provenance of a result it did not shape.
      provenance["extrap_config"] = JsonConfig::ReadFileText(extrapFile);
      Logger::Info("{}: Extrapolation configuration loaded successfully.", GetName());

      for (const auto& p : assocParticles) {
        if (extrapConfigManager->HasConfig(p.name)) {
          extrapolatedParticles.insert(p.name);
          extrapConfigManager->DeclareCells(p.name, multBinning);
        } else {
          Logger::Info("{}: No extrapolation config found for '{}'. Skipping.", GetName(), p.name);
        }
      }
    }
    if (corrections && corrections->AppliesFeedDownToAny())
      RequireXiForFeedDown();
    ResolveRatios();
  }

  // The feed-down is made from the Xi spectrum of this block and its fit: the Xi must be there, extrapolated, by one
  // function over its whole range.
  void RequireXiForFeedDown() const
  {
    const std::string ctx = std::format("[FATAL] {}: 'feed_down' is made from the Xi spectrum of the block and its fit, and", GetName());
    if (!AssocIndex(IONames::kXiParticle))
      throw std::runtime_error(std::format("{} {} is not among 'associated_particles'.", ctx, IONames::kXiParticle));
    if (!extrapolatedParticles.contains(IONames::kXiParticle))
      throw std::runtime_error(std::format("{} {} is not extrapolated ('apply_extrapolation', and its section in 'extrapolation_config_file').",
                                           ctx, IONames::kXiParticle));
    if (PurityFilePath() && !AppliedPurityKey(assocParticles[*AssocIndex(IONames::kXiParticle)]))
      Logger::Warn("{}: 'feed_down' is made from the Xi spectrum, which is not multiplied by its purity: the background under the Xi peak counts as Xi.", GetName());
    for (int multBin : BinningUtils::BinIndices(multBinning)) {
      const std::string multTag = IONames::MultTag(multBinning, multBin);
      if (extrapConfigManager->GetConfig(IONames::kXiParticle, multTag).high)
        throw std::runtime_error(std::format("{} {} has a second fit for the high side ('high') in {}, which the feed-down does not handle.",
                                             ctx, IONames::kXiParticle, multTag));
    }
  }

  // Every ratio resolved once, here and not where it is written, so that a ratio the block cannot make is said at the
  // start. A species the block does not have: the ratio is skipped. The extrapolated ratio is made only when every
  // species of both sides is extrapolated: a sum or a quotient of full and partial yields is a number that means nothing.
  void ResolveRatios()
  {
    std::vector<AnalysisStructures::YieldRatioConfig> resolved;
    for (auto& r : requestedRatios) {
      std::optional<std::vector<size_t>> numIdx = AssocIndices(r.num);
      std::optional<std::vector<size_t>> denIdx = AssocIndices(r.den);
      if (!numIdx || !denIdx) {
        Logger::Warn("{}: the ratio {}/{} is skipped: one or more of its species are not associated particles of the block.",
                     GetName(), r.NumName(), r.DenName());
        continue;
      }
      r.numIdx = std::move(*numIdx);
      r.denIdx = std::move(*denIdx);
      std::vector<std::string> notExtrapolated;
      for (const auto* side : {&r.num, &r.den})
        std::ranges::copy_if(*side, std::back_inserter(notExtrapolated), [&](const std::string& s) { return !extrapolatedParticles.contains(s); });
      r.extrapolated = notExtrapolated.empty();
      if (applyExtrapolation && !r.extrapolated && std::ssize(notExtrapolated) < std::ssize(r.num) + std::ssize(r.den))
        Logger::Warn("{}: the ratio {}/{} is made measured only: {} not extrapolated.", GetName(), r.NumName(), r.DenName(),
                     IONames::RatioSide(notExtrapolated));
      resolved.push_back(std::move(r));
    }
    requestedRatios = std::move(resolved);
  }

  // -------------------------------------------------------------------------
  // The "corrections" block: parsed once into CorrectionsConfig, after which the task
  // reads the structure and never the JSON. Requires assocParticles already populated.
  // See DESIGN_NOTES.md section 13 for the design and why every rule below exists.
  // -------------------------------------------------------------------------
  void InitCorrections(const rapidjson::Value& taskConfig)
  {
    corrections.reset();

    // Required, with null for none: see RequireObjectOrNull.
    const rapidjson::Value* node = JsonConfig::RequireObjectOrNull(taskConfig, "corrections", GetName());
    if (!node) {
      Logger::Info("{}: No corrections applied here (\"corrections\": null).", GetName());
      return;
    }

    const std::string ctx = std::format("{} corrections", GetName());

    AnalysisStructures::CorrectionsConfig cfg;
    // Outside the block on purpose: set once in the base settings instead of in every block that writes its
    // corrections. Required: it decides whether results that cannot be right are produced at all, and 'warn' is
    // the owner's choice (28 October 2026), so that one map with an empty bin does not stop a run of many blocks.
    cfg.onInvalidBin = JsonConfig::RequireEnum<AnalysisStructures::InvalidBinPolicy>(
      taskConfig, "on_invalid_correction_bin", {{"warn", AnalysisStructures::InvalidBinPolicy::Warn}, {"stop", AnalysisStructures::InvalidBinPolicy::Stop}}, GetName());
    cfg.eventLoss = JsonConfig::RequireBool(*node, "event_loss", ctx);

    // Required, and {} when only the event loss is applied here: absent could equally be a
    // child block that replaced "corrections" and forgot its particles.
    const rapidjson::Value& particles = JsonConfig::RequireObject(*node, "particles", ctx);

    for (const auto& member : particles.GetObject()) {
      const std::string particle = member.name.GetString();
      const std::string pctx = std::format("{}.particles.{}", ctx, particle);

      RequireKnownParticle(particle, pctx);
      if (!member.value.IsObject())
        throw std::runtime_error(std::format("[FATAL] {}: must be an object.", pctx));

      const rapidjson::Value& entry = member.value;
      JsonConfig::RequireKnownKeys(entry, {"acceptance_efficiency", "signal_loss", "window_efficiency", "feed_down", "primary_fraction"}, pctx);

      // Species-specific corrections, checked against the species before anything is parsed.
      for (const auto& [key, species] : kSpeciesSpecificCorrections) {
        if (JsonConfig::OptionalMember(entry, key.c_str()) && std::ranges::find(species, particle) == species.end())
          throw std::runtime_error(std::format("[FATAL] {}: '{}' does not apply to {}.", pctx, key, particle));
      }

      AnalysisStructures::ParticleCorrections pc;
      if (const rapidjson::Value* efficiencyNode = JsonConfig::TryObject(entry, "acceptance_efficiency", pctx)) {
        const std::string actx = std::format("{}.acceptance_efficiency", pctx);
        pc.efficiency = AnalysisStructures::EfficiencyCorrection{RequireMultDependence(*efficiencyNode, "mult", actx)};
      }
      if (JsonConfig::OptionalBool(entry, "signal_loss", false, pctx))
        pc.signalLoss = AnalysisStructures::SignalLossCorrection{};
      if (const rapidjson::Value* windowNode = JsonConfig::TryObject(entry, "window_efficiency", pctx)) {
        const std::string wctx = std::format("{}.window_efficiency", pctx);
        pc.windowEfficiency = ParseWindowEfficiency(*windowNode, wctx);
        if (pc.windowEfficiency->source == AnalysisStructures::CorrectionSource::Data && !PurityFilePath()) {
          throw std::runtime_error(std::format(
            "[FATAL] {}: 'source' \"data\" is read from the purity file, and {} reads none: "
            "use \"mc\".",
            wctx, GetName()));
        }
      }

      if (const rapidjson::Value* primaryNode = JsonConfig::TryObject(entry, "primary_fraction", pctx))
        pc.primaryFraction = ParsePrimaryFraction(*primaryNode, std::format("{}.primary_fraction", pctx));

      if (const rapidjson::Value* feedDownNode = JsonConfig::TryObject(entry, "feed_down", pctx))
        pc.feedDown = ParseFeedDown(*feedDownNode, std::format("{}.feed_down", pctx));

      if (!pc.efficiency && !pc.signalLoss && !pc.windowEfficiency && !pc.primaryFraction && !pc.feedDown)
        throw std::runtime_error(std::format("[FATAL] {}: no correction is applied. To leave {} uncorrected, do not list it.", pctx, particle));
      if (!cfg.perParticle.emplace(particle, pc).second)
        throw std::runtime_error(std::format("[FATAL] {}: listed twice.", pctx));
    }

    if (cfg.perParticle.empty() && !cfg.eventLoss)
      throw std::runtime_error(std::format("[FATAL] {}: applies no correction. For none, write \"corrections\": null.", ctx));
    // The two files outside the block on purpose: they change per year and the corrections per mode, and with a
    // top-level merge a year block can then set the files alone. Each required where read, and only there, so that a
    // block's provenance names no file that gave none of its numbers (the owner, 10 December 2026).
    // corrections_file is always that of the MC without trigger, in every consumer: the efficiencies, and the window
    // efficiency and the primary fraction from the MC (FileOf), come from it. The NoPhi blocks with the
    // efficiency online read nothing from it unless they apply one of the last two.
    const std::set<MapFileKind> filesRead = MapFilesRead(cfg);
    if (filesRead.contains(MapFileKind::Corrections))
      cfg.file = JsonConfig::RequireString(taskConfig, "corrections_file", GetName());
    // The signal and the event loss, measured in events with a phi, from the WTrigger MC (CLAUDE.md, Physics, "The
    // correction consumers"). Required where read also so that a block written when corrections_file was the WTrigger
    // file stops here, by name, instead of reading its signal loss from the MC without trigger.
    if (filesRead.contains(MapFileKind::WTriggerCorrections))
      cfg.wtriggerFile = JsonConfig::RequireString(taskConfig, "wtrigger_corrections_file", GetName());

    for (const auto& [particle, pc] : cfg.perParticle) {
      std::vector<std::string> what;
      if (pc.efficiency)
        what.push_back(std::format("acceptance x efficiency ({})", DescribeMultDependence(pc.efficiency->mult)));
      if (pc.signalLoss)
        what.push_back("signal loss");
      if (pc.windowEfficiency)
        what.push_back(std::format("n sigma window efficiency from the {} ({})",
                                   DescribeSource(pc.windowEfficiency->source), DescribeMultDependence(pc.windowEfficiency->mult)));
      if (pc.primaryFraction)
        what.push_back(std::format("primary fraction from the {} ({})", DescribeSource(pc.primaryFraction->source),
                                   DescribeMultDependence(pc.primaryFraction->mult)));
      if (pc.feedDown)
        what.push_back(std::format("feed-down from Xi ({})", DescribeFeedDown(*pc.feedDown)));
      Logger::Info("{}: {} corrected for {}.", GetName(), particle, Logger::Join(what, " + "));
    }
    Logger::Info("{}: Event loss {}.", GetName(), cfg.eventLoss ? "applied" : "not applied");

    corrections = std::move(cfg);
  }

  // -------------------------------------------------------------------------
  // The train configurations of the inputs (TrainConfig.h) and the devices this block reads in them, one per input and
  // per part of a sum. The devices point into the records, so the two travel together. One record per file, so that the
  // mixed event read from the data file (the usual case) loads, checks and warns once; the key is the path made
  // lexically normal, so that the same file written two ways is still one. Each input's record goes into the
  // provenance, or "none".
  // -------------------------------------------------------------------------
  struct TrainInputs {
    std::map<std::string, std::vector<TrainConfig::Record>> recordsByFile;
    std::vector<TrainConfig::Device> devices;
  };

  TrainInputs LoadTrainInputs(const rapidjson::Value& taskConfig)
  {
    TrainInputs inputs;
    for (const auto& input : AssocInputs()) {
      const std::string file = JsonConfig::RequireString(taskConfig, input.fileKey, GetName());
      const std::string basePath = JsonConfig::RequireString(taskConfig, input.basePathKey, GetName());
      const auto [loaded, isNew] = inputs.recordsByFile.try_emplace(std::filesystem::path(file).lexically_normal().string());
      if (isNew) {
        loaded->second = TrainConfig::Load(file, GetName());
      }
      const std::vector<TrainConfig::Device> inputDevices = TrainConfig::Devices(loaded->second, basePath, GetName());
      provenance[TrainConfig::ProvenanceKey(input.role)] = TrainConfig::Describe(inputDevices);
      inputs.devices.insert(inputs.devices.end(), inputDevices.begin(), inputDevices.end());
    }
    return inputs;
  }

  // -------------------------------------------------------------------------
  // How the trains of the inputs weighted the particles online, against what this block corrects offline (DESIGN_NOTES.md
  // sections 12 and 13). Every device read (the same event's and the mixed event's, in every part of a sum) must have
  // weighted the analysed particles alike; that it ran in the mode that fills these containers, CheckOnlineMassWindows,
  // before, has required (TrainConfig::RequireDeltaYvsDeltaPhi). The triggers,
  // when they come from a file of their own (triggerPhi), are one more source of phi entries: weighted otherwise than
  // the pairs, the per-trigger yield is off by the phi efficiency, and the run stops. Then, per particle, one line says
  // where its efficiency is applied: online and offline both stops the run; neither is a warning for an associated
  // species, whose yields are then not corrected for it, and normal for the phi, which the no_phi blocks leave
  // uncorrected on purpose. Generator-level containers are not weighted online whatever the options, so nothing is
  // compared for them. Not checked: a signal loss applied online. The record says which map was read
  // (ccdbEfficiencyPath), not whether it was efficiency alone or efficiency x signal loss.
  // -------------------------------------------------------------------------
  void CheckOnlineCorrections(const std::vector<TrainConfig::Device>& devices, const std::optional<OnlineWeighting>& triggerPhi)
  {
    if (!ReadsOnlineWeightedContainers()) {
      Logger::Info("{}: Generator-level containers: not weighted online, whatever the train's options.", GetName());
      return;
    }
    const std::vector<std::string> analysed = AnalysedParticles();
    const std::set<std::string> analysedSet(analysed.begin(), analysed.end());

    // TEMPORARY (TrainConfig::MapErrorAddedPerEntry): said, since a reader of these errors would take them for the
    // statistical ones with the map's uncertainty in, which they are not. Once per device: the same event and the mixed
    // event usually read the same one.
    std::set<std::string> said;
    for (const auto& device : devices) {
      if (TrainConfig::MapErrorAddedPerEntry(device) && said.insert(TrainConfig::Source(device)).second) {
        Logger::Warn(
          "{}: the bin errors of {} include the uncertainty of the efficiency maps summed entry by entry "
          "(propagateEffError): that adds only about sqrt(1 + r^2) to the statistical error, and is not the maps' "
          "uncertainty, which adds linearly within a map bin (DESIGN_NOTES.md section 13). Until the "
          "productions are made again without it.",
          GetName(), TrainConfig::Source(device));
      }
    }

    // Per particle, how the pairs were weighted online; a particle is absent when that is not known (no train record)
    std::map<std::string, OnlineWeighting> weightedOnline;
    if (const auto pairs = TrainConfig::WeightedOnline(devices, analysedSet, GetName())) {
      for (const auto& name : analysed) {
        weightedOnline.emplace(name, OnlineWeighting{pairs->value.contains(name), pairs->source});
      }
    }
    const std::set<std::string> correctedOffline = corrections ? corrections->ParticlesWithEfficiency() : std::set<std::string>{};

    if (triggerPhi) {
      if (const auto pairsPhi = weightedOnline.find("Phi"); pairsPhi != weightedOnline.end()) {
        if (pairsPhi->second.weighted != triggerPhi->weighted) {
          throw std::runtime_error(std::format(
            "[FATAL] {}: the phi is {}weighted online in the pairs ({}) and {}in the triggers ({}): the per-trigger "
            "yield would be off by the phi efficiency. Point trigger_prefix at a phi_fit_task run on a subwagon weighted alike.",
            GetName(), pairsPhi->second.weighted ? "" : "not ", pairsPhi->second.source, triggerPhi->weighted ? "" : "not ",
            triggerPhi->source));
        }
      } else {
        // The pairs' weighting is not known, so it cannot be compared; the triggers' alone still says whether the phi
        // efficiency would be applied to them twice, since CountTriggers divides them by it.
        if (triggerPhi->weighted && correctedOffline.contains("Phi")) {
          throw std::runtime_error(std::format(
            "[FATAL] {}: the efficiency of Phi is applied online to the triggers ({}) and again offline here "
            "(corrections.particles.Phi.acceptance_efficiency): keep one of the two (DESIGN_NOTES.md section 13).",
            GetName(), triggerPhi->source));
        }
        Logger::Warn(
          "{}: the phi of the triggers is {}weighted online ({}), that of the pairs is not known (no train "
          "configuration): the pairs and the triggers are not compared.",
          GetName(), triggerPhi->weighted ? "" : "not ", triggerPhi->source);
      }
    }

    std::vector<std::string> notCompared;
    for (const auto& name : analysed) {
      const bool offline = correctedOffline.contains(name);
      const auto known = weightedOnline.find(name);
      if (known == weightedOnline.end()) {
        Logger::Info("{}: Efficiency of {}: {} offline; online: not known (no train configuration).", GetName(), name,
                     offline ? "applied" : "not applied");
        if (!offline && TakesPartInFeedDown(name))
          Logger::Warn(
            "{}: 'feed_down' needs the corrected yields of {}. Its efficiency is not applied here, and whether it is online is not "
            "known: the input has no train configuration. Check applyEfficiency in the wagon, or download the train again with its "
            "record (Macros/downloadHYOutput.py); if it is applied nowhere, the feed-down is wrong.",
            GetName(), name);
        continue;
      }
      const auto& [online, source] = known->second;
      if (offline && online) {
        throw std::runtime_error(std::format(
          "[FATAL] {}: the efficiency of {} is applied online ({}) and again offline here "
          "(corrections.particles.{}.acceptance_efficiency): keep one of the two (DESIGN_NOTES.md section 13).",
          GetName(), name, source, name));
      }
      if (online && name == IONames::kPionParticle) {
        CheckOnlinePionWindow(devices);
      } else if (online) {
        notCompared.push_back(name);
      }
      if (offline) {
        Logger::Info("{}: Efficiency of {}: applied offline (here).", GetName(), name);
      } else if (online) {
        Logger::Info("{}: Efficiency of {}: applied online ({}).", GetName(), name, source);
      } else if (TakesPartInFeedDown(name)) {
        throw std::runtime_error(std::format(
          "[FATAL] {}: 'feed_down' needs the corrected yields of {}, whose efficiency is applied neither online ({}) nor "
          "offline.",
          GetName(), name, source));
      } else if (name == "Phi") {
        Logger::Info("{}: Efficiency of {}: applied neither online nor offline.", GetName(), name);
      } else {
        Logger::Warn("{}: the efficiency of {} is applied neither online ({}) nor offline: its yields are not corrected for it.",
                     GetName(), name, source);
      }
    }
    if (!notCompared.empty()) {
      Logger::Warn(
        "{}: the cuts the efficiency maps applied online were made with ({}) are not compared with those of the pairs: "
        "nothing of them reaches the train.",
        GetName(), Logger::Join(notCompared));
    }
  }

  // The pion map applied online, "corrections": null included: what it holds is told by its CCDB path
  // (TrainConfig::OnlinePionMapWindow), the same on every device read, and must correct the window of the pairs once
  // with the window efficiency (RequireWindowCorrectedOnce). The selection of its producer
  // cannot be compared with the pairs': nothing of it reaches the train.
  void CheckOnlinePionWindow(const std::vector<TrainConfig::Device>& devices) const
  {
    const auto mapWindow = TrainConfig::SameOnAllDevices(devices, TrainConfig::OnlinePionMapWindow, TrainConfig::DescribeWindowOrNone,
                                                         "the n sigma window of the online pion map (its CCDB path)", GetName())
                             .value();
    RequireWindowCorrectedOnce(mapWindow.value, std::format("the pion map applied online ({}) holds, as its CCDB path says,", mapWindow.source),
                               corrections && corrections->AppliesWindowEfficiency());
    Logger::Warn(
      "{}: the selection of the producer of the pion map applied online ({}) is not compared "
      "with that of the pairs: nothing of it reaches the train.",
      GetName(), mapWindow.source);
  }

  // The mass window each associated species was kept in online (TrainConfig::OnlineMassWindow), the same for every device
  // read, said in the log; compared with the purity windows by CorrelationTask (DESIGN_NOTES.md section 12). Generator-
  // level containers are filled without isAssocValid, so no window applies to them. The pion has none: its online cut
  // is in n sigma, after the producer's selection (TrainConfig::OnlinePionSelection), read here as well and
  // compared with what corrects it (onlinePionSelection). The phi windows too, signal and sideband (TrainConfig::OnlinePhiMassWindows):
  // the same on every device, or the pairs mix two selections, whichever task reads them; compared with the triggers
  // by CorrelationTask. And the cuts of the candidates, compared with those of every file that corrects them
  // (RequirePairsCuts).
  void CheckOnlineMassWindows(const std::vector<TrainConfig::Device>& devices)
  {
    onlineMassWindows.reset();
    onlinePhiMassWindows.reset();
    onlinePionSelection.reset();
    onlineCuts.clear();
    if (!ReadsOnlineWeightedContainers() || devices.empty()) {
      return;
    }
    onlineMassWindows.emplace();
    onlinePhiMassWindows = TrainConfig::OnlinePhiMassWindows(devices, GetName());
    if (onlinePhiMassWindows) {
      Logger::Info("{}: Online phi mass windows: {} ({}).", GetName(), TrainConfig::DescribePhiMassWindows(onlinePhiMassWindows->value),
                   onlinePhiMassWindows->source);
    }
    for (const auto& p : assocParticles) {
      const TrainConfig::MassWindowOptions* options = TrainConfig::FindMassWindowOptions(p.name);
      if (!options) {
        continue;
      }
      const auto window = TrainConfig::OnlineMassWindow(devices, *options, GetName());
      if (window) {
        Logger::Info("{}: Online mass window of {}: {} ({}).", GetName(), p.name, TrainConfig::DescribeOnlineWindow(window->value), window->source);
        (*onlineMassWindows)[p.name] = *window;
      }
    }
    for (const std::string& name : AnalysedParticles()) {
      if (auto cuts = TrainConfig::OnlineCuts(devices, name, GetName()); !cuts.empty())
        onlineCuts.emplace(name, std::move(cuts));
    }
    if (AssocIndex(IONames::kPionParticle)) {
      onlinePionSelection = TrainConfig::OnlinePionSelection(devices, GetName());
      if (onlinePionSelection) {
        Logger::Info("{}: Online selection of the pion: {} ({}).", GetName(),
                     TrainConfig::DescribePionSelection(onlinePionSelection->value), onlinePionSelection->source);
      }
    }
  }

  // The |y| the phi and every associated species were selected with, from the train, where the normalisation of the mixed
  // event depends on it. One for all of them, as the acceptance in Delta y is a triangle only then; it stops where they
  // differ or the train does not say it.
  void ReadRapidityCut(const std::vector<TrainConfig::Device>& devices)
  {
    rapidityCut.reset();
    if (!applyME || !CorrelationCalculator::NeedsRapidityCut(meNormalization))
      return;

    const bool generated = !ReadsOnlineWeightedContainers();
    for (const std::string& name : AnalysedParticles()) {
      const auto cut = TrainConfig::RapidityCut(devices, name, generated, GetName());
      if (!cut)
        throw std::runtime_error(std::format(
          "[FATAL] {}: the rapidity cut of {} is not known, and the normalisation of the mixed event needs it. It is read "
          "from the train configuration next to the input file (.train.json; README.md, Train records): {}.",
          GetName(), name, devices.empty() ? "there is none" : "the one there has no option for it"));
      if (rapidityCut && cut->value != *rapidityCut)
        throw std::runtime_error(std::format(
          "[FATAL] {}: {} was selected with |y| < {:g} and {} with |y| < {:g} ({}): the normalisation of the mixed event "
          "is known for one cut only.",
          GetName(), AnalysedParticles().front(), *rapidityCut, name, cut->value, cut->source));
      rapidityCut = cut->value;
    }
    Logger::Info("{}: Rapidity cut of the phi and of the associated particles: {:g}, from the train.", GetName(), *rapidityCut);
  }

  // The window of the pion pairs corrected exactly once (DESIGN_NOTES.md section 13, "The ε_win design"): with the pairs
  // counted in the n sigma window, either the pion map holds that window or the window efficiency is applied, never
  // both and never neither; with the pairs counted without it, neither. One rule for the map applied here
  // (CheckPionWindowCorrectedOnce) and online (CheckOnlinePionWindow): 'mapWindow' is the window the map was counted in,
  // none for a map without it, and 'mapIs' says which map and how that is known. The window efficiency against the
  // pairs is CheckPionWindowCorrectedOnce's, which runs whenever it is applied.
  void RequireWindowCorrectedOnce(const std::optional<TrainConfig::PionNSigmaWindow>& mapWindow, std::string_view mapIs,
                                  bool windowEfficiency) const
  {
    if (!onlinePionSelection) {
      throw std::logic_error(std::format(
        "[FATAL] {}: RequireWindowCorrectedOnce before the selection of the pion pairs "
        "is read (CheckOnlineMassWindows runs first).",
        GetName()));
    }
    const std::optional<TrainConfig::PionNSigmaWindow>& pairs = onlinePionSelection->value.window;
    const std::optional<TrainConfig::PionNSigmaWindow> expected = windowEfficiency ? std::nullopt : pairs;
    if (mapWindow != expected) {
      const char* remedy = mapWindow && !expected
                             ? (windowEfficiency && pairs ? "Remove 'window_efficiency', or use a pion map without the window."
                                                          : "Use a pion map without the window.")
                           : !mapWindow && expected
                             ? "Add \"window_efficiency\" to corrections.particles.Pi, or use a pion map counted in the window of the pairs."
                             : "Use a pion map counted in the window of the pairs.";
      throw std::runtime_error(std::format(
        "[FATAL] {}: {} {}; the pion pairs were counted with {} ({}), and the n sigma window efficiency is {}applied here: "
        "the map must hold {}, so that the window is corrected once. {}",
        GetName(), mapIs, TrainConfig::DescribeWindowOrNone(mapWindow), TrainConfig::DescribeWindowOrNone(pairs),
        onlinePionSelection->source, windowEfficiency ? "" : "not ", TrainConfig::DescribeWindowOrNone(expected), remedy));
    }
    Logger::Info("{}: The n sigma window of the pion pairs is {}.", GetName(),
                 !pairs             ? "not applied, and nothing corrects it"
                 : windowEfficiency ? "corrected once, by the window efficiency, the pion map being without it"
                                    : "corrected once, by the pion map");
  }

  // What this block applies to the pion, against the selection of its pairs, each read through the stamp written next
  // to it:
  //  - the window efficiency, from the file of its source (mc_correction_task's corrections file, or
  //    data_correction_task's purity file): counted in the window of the pairs, with the selection of their producer
  //    (RequirePairsPionSelection);
  //  - the pion map, from the corrections file: the window corrected once (RequireWindowCorrectedOnce), and the
  //    selection of the pairs' producer. A map with another selection corrects pairs it did not count, by a few percent
  //    and silently ("The π").
  // Each file is opened when what it holds is applied. A fact not known (no train configuration, a file from before the
  // stamps) is a warning without the window efficiency, and nothing is compared; with it, the run stops, since nothing
  // would then say the window is corrected once.
  void CheckPionWindowCorrectedOnce(const AnalysisStructures::ParticleCorrections& pi)
  {
    if (!ReadsOnlineWeightedContainers()) {
      return; // generator-level containers: no selection online, and no window efficiency (ParseWindowEfficiency)
    }
    auto notKnown = [&](const std::string& what, std::string_view remedy) {
      if (pi.windowEfficiency) {
        throw std::runtime_error(std::format(
          "[FATAL] {}: {}, and with the n sigma window efficiency applied nothing then says "
          "that the window of the pairs is corrected once. {}",
          GetName(), what, remedy));
      }
      Logger::Warn("{}: {}: the pion map is not compared with the pairs. {}", GetName(), what, remedy);
    };
    if (!onlinePionSelection) {
      notKnown("the selection the pion pairs were counted with is not known (no train configuration)",
               "Download the input's train configuration (Macros/downloadHYOutput.py).");
      return;
    }
    const TrainConfig::PionSelection& pairs = onlinePionSelection->value;

    if (pi.windowEfficiency) {
      if (!pairs.window) {
        throw std::runtime_error(std::format(
          "[FATAL] {}: the n sigma window efficiency is applied, and the pion pairs were counted without the window ({}): "
          "there is no window loss to correct. Remove 'window_efficiency'.",
          GetName(), onlinePionSelection->source));
      }
      RequirePairsPionSelection(FileOf(*pi.windowEfficiency), "n sigma window efficiency");
    }

    if (pi.efficiency) {
      const MapFileKind mapFileKind = FileOf(*pi.efficiency);
      const MapFile& mapFile = MapFileOf(mapFileKind);
      const std::optional<TrainConfig::PionSelection> mapSelection =
        TrainConfig::ReadPionSelection(mapFile.file.get(), IONames::OnlineSelectionPath(globalCfgs.binningName, IONames::kPionParticle),
                                       mapFile.where, WriterOf(mapFileKind), GetName());
      if (!mapSelection) {
        notKnown(std::format("the {} does not say which selection its pion map was counted with (written before 25 November "
                             "2026, or from an MC without a train configuration)",
                             mapFile.where),
                 "Re-run mc_correction_task.");
        return;
      }
      RequireWindowCorrectedOnce(mapSelection->window, std::format("the pion map of the {} was counted with", mapFile.where), pi.windowEfficiency.has_value());
      RequirePairsSelection(*mapSelection, PionFacts::Producer, "pion map", mapFile.where, WriterOf(mapFileKind),
                            "Re-run mc_correction_task on an MC production whose pions were selected like those of the data "
                            "(DESIGN_NOTES.md section 13, \"The π\").");
    }
  }

  // The primary fraction holds for the selection of the producer it was counted from (DESIGN_NOTES.md section 13, "The
  // π"): the secondaries are what the DCA cut removes, have fewer clusters, and are matched in the TOF otherwise. Its
  // stamp in 'file', the one it is read from, against the selection of the pairs (RequirePairsSelection); not known on
  // either side (no train configuration, of the pairs or of the input of the file), a warning, and nothing is compared.
  void CheckPrimaryFractionSelection(MapFileKind file)
  {
    const MapFile& mapFile = MapFileOf(file);
    const std::optional<TrainConfig::PionSelection> stamped = TrainConfig::ReadPionSelection(
      mapFile.file.get(), IONames::CorrectionStampPath(globalCfgs.binningName, IONames::CorrectionMap::PrimaryFraction), mapFile.where, WriterOf(file), GetName());
    if (!stamped || !onlinePionSelection) {
      std::vector<std::string> unknown;
      if (!onlinePionSelection)
        unknown.push_back("the pairs");
      if (!stamped)
        unknown.push_back(std::format("the {}", mapFile.where));
      Logger::Warn(
        "{}: the selection of the primary fraction is not compared with that of the pion pairs: not known for {} (no "
        "train configuration).",
        GetName(), Logger::Join(unknown, " nor for "));
      return;
    }
    RequirePairsSelection(*stamped, PionFacts::Producer, "primary fraction", mapFile.where, WriterOf(file),
                          std::format("Re-run {} on a production whose pions were selected like those of the pairs.", WriterOf(file)));
  }

  // -------------------------------------------------------------------------
  // Loading of what InitCorrections asked for: efficiency, signal loss, window efficiency, primary fraction, event loss.
  // -------------------------------------------------------------------------
  void LoadCorrections()
  {
    const AnalysisStructures::CorrectionsConfig& cfg = *corrections;

    // What a map corrects: its axis, and what an invalid bin of it does under on_invalid_correction_bin 'warn'.
    enum class MapOf { EventLoss,
                       Phi,
                       Associated };

    // One map of 'from', 'name' in the directory 'path' (IONames, where MCCorrectionTask or
    // DataCorrectionTask writes it). It returns the map with the analysis binning, or throws; a bin that is not
    // positive is on_invalid_correction_bin's.
    auto fetchHist = [&](MapOf of, const MapFile& from, const std::vector<std::string>& path, const std::string& name,
                         const std::vector<double>& targetBinning) -> std::unique_ptr<TH1> {
      const char* axis = of == MapOf::EventLoss ? "multiplicity" : "pT";

      // By path from the file: a missing directory and a missing map are one message, naming the file and the path.
      std::unique_ptr<TH1> h = RootIO::GetUniqueOrThrow<TH1>(from.file.get(), RootIO::ObjectPath(path, name), GetName());

      // Verified, NOT rebinned. An efficiency is a ratio, and merging bins of a
      // ratio sums them: two bins of 0.5 would give 1.0. A coarser efficiency can
      // only be built where numerator and denominator still exist, which is the
      // MC task - see 'rebinning_pt' in the MC configuration.
      const std::string diff = BinningUtils::Compare(targetBinning, BinningUtils::AxisEdges(h->GetXaxis()),
                                                     "analysis binning (data production)",
                                                     "correction map");
      if (!diff.empty()) {
        throw std::runtime_error(std::format(
          "[FATAL] {}: '{}' in '{}' "
          "is not binned like the data being corrected:\n{}"
          "Re-run the production whose axis does not match; for a pT map, 'rebinning_pt' in the MC configuration (in "
          "pion_window of the purity configuration, for the window efficiency from the data) sets the binning it is "
          "produced at.",
          GetName(), name, from.path, diff));
      }

      // A bin at or below zero, or not a number, has no correct correction: it is not a correction of 1 (CLAUDE.md,
      // Physics). Every bin is looked at, since each is applied to a cell, and all of them are named.
      std::string invalid;
      for (int bin = 1; bin <= h->GetNbinsX(); ++bin)
        if (!(h->GetBinContent(bin) > 0.0))
          invalid += std::format(" {} at {} {};", h->GetBinContent(bin), axis, BinningUtils::BinLabel(targetBinning, bin - 1));
      if (invalid.empty())
        return h;

      if (cfg.onInvalidBin == AnalysisStructures::InvalidBinPolicy::Stop)
        throw std::runtime_error(std::format(
          "[FATAL] {}: '{}' in '{}' is{} and a correction that cannot be computed is not a correction of 1. Its production "
          "has nothing there: more statistics in that interval, or productions whose binning merges it.",
          GetName(), name, from.path, invalid));

      // The event loss is skipped in those classes (GenerateSpectraAndTrends), the owner's choice of 28 October 2026;
      // the other maps are divided by as they are.
      const char* consequence =
        of == MapOf::EventLoss ? "not applied in those multiplicity classes, which are left without the event-loss correction"
        : of == MapOf::Phi     ? "applied as it is: the triggers and the pairs of those trigger-pT bins are divided by it, so no "
                                 "result of this task is right in the multiplicity classes the map applies to"
                               : "applied as it is: the cells it corrects are divided by it, and what they give is not a result";
      Logger::Warn("{}: '{}' in '{}' is{} (on_invalid_correction_bin: warn): {}", GetName(), name, from.path,
                   invalid, consequence);
      // Next to the results as well, one line per map: the log is not kept with them, and they must say why.
      provenance["invalid_correction_bins"] += std::format("{}:{}\n", name, invalid);
      return h;
    };

    hEventLoss = cfg.eventLoss ? fetchHist(MapOf::EventLoss, MapFileOf(kEventLossFile), IONames::EventLossPath(globalCfgs.binningName), IONames::kEventLoss, multBinning)
                               : nullptr;

    correctionCollection.clear();

    // Whose cuts each file read depends on, by the key they are stamped with, here the name of the particle: an efficiency
    // on those of its particle; the signal loss and the event loss, of generated particles, on those of the phi, which
    // decide what an event with a phi is
    std::map<MapFileKind, std::map<std::string, std::string>> cutsOfFiles;
    if (cfg.eventLoss)
      cutsOfFiles[kEventLossFile].emplace("Phi", "Phi");
    for (const auto& [particle, pc] : cfg.perParticle) {
      if (pc.efficiency)
        cutsOfFiles[FileOf(*pc.efficiency)].emplace(particle, particle);
      if (pc.signalLoss)
        cutsOfFiles[FileOf(*pc.signalLoss)].emplace("Phi", "Phi");
      if (pc.feedDown) // counts the particle's reconstructed candidates, as its efficiency
        cutsOfFiles[FileOf(*pc.feedDown)].emplace(particle, particle);
    }
    for (const auto& [kind, speciesOfKeys] : cutsOfFiles)
      RequirePairsCuts(kind, speciesOfKeys);

    for (const auto& [particle, pc] : cfg.perParticle) {
      const std::vector<double>& targetBinning = PtBinningOf(particle, GetName());
      const MapOf of = particle == "Phi" ? MapOf::Phi : MapOf::Associated;
      // The window of the pion pairs corrected once, by the map or by the window efficiency: both carry the selection
      // they were counted with, the signal loss none
      if (particle == IONames::kPionParticle) {
        CheckPionWindowCorrectedOnce(pc);
      }
      if (pc.primaryFraction) {
        CheckPrimaryFractionSelection(FileOf(*pc.primaryFraction));
      }

      // One map per multiplicity class, from the file of the correction (FileOf): the class's, or with 'mult' integrated
      // the union's, read once and shared by every class; none when the correction is not applied, and then no file
      auto perClass = [&](IONames::CorrectionMap map, const auto& correction) {
        std::vector<std::shared_ptr<const TH1>> maps(BinningUtils::NBins(multBinning));
        if (!correction)
          return maps;
        auto fetch = [&](const std::string& multTag) -> std::shared_ptr<const TH1> {
          return fetchHist(of, MapFileOf(FileOf(*correction)), IONames::CorrectionMapPath(globalCfgs.binningName, map),
                           IONames::CorrectionMapName(particle, map, multTag), targetBinning);
        };
        // The signal loss has no 'mult': always per multiplicity class
        AnalysisStructures::MultDependence mult = AnalysisStructures::MultDependence::Binned;
        if constexpr (requires { correction->mult; })
          mult = correction->mult;
        if (mult == AnalysisStructures::MultDependence::Integrated) {
          std::ranges::fill(maps, fetch(IONames::MultUnionTag(multBinning)));
        } else {
          for (int multBin : BinningUtils::BinIndices(multBinning))
            maps[multBin] = fetch(IONames::MultTag(multBinning, multBin));
        }
        return maps;
      };
      AnalysisStructures::LoadedCorrections corr;
      corr.name = particle;
      corr.h1Efficiency = perClass(IONames::CorrectionMap::Efficiency, pc.efficiency);
      corr.h1SignalLoss = perClass(IONames::CorrectionMap::SignalLoss, pc.signalLoss);
      corr.h1WindowEfficiency = perClass(IONames::CorrectionMap::WindowEfficiency, pc.windowEfficiency);
      corr.h1PrimaryFraction = perClass(IONames::CorrectionMap::PrimaryFraction, pc.primaryFraction);
      if (pc.feedDown) {
        // The efficiency the matrix is divided by is that of the same MC, whoever applied the pairs' own: read here also
        // where it is applied online
        const MapFile& from = MapFileOf(FileOf(*pc.feedDown));
        corr.feedDown = LoadFeedDown(from, particle, *pc.feedDown,
                                     fetchHist(of, from, IONames::CorrectionMapPath(globalCfgs.binningName, IONames::CorrectionMap::Efficiency),
                                               IONames::CorrectionMapName(particle, IONames::CorrectionMap::Efficiency, IONames::MultUnionTag(multBinning)),
                                               targetBinning));
      }

      correctionCollection[particle] = std::move(corr);
    }

    Logger::Info("{}: Corrections loaded successfully.", GetName());
  }

  // -------------------------------------------------------------------------
  // Object naming for the cached projections.
  //
  // Bin RANGES are spelled out instead of bin indices. With an index, a cache
  // built from a different production would still contain "_ptBin7" and be read back
  // happily while meaning another pT interval; with the range in the name, the
  // lookup simply misses and the run stops. The name is the primary defence,
  // the binning stamp below only explains what went wrong.
  //
  // Both run modes go through here on purpose: they used to build the suffix
  // separately, with different conventions, so a cache produced by one was not
  // readable by the other.
  // -------------------------------------------------------------------------
  // Per (multiplicity, trigger pT, associated pT) cell.
  // One cell of the h5Phi{X}Data* containers, whose axes are (mult, pT(phi), pT(assoc), dy, dphi): its cut and its name.
  // No class: the union of the classes, the whole multiplicity axis.
  CorrelationCalculator::Cell DataCell(const AnalysisStructures::AssocParticleConfig& config, std::optional<int> multBin, int ptPhiBin, int ptAssocBin) const
  {
    return {{multBin ? HistogramUtils::AxisToCut::Bin(0, *multBin) : HistogramUtils::AxisToCut::Whole(0),
             HistogramUtils::AxisToCut::Bin(1, ptPhiBin), HistogramUtils::AxisToCut::Bin(2, ptAssocBin)},
            std::format("h1Phi{}Data{}", config.name, CellSuffix(config, multBin, ptPhiBin, ptAssocBin))};
  }

  std::string CellSuffix(const AnalysisStructures::AssocParticleConfig& config, std::optional<int> multBin, int ptPhiBin, int ptAssocBin) const
  {
    return std::format("_{}_ptPhi{}_{}",
                       IONames::MultTag(multBinning, multBin),
                       BinningUtils::BinLabel(ptPhiBinning, ptPhiBin),
                       IONames::PtTag(config.binning, ptAssocBin));
  }

  // For the objects accumulated over the trigger pT bins.
  std::string CellSuffix(const AnalysisStructures::AssocParticleConfig& config, int multBin, int ptAssocBin) const
  {
    return std::format("_{}", IONames::CellTag(multBinning, multBin, config.binning, ptAssocBin));
  }

  // -------------------------------------------------------------------------
  // Binning resolution, from the projection cache when it is read.
  //
  // The binning always comes from a file, never from the configuration:
  //   producing the cache -> from the axes of the THnSparse being projected
  //   reusing the cache   -> from the stamps, which describe what is in it
  // and in both cases it is verified against the declared production.
  //
  // A rebuilt cache is stamped with the binnings resolved here (multBinning, ptPhiBinning, each particle's binning),
  // and with the provenance as it stands here, by StampProjectionCaches in Terminate: once the build is complete.
  //
  // The stamps live INSIDE the section (binning_name/Extract1D or Extract2D), next to the projections they describe:
  // the two sections are built by different runs, and a stamp shared by them could describe only one.
  // -------------------------------------------------------------------------
  // A binning that must be common to every associated particle: taken from the
  // first one, then required to match on the others. Without this the last
  // particle would silently win, and the multiplicity loops and trend histograms
  // - which are built once for all species - would be based on it alone.
  static void AdoptOrRequireSame(std::vector<double>& common, std::vector<double> found, bool isFirst,
                                 std::string_view what, std::string_view firstName, std::string_view thisName)
  {
    if (isFirst) {
      common = std::move(found);
      return;
    }

    const std::string diff = BinningUtils::Compare(common, found, firstName, thisName);
    if (!diff.empty()) {
      throw std::runtime_error(std::format(
        "[FATAL] {} differs between associated particles:\n{}"
        "All species share the same multiplicity and trigger loops, "
        "so these must agree.",
        what, diff));
    }
  }

  void ResolveBinningAndCache()
  {
    for (size_t pIdx = 0; pIdx < assocParticles.size(); ++pIdx) {
      auto& particle = assocParticles[pIdx];
      TFile* cacheFile = projectionFiles[pIdx].get();
      const std::string ctx = std::format("{}, '{}'", cacheFile->GetName(), RootIO::MakeDirPath(SectionPath()));

      // Resolved for THIS particle, then merged into the common ones below.
      std::vector<double> mult;
      std::vector<double> ptPhi;

      if (RebuildsProjections()) {
        // h5Phi{X}Data* axes: (mult, pT(phi), pT(assoc), dy, dphi)
        const THnSparse* source = loadedDataCollection[pIdx].h5DataSignal.get();
        const std::string origin = source->GetName();

        mult = globalCfgs.ResolveMultBinning(source->GetAxis(0), origin);
        ptPhi = globalCfgs.ResolvePtBinning("Phi", source->GetAxis(1), origin);
        particle.binning = globalCfgs.ResolvePtBinning(particle.name, source->GetAxis(2), origin);
        // The section is emptied at the end of Init (ClearOwnSection) and stamped with these in Terminate
      } else {
        TDirectory* sectionDir = RootIO::FindPath(cacheFile, SectionPath());
        if (!sectionDir) {
          throw std::runtime_error(
            std::format("[FATAL] {}: cache requested but {} does not exist. Run once with 'projection_cache': 'rebuild'.", GetName(), ctx));
        }

        particle.binning = RootIO::ReadBinningStamp(sectionDir, RootIO::kStampPtAssoc, ctx);
        ptPhi = RootIO::ReadBinningStamp(sectionDir, RootIO::kStampPtPhi, ctx);
        mult = RootIO::ReadBinningStamp(sectionDir, RootIO::kStampMult, ctx);

        // No stamps: a build that did not complete, or a cache built before 27 November 2026, whose stamps sit one
        // level up and stay there after a rebuild: its file is best deleted and rebuilt.
        if (particle.binning.empty() || ptPhi.empty() || mult.empty()) {
          throw std::runtime_error(std::format(
            "[FATAL] {}: {} carries no binning stamps, so the binning its projections were built with is unknown (a "
            "build that did not complete, or a cache file from before 27 November 2026: delete it). Rebuild it with "
            "'projection_cache': 'rebuild'.",
            GetName(), ctx));
        }

        // The cache is the source of truth here, but it still has to be the
        // production we think we are working on.
        globalCfgs.VerifyMultBinning(mult, ctx);
        globalCfgs.VerifyPtBinning("Phi", ptPhi, ctx);
        globalCfgs.VerifyPtBinning(particle.name, particle.binning, ctx);
      }

      const bool isFirst = (pIdx == 0);
      AdoptOrRequireSame(multBinning, std::move(mult), isFirst, "Multiplicity binning",
                         assocParticles.front().name, particle.name);
      AdoptOrRequireSame(ptPhiBinning, std::move(ptPhi), isFirst, "Trigger pT binning",
                         assocParticles.front().name, particle.name);
    }

    VerifyTriggerAxes();
    if (RebuildsProjections())
      cacheProvenance = provenance;
  }

  // -------------------------------------------------------------------------
  // The last positional dependency left between two tasks.
  //
  // GetTriggerSignal(multBin, ptPhiBin) indexes the trigger container with the
  // same pair the analysis loops over, but that container is filled by another
  // task, against the binning IT resolved from ITS own input file. Nothing forced
  // the two to agree: the yields would simply be read from the wrong cells, and
  // the result would be wrong without being visibly broken.
  //
  // Checkable only because those matrices carry real bin edges instead of 0..N
  // counters - which is why they were built that way.
  // -------------------------------------------------------------------------
  void VerifyTriggerAxes() const
  {
    const auto [multAxis, ptPhiAxis] = TriggerAxes();
    if (!multAxis || !ptPhiAxis)
      return;

    auto check = [&](const std::vector<double>& analysis, const TAxis* axis, std::string_view what) {
      const std::string diff = BinningUtils::Compare(analysis, BinningUtils::AxisEdges(axis),
                                                     "analysis binning (associated data)", "trigger container");
      if (!diff.empty()) {
        throw std::runtime_error(std::format(
          "[FATAL] {}: the {} of the trigger container does not match the one resolved from the "
          "associated-particle data:\n{}"
          "Trigger yields are read by bin index, so this would take them from the wrong cells. "
          "The two productions must share this axis, or the trigger file must be regenerated.",
          GetName(), what, diff));
      }
    };

    check(multBinning, multAxis, "multiplicity axis");
    check(ptPhiBinning, ptPhiAxis, "trigger pT axis");
  }

  // -------------------------------------------------------------------------
  // Shared trend/spectra-canvas bookkeeping setup.
  // -------------------------------------------------------------------------
  void SetupTrendHistograms()
  {
    // 1. Initialize structure for pT bin accumulation
    h1PhiAssocNoPtPhi.resize(assocParticles.size());
    for (size_t pIdx = 0; pIdx < assocParticles.size(); ++pIdx) {
      h1PhiAssocNoPtPhi[pIdx].resize(BinningUtils::NBins(multBinning));
      for (auto& perMult : h1PhiAssocNoPtPhi[pIdx])
        perMult.resize(BinningUtils::NBins(assocParticles[pIdx].binning));
    }

    // 2. Initialize matrix for Mult Trends: [ParticleIndex][DeltaYIndex]
    hNormalisationRelError = HistogramUtils::MakeHistogram<TH1D>(
      IONames::kNormalisationRelError, "Relative uncertainty of the per-trigger normalisation;Multiplicity Percentile (%);#sigma_{N}/N", multBinning);
    hNormalisationRelError->Sumw2(); // the bins hold numbers, not counts: errors 0, not sqrt(content)
    h1MultTrends.resize(assocParticles.size());
    if (applyExtrapolation) {
      h1MultTrendsExtrap.resize(assocParticles.size());
    }

    for (size_t pIdx = 0; pIdx < assocParticles.size(); ++pIdx) {
      const auto& p = assocParticles[pIdx];
      const bool doExtrapForThis = extrapolatedParticles.contains(p.name);

      for (size_t yIdx = 0; yIdx < deltaYLimits.size(); ++yIdx) {
        double dyLimit = deltaYLimits[yIdx];
        const std::string dyTitleStr = BinningUtils::FormatDeltaY(dyLimit);

        std::string hName = IONames::Trend(p.name, dyLimit, IONames::TrendKind::Measured);
        std::string hTitle = std::format("Yield Trend {} |#Delta y| < {};Multiplicity Percentile (%);dN_{{{}}}/dy", p.name, dyTitleStr, p.name);

        h1MultTrends[pIdx].push_back(HistogramUtils::MakeHistogram<TH1F>(hName, hTitle, multBinning));

        if (doExtrapForThis) {
          std::string hExtrapName = IONames::Trend(p.name, dyLimit, IONames::TrendKind::Extrapolated);
          std::string hExtrapTitle = std::format("Extrapolated Yield Trend {} |#Delta y| < {};Multiplicity Percentile (%);dN_{{{}}}/dy", p.name, dyTitleStr, p.name);

          h1MultTrendsExtrap[pIdx].push_back(HistogramUtils::MakeHistogram<TH1F>(hExtrapName, hExtrapTitle, multBinning));
        }
      }
    }
  }

  // What mc_correction_task wrote for the feed-down of 'particle', the matrix with the neutral Xi as asked. 'efficiency': of
  // the same file, already checked against the analysis binning, which the matrix must have too.
  AnalysisStructures::FeedDownMaps LoadFeedDown(const MapFile& from, const std::string& particle, const AnalysisStructures::FeedDownCorrection& correction,
                                                std::unique_ptr<TH1> efficiency) const
  {
    const std::vector<std::string> path = IONames::FeedDownPath(globalCfgs.binningName, particle);
    std::unique_ptr<TH2> matrix = RootIO::TryGetUnique<TH2>(from.file.get(), RootIO::ObjectPath(path, IONames::kFeedDownFromCharged), GetName());
    if (!matrix)
      throw std::runtime_error(std::format("[FATAL] {}: the {} has no feed-down of {}. Re-run mc_correction_task with 'feed_down' in the entry of {}.",
                                           GetName(), from.where, particle, particle));
    BinningUtils::RequireSameAxis(matrix->GetXaxis(), efficiency->GetXaxis(), std::format("feed-down matrix of {}", particle),
                                  std::format("efficiency of {}", particle), GetName());
    if (correction.neutralXi == AnalysisStructures::NeutralXi::TwiceCharged)
      matrix->Scale(2.0);
    else
      matrix->Add(RootIO::GetUniqueOrThrow<TH2>(from.file.get(), RootIO::ObjectPath(path, IONames::kFeedDownFromNeutral), GetName()).get());
    return {std::move(matrix), RootIO::GetUniqueOrThrow<TH1>(from.file.get(), RootIO::ObjectPath(path, IONames::kFeedDownGeneratedXi), GetName()),
            std::move(efficiency), correction.xiShape};
  }

  // Whether the Xi spectrum of the cell of 'h1Spectrum' can give its feed-down: false without Xi, where nothing can be
  // subtracted. That, and a fit that did not converge, which leaves the MC to spread the Xi, are a correction that cannot
  // be computed as asked: on_invalid_correction_bin's, and written next to the results, whose Applied says what was asked.
  bool XiGivesFeedDown(const TH1* h1Spectrum, const FeedDown::XiSpectrum& xi)
  {
    const bool lambdaEmpty = h1Spectrum->GetMaximum() == 0.0 && h1Spectrum->GetMinimum() == 0.0;
    if (lambdaEmpty && xi.Empty())
      return false; // a class with nothing in it
    if (!xi.Empty() && xi.fit)
      return true;
    const char* what = xi.Empty() ? "its cell has no Xi: no feed-down is subtracted"
                                  : "the fit of the Xi of its cell did not converge: they are spread as in the MC, and those outside the measured pT left out";
    if (corrections->onInvalidBin == AnalysisStructures::InvalidBinPolicy::Stop)
      throw std::runtime_error(std::format("[FATAL] {}: feed-down of '{}': {} (on_invalid_correction_bin: stop).", GetName(), h1Spectrum->GetName(), what));
    Logger::Warn("{}: feed-down of '{}': {} (on_invalid_correction_bin: warn).", GetName(), h1Spectrum->GetName(), what);
    provenance["invalid_feed_down"] += std::format("{}: {}\n", h1Spectrum->GetName(), what);
    return !xi.Empty();
  }

  // The Lambda from Xi decays taken away from the corrected spectrum of a cell, before it is written and its yield taken.
  // What it was made of is kept next to the Spectra (IONames::FeedDownRecord). 'xi': the corrected Xi spectrum of the same
  // cell.
  void SubtractFeedDown(TH1* h1Spectrum, const std::string& particle, const AnalysisStructures::LoadedCorrections& maps, const FeedDown::XiSpectrum& xi, int multBin)
  {
    if (!XiGivesFeedDown(h1Spectrum, xi))
      return;
    const auto corrected = correctionCollection.find(IONames::kXiParticle);
    const TH1* signalLossXi = corrected == correctionCollection.end() ? nullptr : corrected->second.h1SignalLoss[multBin].get();
    const FeedDown::LambdaFromXi fromXi = FeedDown::Compute(*maps.feedDown, xi, signalLossXi, maps.h1SignalLoss[multBin].get(), h1Spectrum->GetName());

    RootIO::MakePath(outputFile.get(), IONames::FeedDownRecordsPath(globalCfgs.binningName, SectionDirName(), particle))->cd();
    HistogramUtils::CloneDetached(h1Spectrum, IONames::FeedDownRecordName(h1Spectrum->GetName(), IONames::FeedDownRecord::Inclusive))->Write(nullptr, TObject::kOverwrite);
    for (const TH1* h : {fromXi.total.get(), fromXi.outside.get(), fromXi.xiYields.get()})
      h->Write(nullptr, TObject::kOverwrite);

    const std::vector<double> ptBinning = BinningUtils::AxisEdges(h1Spectrum->GetXaxis());
    for (int ptBin : BinningUtils::BinIndices(ptBinning)) {
      const double inclusive = HistogramUtils::GetBinValueAndError(h1Spectrum, ptBin).first;
      const double feedDown = HistogramUtils::GetBinValueAndError(fromXi.total.get(), ptBin).first;
      if (inclusive > 0.0 && feedDown > inclusive) {
        Logger::Warn("{}: '{}': the feed-down at pT {} is larger than the spectrum ({:g} of {:g}): the primary yield there is negative.", GetName(),
                     h1Spectrum->GetName(), BinningUtils::BinLabel(ptBinning, ptBin), feedDown, inclusive);
      } else if (inclusive <= 0.0 && feedDown > 0.0) {
        Logger::Warn("{}: '{}': the spectrum at pT {} is not positive ({:g}) before the feed-down, and {:g} is subtracted from it: see why it is.",
                     GetName(), h1Spectrum->GetName(), BinningUtils::BinLabel(ptBinning, ptBin), inclusive, feedDown);
      }
    }
    h1Spectrum->Add(fromXi.total.get(), -1.0);
  }

  // -------------------------------------------------------------------------
  // Extrapolation function
  // -------------------------------------------------------------------------
  // The result, and the function fitted to the spectrum; null where its fit did not converge
  struct Extrapolated {
    AnalysisStructures::ExtrapolationResult result;
    std::unique_ptr<TF1> fit;
  };
  Extrapolated ExtrapolateSpectrum(TH1* hSpec, const AnalysisStructures::AssocParticleConfig& config, int multBin,
                                   double dyLimit, TDirectory* targetDir)
  {
    // 1. Fetch configuration for THIS particle and THIS multBin from JSON
    AnalysisStructures::ExtrapConfig eCfg = extrapConfigManager->GetConfig(config.name, IONames::MultTag(multBinning, multBin));
    eCfg.mass = config.mass; // Inject physical mass

    // 2. Generate configured TF1 model
    // The "norm" starts at the spectrum's maximum and is bounded by multiples of it (ExtrapolationModelFactory): with
    // nothing positive in the spectrum it is left unbounded, and the fit converges, if at all, to a meaningless norm.
    // Said once per spectrum, here; not for an empty one, a class without pairs and triggers, where nothing happened
    // (GenerateSpectraAndTrends), and whose fit failing is said by SpectrumExtrapolator.
    const double histMax = hSpec->GetMaximum();
    if (histMax <= 0 && hSpec->GetMinimum() < 0)
      Logger::Warn("{}: '{}' has nothing positive (maximum {:g}): its extrapolation fit starts with the norm unbounded.",
                   GetName(), hSpec->GetName(), histMax);
    // Named after the spectrum by the factory (unique per particle, delta-y and class: see CreateModel).
    std::unique_ptr<TF1> extrapModel = ExtrapolationModelFactory::CreateModel(eCfg, histMax, hSpec->GetName());

    // The separate fit of the high side, when the configuration asks for one.
    std::unique_ptr<TF1> highModel;
    if (eCfg.high)
      highModel = ExtrapolationModelFactory::CreateModel(eCfg.HighConfig(), histMax, std::format("high_{}", hSpec->GetName()));

    /*{
      // std::string debugCanvasName = std::format("cDebug_InitialGuess_{}_{}", hSpec->GetName(), extrapFunction);
      std::string debugCanvasName = std::format("cDebug_InitialGuess_{}_{}_{}", hSpec->GetName(), eCfg.model, IONames::MultTag(multBinning, multBin));
      std::unique_ptr<TCanvas> cDebug = std::make_unique<TCanvas>(debugCanvasName.c_str(), "Debug Guesses", 800, 600);
      // cDebug->SetLogy();

      hSpec->SetMarkerStyle(20);
      hSpec->SetMarkerColor(kBlack);
      hSpec->SetLineColor(kBlack);
      hSpec->DrawCopy();

      extrapModel->SetRange(0.0, 8.0);
      extrapModel->SetLineColor(kRed);
      extrapModel->SetLineWidth(2);
      extrapModel->DrawCopy("SAME");

      targetDir->cd();
      cDebug->Write(nullptr, TObject::kOverwrite);
    }*/

    // 3. Extrapolate.
    //
    // These three are the values the reference implementation was called with -
    // OldCodes/YieldMean.h, which this replaced after being shown to reproduce it
    // number for number (DESIGN_NOTES.md has the comparison). They are spelled out
    // here rather than left to the defaults of SpectrumExtrapolator so that the
    // agreement rests on something visible at the call site: the same three values
    // once lived as literals here and as member defaults there, and drifted apart
    // without either side looking wrong on its own.
    //
    // "I" integrates the function over each bin instead of taking its value at the
    // centre: on a steeply falling spectrum with wide bins the two differ, and the
    // extrapolated yield is an integral of this fit below the first measured point.
    constexpr const char* kFitOption = "0QI";
    constexpr double kLowPrecision = 0.01;
    constexpr double kHighPrecision = 0.1;

    const double firstMeasuredPt = config.binning[0];

    SpectrumExtrapolator extrapolator(hSpec, extrapModel.get());
    extrapolator.SetFitRange(eCfg.fitRange.min, eCfg.fitRange.max);
    // The limits especially: without this call the class kept its own 0..10 and
    // 'domain_range' looked like it controlled the integration while controlling
    // only the range of the TF1.
    extrapolator.SetExtrapolationLimits(eCfg.domainRange.min, eCfg.domainRange.max);
    extrapolator.SetFitOption(kFitOption);
    extrapolator.SetIntegrationPrecisions(kLowPrecision, kHighPrecision);
    if (highModel)
      extrapolator.SetHighModel(highModel.get(), eCfg.high->fitRange.min, eCfg.high->fitRange.max);

    // No SetSystematicSpectrum: nothing in this chain produces per-bin systematic
    // uncertainties yet, so the four variations stay switched off and the result
    // reports hasSystematics == false. This is the one line to change once a
    // systematics driver exists - see DESIGN_NOTES.md.

    AnalysisStructures::ExtrapolationResult res = extrapolator.Extrapolate();

    // 4. Report what happened. Reads nothing back into the result.
    ReportExtrapolation(hSpec, res, eCfg, extrapModel.get(), firstMeasuredPt);

    // 5. Create extended binning dynamically
    std::vector<double> extBinning;
    extBinning.push_back(0.0); // Lower limit for extrapolation
    for (double edge : config.binning) {
      extBinning.push_back(edge);
    }

    std::string extName = IONames::Spectrum(config.name, dyLimit, multBinning, multBin, IONames::SpectrumKind::Extended);
    std::unique_ptr<TH1> hSpecExt = HistogramUtils::MakeHistogram<TH1D>(extName, extName, extBinning);

    // 6. Copy measured contents (shifted by 1 bin to the right)
    for (int bin = 1; bin <= hSpec->GetNbinsX(); ++bin) {
      hSpecExt->SetBinContent(bin + 1, hSpec->GetBinContent(bin));
      hSpecExt->SetBinError(bin + 1, hSpec->GetBinError(bin));
    }

    // Leave the first bin empty (visual placeholder for the fit curve)
    hSpecExt->SetBinContent(1, 0.0);
    hSpecExt->SetBinError(1, 0.0);

    // The fitted curve, travelling with the spectrum it describes. Its line style says which fit it
    // is; its colour and width are the plot's (PlotSeries::Draw draws it in its spectrum's colour),
    // not written into the file.
    //
    // A copy, not Clone(). The models are TF1s built from C++ functions, and ROOT streams such
    // a TF1 as its values on GetNpx() points; Clone() goes through the streamer, so a clone is
    // already an interpolation of 100 points, in memory as in the file, and a SetNpx after it
    // changes nothing (TF1::Streamer, ROOT 6.36). The copy constructor keeps the function, so
    // SetNpx decides what the file gets. Measured on 20 October 2026, read back against the
    // live function: 100 points, 17 % off below 0.3 GeV/c and 2 % above (pi blast-wave), and
    // the integral over 0-0.2 GeV/c 6 % low; 1000 points, 0.16-0.18 % (by the points checked)
    // and 0.02 %. On the chain's own output: 0.26 % below 0.3 GeV/c, the integral 0.07 % low
    // (OldComparison/extrapolation/checks/savedCurves.cpp). The price is the file: a spectra
    // file goes from 0.46 to 1.7 MB, the canvases carrying the curves too.
    auto attachCurve = [&](const TF1* model, Style_t style, double from, double to) {
      auto curve = std::make_unique<TF1>(*model);
      curve->SetNpx(1000);
      curve->SetLineStyle(style);
      curve->SetRange(from, to);
      hSpecExt->GetListOfFunctions()->Add(curve.release());
    };
    // With a high fit, each curve is drawn only on its side of where the high fit starts,
    // the high one dashed: drawn over the whole domain, the plot would show two tails on
    // each side and nothing would say which one entered the yield.
    const double split = eCfg.high ? eCfg.high->fitRange.min : eCfg.domainRange.max;
    attachCurve(extrapModel.get(), 1, eCfg.domainRange.min, split);
    if (highModel)
      attachCurve(highModel.get(), 2, split, eCfg.domainRange.max);

    targetDir->cd();
    hSpecExt->Write(nullptr, TObject::kOverwrite);

    return {res, extrapolator.FitConverged() ? std::move(extrapModel) : nullptr};
  }

  // What the extrapolation of one spectrum has to say for itself. It computes nothing
  // that survives the call - which is the reason to give it a name of its own, since
  // that fact is invisible while it sits inline among the steps that do.
  //
  // 'model' must be the FITTED function, which it is: SpectrumExtrapolator fits in
  // place. It is passed rather than a precomputed number because the low-pT
  // cross-check below has to be taken HERE, by a different route from the one
  // Extrapolate() used - a number computed once and passed in would compare a value
  // with itself.
  static void ReportExtrapolation(const TH1* hSpec, const AnalysisStructures::ExtrapolationResult& res,
                                  const AnalysisStructures::ExtrapConfig& eCfg, TF1* model, double firstMeasuredPt)
  {
    const double rawIntegral = hSpec->Integral(1, hSpec->GetNbinsX(), "width");

    Logger::Debug("extrapolation of {}", hSpec->GetName());
    Logger::Debug("  -> Raw data integral:            {:g}", rawIntegral);
    Logger::Debug("  -> Yield after extrapolation:    {:g}", res.yield);
    Logger::Debug("  -> Extrapolated part:            {:g} ({:g}% of the yield)",
                  res.ExtrapolatedYield(), 100. * res.ExtrapolatedFraction());

    // Split by side, and printed next to an independent computation of the low one.
    // The two low numbers come by completely different routes - a sum over a histogram
    // of 0.01-wide bins, each filled with TF1::Integral, against one direct
    // TF1::Integral - so agreement says the whole extrapolation machinery works, and it
    // is how the silently-dropped extrapolation was found in the first place.
    //
    // They differ legitimately when the first declared bin is empty: the histogram
    // starts at the first NON-EMPTY edge while the direct integral starts at
    // config.binning[0]. If they differ and the first bin is filled, something is wrong.
    const double fitLowPtIntegral = firstMeasuredPt > 0.0 ? model->Integral(0.0, firstMeasuredPt) : 0.0;

    Logger::Debug("       low  {:g}   vs fitted function over [0, {:g}]: {:g}",
                  res.extrapolatedYieldLow, firstMeasuredPt, fitLowPtIntegral);
    Logger::Debug("       high {:g}", res.extrapolatedYieldHigh);

    // The four numbers to check against the reference if this ever has to be verified
    // again. Yield and mean are deterministic and must agree exactly; the two errors
    // are the RMS of 1000 toys and agree only to a few percent, so comparing them for
    // equality is chasing noise.
    Logger::Debug("  -> Yield:  {:g} +- {:g}   <pT>: {:g} +- {:g}",
                  res.yield, res.yieldStatErr, res.meanPt, res.meanPtStatErr);

    // A converged fit is not a good fit, and roughly a third of the yield above is an
    // integral of this function outside the measured range - so this line is not
    // decoration. It used to be printed only by YieldMean, which meant retiring that
    // path would have silently removed the only sign that the fit does not describe
    // the data. See DESIGN_NOTES.md, which still lists that as open.
    auto reportFit = [](const char* label, const AnalysisStructures::ExtrapFit& fit, const AnalysisStructures::FitQuality& quality) {
      Logger::Debug("  -> {} {} over [{:g}, {:g}]: chi2/ndf = {:g}/{} = {:g}", label, fit.model,
                    fit.fitRange.min, fit.fitRange.max, quality.chi2, quality.ndf, quality.ReducedChi2());
    };
    reportFit("Fit", eCfg, res.fit);
    if (eCfg.high)
      reportFit("High fit", *eCfg.high, *res.highFit);

    if (res.hasSystematics)
      Logger::Debug("  -> Systematics: yield +{:g} -{:g}   <pT> +{:g} -{:g}",
                    res.yieldSysHigh, res.yieldSysLow, res.meanPtSysHigh, res.meanPtSysLow);

    // The two being equal is not a coincidence worth leaving to the eye: it means
    // nothing was added, i.e. the extrapolation silently dropped out.
    if (res.yield == rawIntegral)
      Logger::Warn(
        "{}: the extrapolated yield equals the raw integral exactly - nothing was extrapolated. Check "
        "the fit above.",
        hSpec->GetName());
  }

  // -------------------------------------------------------------------------
  // Shared spectra construction, normalization, and extrapolation.
  // -------------------------------------------------------------------------
  void GenerateSpectraAndTrends(int multBin)
  {
    const auto [totalTriggerSignalPerMult, triggerError] = CountTriggers(multBin);
    double effectiveTriggers = totalTriggerSignalPerMult;
    double eventLossRelError = 0.0;

    // Normalize by the event loss correction if it is required. A class at or below zero is left without it, as before
    // 27 October 2026: only on_invalid_correction_bin 'warn' lets one through, and the loader has warned about it.
    if (hEventLoss) {
      const auto [eventLossCorr, eventLossError] = HistogramUtils::GetBinValueAndError(hEventLoss.get(), multBin);
      if (eventLossCorr > 0.0) {
        effectiveTriggers /= eventLossCorr;
        eventLossRelError = eventLossError / eventLossCorr;
      }
    }

    // The uncertainty of the normalisation: the trigger count and the event loss, in quadrature. One number
    // per class, since it scales every bin of every spectrum of the class alike (CLAUDE.md, Physics).
    const double triggerRelError = totalTriggerSignalPerMult > 0.0 ? triggerError / totalTriggerSignalPerMult : 0.0;
    const double normalisationRelError = std::hypot(triggerRelError, eventLossRelError);
    hNormalisationRelError->SetBinContent(BinningUtils::RootBin(multBin), normalisationRelError);

    // The single number every spectrum of this multiplicity class is divided by. A
    // per-trigger yield that comes out orders of magnitude off, or identical across
    // classes, is a statement about THIS number and about nothing further downstream -
    // but with the number invisible, the first place it could be noticed was the shape
    // of a canvas.
    //
    // Two classes sharing a value is the signature of trigger cells being read by the
    // wrong index; a value that does not fall with the multiplicity percentile is the
    // signature of the wrong container.
    Logger::Info("{}: mult {} -> triggers = {:g} +- {:g}, normalisation uncertainty {:g}%", GetName(),
                 BinningUtils::BinLabel(multBinning, multBin), totalTriggerSignalPerMult, triggerError,
                 100.0 * normalisationRelError);

    // The Xi first, wherever the configuration lists it: the feed-down of the others is made from its spectra, one per
    // Delta y limit
    std::vector<size_t> order(assocParticles.size());
    std::iota(order.begin(), order.end(), size_t{0});
    std::ranges::stable_partition(order, [&](size_t pIdx) { return assocParticles[pIdx].name == IONames::kXiParticle; });
    std::vector<FeedDown::XiSpectrum> xiSpectra(deltaYLimits.size());

    for (size_t pIdx : order) {
      const auto& config = assocParticles[pIdx];

      // Per particle, alongside the Trends written in Terminate(). Resolved inside
      // the loop and not once outside it, because the directory now depends on which
      // species this iteration is producing.
      TDirectory* targetSpectraDir = RootIO::MakePath(outputFile.get(), IONames::SpectraPath(globalCfgs.binningName, SectionDirName(), config.name));
      const bool doExtrapForThis = extrapolatedParticles.contains(config.name);
      const auto corrected = correctionCollection.find(config.name);
      const AnalysisStructures::LoadedCorrections* maps = corrected == correctionCollection.end() ? nullptr : &corrected->second;

      for (size_t yIdx = 0; yIdx < deltaYLimits.size(); ++yIdx) {
        double dyLimit = deltaYLimits[yIdx];

        std::string spectraName = IONames::Spectrum(config.name, dyLimit, multBinning, multBin, IONames::SpectrumKind::Measured);

        std::vector<const TH1*> views;
        views.reserve(h1PhiAssocNoPtPhi[pIdx][multBin].size());
        for (const auto& h : h1PhiAssocNoPtPhi[pIdx][multBin])
          views.push_back(h.get());

        // Construct the 1D spectrum from the accumulated Pt bins
        std::unique_ptr<TH1> h1Spectrum = HistogramUtils::ConstructSpectrum(views, config.binning, spectraName, dyLimit);

        // Normalize by the total number of triggers AND the Delta Y phase space
        if (totalTriggerSignalPerMult > 0.0) {
          h1Spectrum->Scale(1.0 / (effectiveTriggers * 2.0 * dyLimit));
        } else if (h1Spectrum->GetMaximum() != 0.0 || h1Spectrum->GetMinimum() != 0.0) {
          // Zero triggers with a NON-EMPTY spectrum is a contradiction, not a sparse
          // sample. This is a correlation analysis: the associated container is filled
          // per trigger, so every pair in that spectrum came from a phi the trigger
          // container says does not exist. The two disagree, and since the trigger is
          // read by (multiplicity, pT) bin index, the way they come to disagree is that
          // one of those indices addresses the wrong cell.
          //
          // Fatal, because the alternative is what used to happen: the scaling is
          // skipped and RAW COUNTS are left in an object whose axis title says
          // 1/N_trig dN/dpT dDeltaY. It reads as a spectrum, plots as a spectrum, and
          // is orders of magnitude away from one - which is how a trigger container
          // indexed the wrong way round survived until somebody looked at a canvas.
          throw std::runtime_error(std::format(
            "[FATAL] {}: '{}' has entries but the trigger count for multiplicity class {} is zero. "
            "In a correlation analysis the associated pairs exist only where a trigger did, so the "
            "two containers contradict each other - the trigger yields are being read from the "
            "wrong cells. Check that the trigger container and the associated data share the "
            "multiplicity and trigger-pT binnings.",
            GetName(), spectraName, BinningUtils::BinLabel(multBinning, multBin)));
        }
        // Both empty: nothing happened in this class, and nothing to say about it.

        // Purity correction hook: no-op unless overridden (CorrelationTask does).
        if (const TH1* hPurity = GetPurityHist(config.name, multBin)) {
          h1Spectrum->Multiply(hPurity);
        }
        // The window efficiency, as the purity: on the spectrum, so that its error enters the bin (DESIGN_NOTES.md
        // section 13, "The ε_win design"). Its axis is the spectrum's, checked where it is loaded (LoadCorrections).
        // Its error is correlated as an efficiency map's (CLAUDE.md, Physics): across the classes with 'mult' integrated,
        // where every class is divided by the same map, and across the spectra of the Delta y limits; the trends show
        // their points as independent.
        if (maps && maps->h1WindowEfficiency[multBin]) {
          h1Spectrum->Divide(maps->h1WindowEfficiency[multBin].get());
        }
        // The primary fraction, as the purity: the fraction of the counted pions that are primary. Its error is
        // correlated as the window efficiency's, one map for every class, and enters the bin all the same, a choice made
        // with the window efficiency's and not a right treatment (DESIGN_NOTES.md section 13, "The π"): small while the
        // secondaries are below 1%, where the larger uncertainty is the MC's description of them.
        if (maps && maps->h1PrimaryFraction[multBin]) {
          h1Spectrum->Multiply(maps->h1PrimaryFraction[multBin].get());
        }
        if (maps && maps->feedDown) {
          SubtractFeedDown(h1Spectrum.get(), config.name, *maps, xiSpectra[yIdx], multBin);
        }

        targetSpectraDir->cd();
        h1Spectrum->Write(nullptr, TObject::kOverwrite);

        HistogramUtils::FillTrendFromSpectrum(h1MultTrends[pIdx][yIdx].get(), h1Spectrum.get(), multBin);

        // Extrapolate and Fill Trend
        if (doExtrapForThis) {
          Extrapolated extrapolated = ExtrapolateSpectrum(h1Spectrum.get(), config, multBin, dyLimit, targetSpectraDir);
          HistogramUtils::FillTrendFromExtrapolation(h1MultTrendsExtrap[pIdx][yIdx].get(), extrapolated.result, multBin);
          if (config.name == IONames::kXiParticle)
            xiSpectra[yIdx] = {std::move(h1Spectrum), std::move(extrapolated.fit)};
        }
      }
    }
  }

  // -------------------------------------------------------------------------
  // The run with the 1D engine and no signal cache: CorrelationWPDGTask's Run(), and CorrelationTask's in run_mode
  // "legacy". The data-source-specific part comes from the GetTriggerSignal/GetTriggerBkgRatio hooks.
  // -------------------------------------------------------------------------
  void RunLegacy()
  {
    Logger::Info("{}: RUNNING CORRELATIONS (Legacy)...", GetName());
    CorrelationCalculator corrCalculator(CalculatorOptions());

    for (int multBin : BinningUtils::BinIndices(multBinning)) {
      AccumulateSignals(corrCalculator, multBin);
      GenerateSpectraAndTrends(multBin);
    }
  }

  // The corrected signal of every cell of one multiplicity class, summed over the trigger pT into h1PhiAssocNoPtPhi:
  // the loop of both run modes (RunLegacy, CorrelationTask::RunOptimized), written once so that a change to the cell,
  // its correction or its names is not made in one and forgotten in the other. The QA objects, which only the 2D
  // engine writes, go into the QA files, open only with do_more_qa.
  void AccumulateSignals(const CorrelationCalculator& corrCalculator, int multBin)
  {
    const std::vector<std::string> logicalPath = SectionPath();
    const bool withQA = !qaFiles.empty() && Engine2D();
    for (int ptPhiBin : BinningUtils::BinIndices(ptPhiBinning)) {
      double triggerBkgRatio = GetTriggerBkgRatio(multBin, ptPhiBin);
      double phiCorrection = Correction("Phi", multBin, ptPhiBin);

      for (size_t pIdx = 0; pIdx < assocParticles.size(); ++pIdx) {
        const auto& config = assocParticles[pIdx];
        const auto& data = loadedDataCollection[pIdx];

        TDirectory* targetDir = ProjectionCacheDir(pIdx, logicalPath);

        TDirectory* qaDir = withQA ? RootIO::MakePath(qaFiles.at(pIdx).get(), logicalPath) : nullptr;

        for (int ptAssocBin : BinningUtils::BinIndices(config.binning)) {
          // The same event's cell and the mixed event's, which differ in the class alone. With me_mult integrated the
          // union's mixed event is projected again for every class, the same object each time: a cost, not a difference.
          const CorrelationCalculator::Cell cell = DataCell(config, multBin, ptPhiBin, ptAssocBin);
          const CorrelationCalculator::Cell meCell = DataCell(config, config.MEMultBin(multBin), ptPhiBin, ptAssocBin);

          double assocCorrection = Correction(config.name, multBin, ptAssocBin);
          double totalCorrection = phiCorrection * assocCorrection;

          std::unique_ptr<TH1> h1FinalSignal = corrCalculator.ExtractCorrectedSignal(
            data, {.cell = cell, .meCell = meCell, .totalCorrection = totalCorrection, .triggerBkgRatio = triggerBkgRatio, .ioDir = targetDir, .qaDir = qaDir});

          if (ptPhiBin == 0) {
            std::string accumName = std::format("h1Phi{}DataSignal{}", config.name, CellSuffix(config, multBin, ptAssocBin));
            h1PhiAssocNoPtPhi[pIdx][multBin][ptAssocBin] = HistogramUtils::CloneDetached(h1FinalSignal.get(), accumName);
          } else {
            h1PhiAssocNoPtPhi[pIdx][multBin][ptAssocBin]->Add(h1FinalSignal.get());
          }
        }
      }
    }
  }

  // The correction applied here to one particle in one (multiplicity class, pT bin) - the trigger pT for the phi -
  // and 1 where none is: efficiency x signal loss, the factor the counts are DIVIDED by. Today a block applies one or the
  // other to a particle (the efficiency offline, or the signal loss where the efficiency is online: DESIGN_NOTES.md
  // section 13), but nothing excludes the two together, and then they multiply. In one place because the phi's divides both
  // the triggers (CountTriggers) and the pairs (totalCorrection), and the per-trigger yield is corrected only if the two use
  // the same number.
  double Correction(const std::string& particle, int multBin, int ptBin) const
  {
    const auto it = correctionCollection.find(particle);
    if (it == correctionCollection.end())
      return 1.0;
    auto factor = [&](const std::vector<std::shared_ptr<const TH1>>& maps) {
      return maps[multBin] ? maps[multBin]->GetBinContent(BinningUtils::RootBin(ptBin)) : 1.0;
    };
    return factor(it->second.h1Efficiency) * factor(it->second.h1SignalLoss);
  }

  // The efficiency-corrected trigger count of one multiplicity class, the sum over the trigger pT bins, with its
  // uncertainty from the phi fits: one independent fit per bin, so the errors add in quadrature. The uncertainty of
  // the phi efficiency is left out on purpose: the pairs of each trigger pT bin are divided by the same efficiency,
  // so in the per-trigger yield it largely cancels; what is left was measured: at most 0.01% of the pi and K0S
  // trends, 0.03% of the Xi, 0.06% of the Omega (DESIGN_NOTES.md section 13, point 3).
  // The whole error of the fit, as independent of the pairs: the conservative choice, until an open question is
  // answered (QUESTIONS_FOR_EXPERTS.md, "The uncertainty of the trigger count").
  std::pair<double, double> CountTriggers(int multBin)
  {
    double count = 0.0, variance = 0.0;
    for (int ptPhiBin : BinningUtils::BinIndices(ptPhiBinning)) {
      const auto [signal, error] = GetTriggerSignal(multBin, ptPhiBin);
      const double phiCorrection = Correction("Phi", multBin, ptPhiBin);
      count += signal / phiCorrection;
      variance += (error / phiCorrection) * (error / phiCorrection);
    }
    return {count, std::sqrt(variance)};
  }

  // Which of the two sections (Extract1D, Extract2D) this task writes into. Derived rather
  // than stored: it follows Engine2D(), the engine that runs and not the key, so the
  // directory says how the results were made. The same ternary used to be spelled out in
  // four places - four chances for one of them to be edited alone.
  std::string SectionDirName() const { return Engine2D() ? IONames::kExtract2D : IONames::kExtract1D; }

  // The files both correlation tasks write, opened in one way: PhiAssocSpectra.root, and per associated particle
  // the projection file (the cache) and, when asked, a QA file.
  void OpenOutputFiles(const rapidjson::Value& taskConfig, bool withQA)
  {
    // One key for both tasks (input_output_prefix, the WPDG spelling, was renamed on 30 October 2026): it names the
    // file whose section is cleared below.
    const std::string outputPrefix = JsonConfig::RequireString(taskConfig, "output_prefix", GetName());

    const std::string projectionsDir = JsonConfig::RequireString(taskConfig, "projections_dir", GetName());
    const std::string finalDir = JsonConfig::RequireString(taskConfig, "output_dir_final", GetName());
    outputFile = RootIO::OpenOrThrow(std::format("{}{}{}", finalDir, outputPrefix, IONames::kSpectraFile), "UPDATE", GetName());

    // UPDATE and not RECREATE here too: a rebuild rewrites only its own section (RestartProjectionCache), and the
    // other Extract1D/2D, built by another run, stays.
    const char* projMode = RebuildsProjections() ? "UPDATE" : "READ";
    for (const auto& p : assocParticles) {
      projectionFiles.push_back(
        RootIO::OpenOrThrow(std::format("{}{}{}", projectionsDir, outputPrefix, IONames::ProjectionFile(p.name)), projMode, GetName()));
      if (withQA)
        qaFiles.push_back(
          RootIO::OpenOrThrow(std::format("{}{}Phi{}QAHistograms.root", projectionsDir, outputPrefix, p.name), "RECREATE", GetName()));
    }
  }

  // The projection files are written only when this run rebuilds them; otherwise they are read.
  bool RebuildsProjections() const { return projectionCache == ProjectionCache::Rebuild; }

  // The last step of Init, once the whole configuration has been read (the extrapolation classes included), so that a
  // mistake in it does not cost the previous production. This run rewrites its whole section directory, so whatever
  // a previous one left there - produced when the layout or the object names were different - would sit beside the
  // new objects with nothing to tell them apart. UPDATE and not RECREATE because only this subtree is ours: another
  // 'binning_name', or the other Extract1D/2D, belongs to somebody else and stays.
  // The same holds for the section of each projection cache when it is rebuilt (projection_cache "rebuild", asked
  // for explicitly): the projections whose names the current configuration no longer produces (the mixed events of
  // the other me_mult, for one) would otherwise stay, and a later run with the cache on could read them. Emptied, a
  // cache holds exactly its last build, and a run asking for something it does not hold stops at the missing object;
  // its stamps go with it, and come back in Terminate (StampProjectionCaches).
  void ClearOwnSection()
  {
    RootIO::ClearPath(outputFile.get(), SectionPath());
    if (RebuildsProjections()) {
      for (const auto& file : projectionFiles)
        RootIO::ClearPath(file.get(), SectionPath());
    }
  }

  // Stamps the section of each rebuilt projection cache with the binnings it was built with (ResolveBinningAndCache).
  // The stamps are the section's own: Extract1D and Extract2D are built apart, so each says what it holds, and a
  // rebuild with another binning under the same binning_name replaces its section and touches nothing else.
  void StampProjectionCaches() const
  {
    // The stamps say WITH WHAT BINNING these projections were built. They cannot
    // say WHAT THEY WERE BUILT FROM, and two productions can share a binning - so
    // a cache reused across them matches on every check there is and holds the
    // projections of the wrong input. Recording the config block is what makes
    // that answerable at all; ShowProvenance.C can also read it back.
    //
    // Documentation and not a check, like everywhere else provenance is written:
    // nothing reads it on reuse yet. Turning it into a cache key - and with it
    // deciding automatically whether the cache is usable - is a separate step,
    // and one that must not land while files are being rebuilt. See DESIGN_NOTES.
    for (size_t pIdx = 0; pIdx < projectionFiles.size(); ++pIdx) {
      TDirectory* sectionDir = RootIO::MakePath(projectionFiles[pIdx].get(), SectionPath());
      RootIO::WriteBinningStamp(sectionDir, RootIO::kStampPtAssoc, assocParticles[pIdx].binning);
      RootIO::WriteBinningStamp(sectionDir, RootIO::kStampPtPhi, ptPhiBinning);
      RootIO::WriteBinningStamp(sectionDir, RootIO::kStampMult, multBinning);
      RootIO::WriteProvenance(sectionDir, "", cacheProvenance);
    }
  }

  // The indices of the species of a ratio's side, if every one is an associated particle of the block.
  std::optional<std::vector<size_t>> AssocIndices(const std::vector<std::string>& names) const
  {
    std::vector<size_t> indices;
    for (const auto& name : names) {
      const std::optional<size_t> idx = AssocIndex(name);
      if (!idx)
        return std::nullopt;
      indices.push_back(*idx);
    }
    return indices;
  }

  // The trend of a ratio's side: the trends of its species summed, their errors in quadrature (separate particles,
  // independent counts).
  static std::unique_ptr<TH1> SumOfTrends(const std::vector<std::vector<std::unique_ptr<TH1>>>& trends,
                                          const std::vector<size_t>& indices, size_t yIdx)
  {
    std::unique_ptr<TH1> sum = HistogramUtils::CloneDetached(trends[indices.front()][yIdx].get(), trends[indices.front()][yIdx]->GetName());
    for (size_t index : indices | std::views::drop(1))
      sum->Add(trends[index][yIdx].get());
    return sum;
  }

  // The species of one side of a ratio: one name or an array of names, whose yields are summed. A species twice
  // would count twice, with no error, so it is refused.
  static std::vector<std::string> ReadRatioSide(const rapidjson::Value& ratio, const char* key, const std::string& ctx)
  {
    const rapidjson::Value& value = JsonConfig::RequireMember(ratio, key, ctx);
    if (!value.IsString() && !value.IsArray())
      throw std::runtime_error(std::format("[FATAL] {}: '{}' is neither a species nor an array of species.", ctx, key));
    std::vector<std::string> side;
    if (value.IsString()) {
      side.push_back(JsonConfig::ToString(value, key, ctx));
    } else {
      for (const auto& species : JsonConfig::ToArray(value, key, ctx))
        side.push_back(JsonConfig::ToString(species, key, ctx));
    }
    if (side.empty())
      throw std::runtime_error(std::format("[FATAL] {}: '{}' is an empty array.", ctx, key));
    if (std::set<std::string>(side.begin(), side.end()).size() != side.size())
      throw std::runtime_error(std::format("[FATAL] {}: '{}' names a species more than once.", ctx, key));
    return side;
  }

  // Where the associated particle of that name is in assocParticles, if it is one: the configuration names particles.
  std::optional<size_t> AssocIndex(std::string_view name) const
  {
    const auto it = std::ranges::find(assocParticles, name, &AnalysisStructures::AssocParticleConfig::name);
    if (it == assocParticles.end())
      return std::nullopt;
    return static_cast<size_t>(std::distance(assocParticles.begin(), it));
  }

  // The pT binning a correction or a purity of 'particle' is verified against: the trigger's for "Phi", the
  // particle's own for an associated one; any other name stops the run.
  const std::vector<double>& PtBinningOf(const std::string& particle, std::string_view errCtx) const
  {
    if (particle == "Phi")
      return ptPhiBinning;
    if (const std::optional<size_t> pIdx = AssocIndex(particle))
      return assocParticles[*pIdx].binning;
    throw std::runtime_error(std::format("[FATAL] {}: '{}' is neither Phi nor one of the associated_particles.", errCtx, particle));
  }

  // A correction or a purity names its particle: the trigger, "Phi", or one of the associated particles.
  void RequireKnownParticle(const std::string& particle, std::string_view errCtx) const { (void)PtBinningOf(particle, errCtx); }

  // The path of this task's section (IONames::SectionPath), which eight places open, clear or write into.
  std::vector<std::string> SectionPath() const { return IONames::SectionPath(globalCfgs.binningName, SectionDirName()); }

  // The directory of one particle's projections. Read from the cache, it is looked
  // up, not created, and it is missing when the cache was never built for this binning and
  // section (Extract1D and Extract2D are separate, see SectionDirName). The calculator, given
  // the null directory, could only say that none was provided: this says which file, which
  // directory, and what to do.
  TDirectory* ProjectionCacheDir(size_t pIdx, const std::vector<std::string>& logicalPath) const
  {
    TFile* file = projectionFiles[pIdx].get();
    if (RebuildsProjections())
      return RootIO::MakePath(file, logicalPath);
    if (TDirectory* dir = RootIO::FindPath(file, logicalPath))
      return dir;
    throw std::runtime_error(std::format(
      "[FATAL] {}: projection_cache reads the cache, but '{}' has no '{}': the projections of {} were never cached "
      "for this binning and section ({}). Run once with projection_cache 'rebuild' to build the cache.",
      GetName(), RootIO::FileNameOf(file), RootIO::MakeDirPath(logicalPath), assocParticles[pIdx].name, SectionDirName()));
  }

  // Where an associated particle's container is in the O2Physics output: "<base><dirName>/h5Phi<name><kind>", with
  // 'kind' as the producer names it (DataSignal, DataMESideband, ClosureMCGen, ...). The rule changes when O2Physics
  // renames a directory, so it is written here once for both tasks.
  static std::string AssocContainerPath(std::string_view basePath, const AnalysisStructures::AssocParticleConfig& config,
                                        std::string_view kind)
  {
    return std::format("{}{}/h5Phi{}{}", basePath, config.dirName, config.name, kind);
  }

  // The containers a task reads per associated particle, each by its 'kind' in AssocContainerPath. The signal and,
  // with mixed events, its mixed event are always read; the sideband and its mixed event are a pair a task may leave
  // empty (the WPDG task has no sideband), and their pointers in LoadedAssocData then stay null.
  struct AssocContainerKinds {
    std::string_view signal;
    std::string_view sideband;
    std::string_view meSignal;
    std::string_view meSideband;
  };

  // loadedDataCollection, one entry per associated particle in their order. The containers come from the data file
  // and, when applyME, from the mixed-event file, each opened here with its base path; with the cache read
  // nothing is opened or read, and the entry holds the name alone. (The WPDG task opens the data file once more, for
  // its trigger: read-only, and cheaper than two ways of handing a file over.)
  void LoadAssocData(const rapidjson::Value& taskConfig, const AssocContainerKinds& kinds)
  {
    const bool readContainers = RebuildsProjections();
    Logger::Info("{}: {}", GetName(), readContainers ? "Cache DISABLED. Loading heavy THnSparse data..." : "Cache ENABLED. Skipping THnSparse loading.");

    std::unique_ptr<TFile> inputFile, inputMEFile;
    std::string basePath, basePathME;
    if (readContainers) {
      // AssocInputs: the same event first, then the mixed event when it is applied
      const std::vector<AssocInput> inputs = AssocInputs();
      auto open = [&](const AssocInput& input, std::unique_ptr<TFile>& file, std::string& path) {
        file = RootIO::OpenOrThrow(JsonConfig::RequireString(taskConfig, input.fileKey, GetName()), "READ", GetName());
        path = JsonConfig::RequireString(taskConfig, input.basePathKey, GetName());
      };
      open(inputs.front(), inputFile, basePath);
      if (applyME)
        open(inputs.back(), inputMEFile, basePathME);
    }

    auto read = [&](TFile* file, std::string_view path, const AnalysisStructures::AssocParticleConfig& config, std::string_view kind) {
      return RootIO::GetUniqueOrThrow<THnSparseF>(file, AssocContainerPath(path, config, kind), GetName());
    };

    for (const auto& config : assocParticles) {
      AnalysisStructures::LoadedAssocData data;
      data.name = config.name;
      if (readContainers) {
        data.h5DataSignal = read(inputFile.get(), basePath, config, kinds.signal);
        // The others are cut with the signal's bin indices: read, then required to have its axes
        auto readLikeSignal = [&](TFile* file, std::string_view path, std::string_view kind) {
          auto container = read(file, path, config, kind);
          RequireSameAxesAsSignal(data.h5DataSignal.get(), inputFile->GetName(), container.get(), file->GetName());
          return container;
        };
        if (!kinds.sideband.empty())
          data.h5DataSideband = readLikeSignal(inputFile.get(), basePath, kinds.sideband);
        if (applyME) {
          data.h5DataMESignal = readLikeSignal(inputMEFile.get(), basePathME, kinds.meSignal);
          if (!kinds.meSideband.empty())
            data.h5DataMESideband = readLikeSignal(inputMEFile.get(), basePathME, kinds.meSideband);
        }
      }
      loadedDataCollection.push_back(std::move(data));
    }
  }

  // 'window_efficiency' of corrections.particles.Pi (DESIGN_NOTES.md section 13, "The ε_win design"), the pion's only
  // (kSpeciesSpecificCorrections), and only for reconstructed pairs, the ones a window can have been applied to. 'source' says where it comes
  // from: "mc", mc_correction_task's ε_win^MC, in the corrections file; "data", data_correction_task's from fits of the data (pion_window), in
  // the purity file (PurityFilePath).
  AnalysisStructures::WindowEfficiencyCorrection ParseWindowEfficiency(const rapidjson::Value& node, const std::string& errCtx) const
  {
    if (!ReadsOnlineWeightedContainers())
      throw std::runtime_error(std::format(
        "[FATAL] {}: these are generator-level containers, filled without the n sigma window: "
        "there is no window loss to correct.",
        errCtx));
    return {RequireMultDependence(node, "mult", errCtx), RequireCorrectionSource(node, errCtx)};
  }

  // 'primary_fraction' of corrections.particles.Pi (DESIGN_NOTES.md section 13, "The π"), the pion's only
  // (kSpeciesSpecificCorrections), for pairs that can hold secondaries (PairsHoldSecondaries). 'mult' and 'source' are
  // declared as for the window efficiency, so that the binned and the data ones, when they come, are a value and not a
  // new key; until then each stops the run.
  AnalysisStructures::PrimaryFractionCorrection ParsePrimaryFraction(const rapidjson::Value& node, const std::string& errCtx) const
  {
    if (!PairsHoldSecondaries())
      throw std::runtime_error(std::format("[FATAL] {}: these pairs are of true primary pions: there is no secondary to remove.", errCtx));
    const AnalysisStructures::PrimaryFractionCorrection primaryFraction{RequireMultDependence(node, "mult", errCtx), RequireCorrectionSource(node, errCtx)};
    if (primaryFraction.mult == AnalysisStructures::MultDependence::Binned)
      throw std::runtime_error(std::format("[FATAL] {}: 'mult' \"binned\" is not implemented: mc_correction_task writes the fraction multiplicity-integrated only. Use \"integrated\".", errCtx));
    if (primaryFraction.source == AnalysisStructures::CorrectionSource::Data)
      throw std::runtime_error(std::format(
        "[FATAL] {}: 'source' \"data\", a template fit of the data, is not implemented yet "
        "(DESIGN_NOTES.md section 13). Use \"mc\".",
        errCtx));
    return primaryFraction;
  }

  // The two choices of the feed-down, read from the configuration and written in Applied with the same spelling
  inline static constexpr std::array<std::pair<std::string_view, AnalysisStructures::NeutralXi>, 2> kNeutralXi{
    {{"mc", AnalysisStructures::NeutralXi::MC}, {"twice_charged", AnalysisStructures::NeutralXi::TwiceCharged}}};
  inline static constexpr std::array<std::pair<std::string_view, AnalysisStructures::XiShape>, 2> kXiShapes{
    {{"fit", AnalysisStructures::XiShape::Fit}, {"mc", AnalysisStructures::XiShape::MC}}};

  // 'feed_down' of corrections.particles.Lambda and AntiLambda (DESIGN_NOTES.md section 13, "The Λ feed-down"), for pairs
  // that can hold secondaries.
  AnalysisStructures::FeedDownCorrection ParseFeedDown(const rapidjson::Value& node, const std::string& errCtx) const
  {
    if (!PairsHoldSecondaries())
      throw std::runtime_error(std::format("[FATAL] {}: these pairs are of true primary Lambda: there is no feed-down to remove.", errCtx));
    JsonConfig::RequireKnownKeys(node, {"neutral_xi", "xi_shape"}, errCtx);
    return {JsonConfig::RequireEnum(node, "neutral_xi", kNeutralXi, errCtx), JsonConfig::RequireEnum(node, "xi_shape", kXiShapes, errCtx)};
  }
  // Whether 'particle' takes part in a feed-down, which is made from the corrected yields of the Xi and subtracted from
  // those of the species that has it
  bool TakesPartInFeedDown(const std::string& particle) const
  {
    return corrections && (corrections->FeedDownOf(particle) || (particle == IONames::kXiParticle && corrections->AppliesFeedDownToAny()));
  }
  // For the messages and the record of what was applied
  static std::string DescribeFeedDown(const AnalysisStructures::FeedDownCorrection& correction)
  {
    return std::format("neutral_xi {}, xi_shape {}", JsonConfig::EnumName(kNeutralXi, correction.neutralXi), JsonConfig::EnumName(kXiShapes, correction.xiShape));
  }
  std::string AppliedFeedDown(const std::string& particle) const
  {
    const AnalysisStructures::FeedDownCorrection* feedDown = corrections ? corrections->FeedDownOf(particle) : nullptr;
    return feedDown ? DescribeFeedDown(*feedDown) : IONames::kNotApplied;
  }

  // Where a correction of the pion is measured, spelled the same in every key that says it
  static AnalysisStructures::CorrectionSource RequireCorrectionSource(const rapidjson::Value& node, std::string_view errCtx)
  {
    using AnalysisStructures::CorrectionSource;
    return JsonConfig::RequireEnum<CorrectionSource>(node, "source", {{"data", CorrectionSource::Data}, {"mc", CorrectionSource::MC}}, errCtx);
  }
  // For the messages, the choice RequireCorrectionSource reads
  static std::string_view DescribeSource(AnalysisStructures::CorrectionSource source)
  {
    return source == AnalysisStructures::CorrectionSource::Data ? "data" : "MC";
  }

  // The corrections of corrections.particles that apply to some species only, and those species
  inline static const std::map<std::string, std::vector<std::string>> kSpeciesSpecificCorrections{
    {"feed_down", IONames::kFeedDownSpecies},
    {"primary_fraction", {IONames::kPionParticle}},
    {"window_efficiency", {IONames::kPionParticle}}};

  // For the messages, the choice RequireMultDependence reads
  static std::string_view DescribeMultDependence(AnalysisStructures::MultDependence mult)
  {
    return mult == AnalysisStructures::MultDependence::Binned ? "per multiplicity class" : "multiplicity-integrated";
  }

  // A per-class or multiplicity-integrated choice, spelled the same in every key that makes one
  static AnalysisStructures::MultDependence RequireMultDependence(const rapidjson::Value& node, const char* key, std::string_view errCtx)
  {
    return JsonConfig::RequireEnum<AnalysisStructures::MultDependence>(
      node, key, {{"binned", AnalysisStructures::MultDependence::Binned}, {"integrated", AnalysisStructures::MultDependence::Integrated}}, errCtx);
  }

  // The sideband and the mixed events are cut with the bin indices of the signal (DataCell) and divided by or
  // subtracted from it bin by bin; the binnings are resolved from the signal alone (ResolveBinningAndCache). A
  // container with other axes would be read from the wrong cells, and TH1::Divide does not stop on different edges.
  // The most likely cause is a mixed event of another production, which comes from its own file.
  void RequireSameAxesAsSignal(const THnSparse* signal, std::string_view signalFile, const THnSparse* other, std::string_view otherFile) const
  {
    if (other->GetNdimensions() != signal->GetNdimensions())
      throw std::runtime_error(std::format("[FATAL] {}: '{}' in '{}' has {} axes and '{}' in '{}' {}: they are cut and combined bin by bin.",
                                           GetName(), signal->GetName(), signalFile, signal->GetNdimensions(), other->GetName(), otherFile,
                                           other->GetNdimensions()));
    for (int axis = 0; axis < signal->GetNdimensions(); ++axis) {
      const std::string_view title = signal->GetAxis(axis)->GetTitle();
      const std::string what = title.empty() ? std::format("axis {}", axis) : std::format("axis {} ({})", axis, title);
      BinningUtils::RequireSameAxis(signal->GetAxis(axis), other->GetAxis(axis), std::format("{} {} in '{}'", signal->GetName(), what, signalFile),
                                    std::format("{} {} in '{}'", other->GetName(), what, otherFile), GetName());
    }
  }
};
