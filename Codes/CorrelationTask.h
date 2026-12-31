#pragma once

#include "CorrelationTaskBase.h"
#include "IONames.h"
#include "JsonConfigHelpers.h"
#include "Logger.h"
#include "RootIOHelpers.h"
#include "TrainConfig.h"

#include "TH1.h"
#include "TH2.h"

#include <format>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class CorrelationTask : public CorrelationTaskBase
{
 public:
  enum class RunMode { Legacy = 0,
                       Optimized };

  // The task's name, spelled once: GetName() and its prefix in the registry (WorkflowManager)
  inline static const std::string kName{"correlation_task"};
  std::string GetName() const override { return kName; }
  bool RunsOptimized() const override { return runMode == RunMode::Optimized; }

  void Init(const rapidjson::Value& taskConfig, const AnalysisSettings& globalSettings) override
  {
    Logger::Info("{}: INITIALIZING...", GetName());

    // 1. Settings
    InitCommonFlags(taskConfig, globalSettings);

    applyPurity = JsonConfig::RequireBool(taskConfig, "apply_purity", GetName());

    doMoreQA = JsonConfig::OptionalBool(taskConfig, "do_more_qa", doMoreQA, GetName());
    // Required, with no default: it chooses the engine (CLAUDE.md, Configuration).
    runMode = JsonConfig::RequireEnum<RunMode>(taskConfig, "run_mode",
                                               {{"legacy", RunMode::Legacy}, {"optimized", RunMode::Optimized}}, GetName());
    RequireEngineSettingsSupported();

    // Required, as every key a rename left behind (CLAUDE.md, Configuration): input_prefix and input_output_prefix
    // were their fallbacks until 30 October 2026, and a configuration still using them stops here by name.
    purityPrefix = JsonConfig::RequireString(taskConfig, "purity_prefix", GetName());
    // One file for every particle of a purity production, named by IONames; the window efficiency from the data is in it
    // too. Here, before InitAssocParticles (purity_key is a known key only where it is set) and InitCorrections read it
    // (PurityFilePath).
    purityPath = std::format("{}{}{}", JsonConfig::RequireString(taskConfig, "input_dir_purity", GetName()), purityPrefix, IONames::kPurityFile);
    triggerPrefix = JsonConfig::RequireString(taskConfig, "trigger_prefix", GetName());

    // 2. Load Trigger information from PhiFitTask
    std::string basePathProj = JsonConfig::RequireString(taskConfig, "projections_dir", GetName());
    std::string triggerPath = std::format("{}{}{}", basePathProj, triggerPrefix, IONames::kPhiDataFile);

    std::unique_ptr<TFile> triggerFile = RootIO::OpenOrThrow(triggerPath, "READ", GetName());

    RootIO::PrintProvenance(triggerFile.get(), globalCfgs.binningName,
                            std::format("trigger file '{}'", triggerPath));

    const std::vector<std::string> summaryPath = IONames::SummaryPath(globalCfgs.binningName);
    const std::string triggerSignalPath = RootIO::ObjectPath(summaryPath, IONames::kTriggerSignal);

    h2TriggerSignal = RootIO::GetUniqueOrThrow<TH2D>(triggerFile.get(), triggerSignalPath, GetName());
    h2TriggerBkgRatio = RootIO::GetUniqueOrThrow<TH2D>(triggerFile.get(), RootIO::ObjectPath(summaryPath, IONames::kTriggerBkgRatio), GetName());
    // How phi_fit_task's input weighted the phi online, compared with the pairs by CheckOnlineCorrections
    const std::optional<OnlineWeighting> triggerPhi = ReadTriggerPhiWeighting(triggerFile.get(), triggerPath, summaryPath);

    // The same exposure the WPDG task has, by a different route: this matrix is written
    // cell by cell by PhiFitTask, so a run where every fit failed leaves it present,
    // correctly binned and entirely zero. From there the normalisation is skipped and
    // the spectra come out as raw counts, which is exactly the failure that went
    // unnoticed in the closure - the object is not missing, it is empty.
    RequireNonEmptyTrigger(h2TriggerSignal.get(), std::format("'{}'", triggerSignalPath), triggerPath,
                           "It is written by phi_fit_task: check its log for fits that did not "
                           "converge, and that it ran on the production this task is reading.");

    // 3. Associated particles, the corrections checked against how the train ran, data loading
    InitAssocParticles(taskConfig);
    InitCorrectionsAndCheckOnline(taskConfig, triggerPhi);
    CheckPhiMassWindows(triggerFile.get(), triggerPath, summaryPath);
    RequirePairsCuts(triggerFile.get(), {{"Phi", "Phi"}}, std::format("trigger file '{}'", triggerPath), "phi_fit_task", /*ofMC=*/false);
    // Here, before the containers are loaded: it needs only the configuration and the train record, and a block that
    // cannot be right stops before the expensive part. The comparison itself waits for the binnings, in LoadPurities.
    const PurityWindows purityWindows = applyPurity ? PurityWindowsToCompare() : PurityWindows{};

    LoadAssocData(taskConfig,
                  {.signal = "DataSignal", .sideband = "DataSideband", .meSignal = "DataMESignal", .meSideband = "DataMESideband"});

    // 4. Output files (opened before the corrections: the cache carries the
    //    binning that everything below is loaded against)
    OpenOutputFiles(taskConfig, doMoreQA);
    ResolveBinningAndCache();

    // 5. Corrections / Purity / Extrapolation, rebinned onto the binning that
    //    was just resolved from the data
    LoadCorrectionsAndExtrapolation(taskConfig);
    if (applyPurity)
      LoadPurities(purityWindows);
    mapFiles.clear(); // read by the two loaders above, and by nothing after Init

    SetupTrendHistograms();
    ClearOwnSection();
  }

  void Run() override
  {
    switch (runMode) {
      case RunMode::Legacy:
        RunLegacy();
        break;
      case RunMode::Optimized:
        RunOptimized();
        break;
      default:
        throw std::runtime_error(std::format("[FATAL] {}: Unknown run mode!", GetName()));
    }
  }

 protected:
  std::optional<std::string> PurityFilePath() const override { return purityPath; }

  const TH1* GetPurityHist(const std::string& particle, int multBin) const override
  {
    // With apply_purity every associated species has one (LoadPurities)
    return applyPurity ? purityCollection.at(particle)[multBin].get() : nullptr;
  }
  // The key LoadPurities read for every class of the species, when GetPurityHist applies it.
  std::optional<std::string> AppliedPurityKey(const AnalysisStructures::AssocParticleConfig& assoc) const override
  {
    return applyPurity ? std::optional<std::string>(assoc.purityKey) : std::nullopt;
  }

  // The error is the phi fit's (PhiFitTask writes it with the yield).
  std::pair<double, double> GetTriggerSignal(int multBin, int ptPhiBin) override
  {
    return HistogramUtils::GetBinValueAndError(h2TriggerSignal.get(), multBin, ptPhiBin);
  }

  double GetTriggerBkgRatio(int multBin, int ptPhiBin) override
  {
    return h2TriggerBkgRatio->GetBinContent(BinningUtils::RootBin(multBin), BinningUtils::RootBin(ptPhiBin));
  }

  std::pair<const TAxis*, const TAxis*> TriggerAxes() const override
  {
    return {h2TriggerSignal->GetXaxis(), h2TriggerSignal->GetYaxis()};
  }

 private:
  RunMode runMode{RunMode::Legacy}; // always set from run_mode, required: initialised only to be determinate

  bool applyPurity{false};
  bool doMoreQA{false};

  std::string purityPrefix{""}, triggerPrefix{""};
  std::string purityPath;

  std::unique_ptr<TH2D> h2TriggerSignal;
  std::unique_ptr<TH2D> h2TriggerBkgRatio;

  // The fact PhiFitTask writes in its summary (IONames::kPhiWeightedOnline). Absent from every file written before
  // 14 November 2026, and when phi_fit_task's input had no train configuration: a warning, the comparison skipped.
  std::optional<OnlineWeighting> ReadTriggerPhiWeighting(TFile* triggerFile, const std::string& triggerPath,
                                                         const std::vector<std::string>& summaryPath) const
  {
    const std::optional<bool> weighted = RootIO::TryReadParameter<bool>(
      RootIO::FindPath(triggerFile, summaryPath), IONames::kPhiWeightedOnline, std::format("trigger file '{}'", triggerPath), GetName());
    if (!weighted) {
      Logger::Warn(
        "{}: the trigger file '{}' does not say whether its phi was weighted online, so the triggers are not "
        "compared with the pairs. Re-run phi_fit_task on it (after Macros/downloadHYOutput.py if its input "
        "has no train configuration).",
        GetName(), triggerPath);
      return std::nullopt;
    }
    return OnlineWeighting{*weighted, std::format("trigger file '{}'", triggerPath)};
  }

  // The phi mass windows phi_fit_task integrated each cell of the triggers in (IONames::PhiMassWindow), against those the
  // correlation device split the pairs with (onlinePhiMassWindows): the trigger yield and the background ratio R
  // describe the signal and sideband pairs only if the windows are the same (DESIGN_NOTES.md section 12). The devices
  // compared are the pairs', not the one phi_fit_task read: a block may take its triggers from the fit of another
  // device, or of another wagon, when that fit is the same (the no_phi and strange_injected blocks). Before the
  // containers are loaded; the run stops once, naming every cell that differs. A window of n sigma follows the fitted
  // peak, so its edges differ in general; a cell without a sideband ([0, 0]) differs from any online sideband that is
  // not empty, its sideband pairs not being subtracted at all. Not compared, with a warning, without a train configuration or with a trigger file written
  // before the stamps (15 November 2026).
  void CheckPhiMassWindows(TFile* triggerFile, const std::string& triggerPath, const std::vector<std::string>& summaryPath) const
  {
    if (!onlinePhiMassWindows) {
      Logger::Warn(
        "{}: the phi mass windows of the triggers are not compared with those of the pairs: not known (no train "
        "configuration).",
        GetName());
      return;
    }
    const auto& [online, source] = *onlinePhiMassWindows;
    using IONames::PhiWindow, IONames::WindowEdge;
    // Looked for once: phi_fit_task writes the four with the trigger matrices, after clearing its subtree
    if (!RootIO::FindPath(triggerFile, summaryPath)->GetKey(IONames::PhiMassWindow(PhiWindow::Signal, WindowEdge::Low).c_str())) {
      Logger::Warn(
        "{}: the trigger file '{}' has no record of the phi mass windows it was integrated in: they are not "
        "compared with those of the pairs. Re-run phi_fit_task to have it.",
        GetName(), triggerPath);
      return;
    }
    auto readEdge = [&](PhiWindow window, WindowEdge edge) {
      return RootIO::GetUniqueOrThrow<TH2D>(triggerFile, RootIO::ObjectPath(summaryPath, IONames::PhiMassWindow(window, edge)), GetName());
    };
    const std::unique_ptr<TH2D> signalLow = readEdge(PhiWindow::Signal, WindowEdge::Low);
    const std::unique_ptr<TH2D> signalHigh = readEdge(PhiWindow::Signal, WindowEdge::High);
    const std::unique_ptr<TH2D> sidebandLow = readEdge(PhiWindow::Sideband, WindowEdge::Low);
    const std::unique_ptr<TH2D> sidebandHigh = readEdge(PhiWindow::Sideband, WindowEdge::High);
    auto windowAt = [](const TH2D* low, const TH2D* high, int multBin, int ptPhiBin) {
      return AnalysisStructures::Range{HistogramUtils::GetBinValueAndError(low, multBin, ptPhiBin).first,
                                       HistogramUtils::GetBinValueAndError(high, multBin, ptPhiBin).first};
    };

    // The cells by the stamps' own axes, the real binnings phi_fit_task fitted on
    const std::vector<double> mult = BinningUtils::AxisEdges(signalLow->GetXaxis());
    const std::vector<double> ptPhi = BinningUtils::AxisEdges(signalLow->GetYaxis());
    std::string differing;
    for (int multBin : BinningUtils::BinIndices(mult)) {
      for (int ptPhiBin : BinningUtils::BinIndices(ptPhi)) {
        const AnalysisStructures::Range signal = windowAt(signalLow.get(), signalHigh.get(), multBin, ptPhiBin);
        const AnalysisStructures::Range sideband = windowAt(sidebandLow.get(), sidebandHigh.get(), multBin, ptPhiBin);
        if (AnalysisStructures::SameWindow(signal, online.signal) && AnalysisStructures::SameWindow(sideband, online.sideband)) {
          continue;
        }
        differing += std::format("  {}: signal {}, sideband {}\n", IONames::CellTag(mult, multBin, ptPhi, ptPhiBin),
                                 AnalysisStructures::DescribeRange(signal),
                                 AnalysisStructures::DescribeFitSideband(sideband == AnalysisStructures::Range{} ? std::nullopt
                                                                                                                 : std::optional(sideband)));
      }
    }
    if (!differing.empty()) {
      throw std::runtime_error(std::format(
        "[FATAL] {}: the phi of the triggers ('{}') was integrated in windows other than "
        "those the correlation device split the pairs with, {} ({}):\n{}"
        "Re-run phi_fit_task with 'integration_range' and 'sideband.range' of 'phi' set "
        "to these windows, or point trigger_prefix at a run of it that integrated in them.",
        GetName(), triggerPath, TrainConfig::DescribePhiMassWindows(online), source, differing));
    }
    Logger::Info("{}: Phi mass windows of the triggers: the same as those of the pairs.", GetName());
  }

  // The purity of each associated species, per multiplicity class
  std::map<std::string, std::vector<std::unique_ptr<TH1>>> purityCollection;

  // The species whose purity is compared with the online selection, with the window each was kept in online.
  using PurityWindows = std::map<std::string, TrainConfig::Sourced<TrainConfig::PtWindows>>;

  // One purity per associated species, by its purity_key (AssocParticleConfig): with apply_purity every species gets
  // one, so none can be left out, and the key is written in the configuration only where it is not the default.
  void LoadPurities(const PurityWindows& windowsToCompare)
  {
    const std::vector<std::string> summaryPath = IONames::SummaryPath(globalCfgs.binningName);

    purityCollection.clear();

    MapFile& purityMapFile = MapFileOf(MapFileKind::Purity);

    std::map<std::string, std::string> speciesOfKeys;
    for (const AnalysisStructures::AssocParticleConfig& assoc : assocParticles)
      speciesOfKeys.emplace(assoc.purityKey, assoc.name);
    RequirePairsCuts(MapFileKind::Purity, speciesOfKeys);

    for (const AnalysisStructures::AssocParticleConfig& assoc : assocParticles) {
      // The key is not in the configuration where it is the default: said here, so the log keeps which purity was used
      Logger::Info("{}: purity of {}: '{}'.", GetName(), assoc.name, assoc.purityKey);
      std::vector<std::unique_ptr<TH1>> purity(BinningUtils::NBins(multBinning));

      for (int multBin : BinningUtils::BinIndices(multBinning)) {
        std::string hName = RootIO::ObjectPath(summaryPath, IONames::Purity(assoc.purityKey, IONames::MultTag(multBinning, multBin)));
        std::unique_ptr<TH1F> h1Pur = RootIO::GetUniqueOrThrow<TH1F>(purityMapFile.file.get(), hName, GetName());

        // Verified, NOT rebinned: a purity is a ratio, and merging its bins would
        // sum the ratios. A coarser purity can only be obtained by fitting the
        // merged mass distribution - see 'rebinning_pt' in the purity config.
        const std::string diff = BinningUtils::Compare(assoc.binning, BinningUtils::AxisEdges(h1Pur->GetXaxis()),
                                                       "analysis binning (data production)", "purity spectrum");
        if (!diff.empty()) {
          throw std::runtime_error(std::format(
            "[FATAL] {}: '{}' in '{}' "
            "is not binned like the data being corrected:\n{}"
            "Set 'rebinning_pt' in the purity configuration so the fits are done at this "
            "binning, or re-run the production whose axis does not match.",
            GetName(), hName, purityMapFile.path, diff));
        }

        purity[multBin] = std::move(h1Pur);
      }

      if (const auto window = windowsToCompare.find(assoc.name); window != windowsToCompare.end()) {
        CheckPurityWindow(purityMapFile, summaryPath, assoc.purityKey, assoc.binning, assoc.name, window->second);
      }

      if (assoc.name == IONames::kPionParticle) {
        CheckCountedPionPurity(assoc.purityKey);
      }

      purityCollection[assoc.name] = std::move(purity);
    }
    Logger::Info("{}: Purities loaded successfully.", GetName());
  }

  // The purity of the pion describes the pions of its selection: applied to pairs counted in another window, or with
  // another TOF rule, it corrects pions they do not hold. data_correction_task's purity of the pion as counted
  // (pion_window) is stamped with the selection of the pairs of its production, compared here
  // (RequirePairsPionSelection); another key (pi_tpc, pi_tof: every pion the producer kept, whatever the window)
  // describes no selection, and is applied with a warning, as the purity when the selection of the pairs is not known.
  void CheckCountedPionPurity(const std::string& purityKey)
  {
    if (purityKey != IONames::kCountedPionPurityKey) {
      Logger::Warn(
        "{}: the purity of Pi ('{}' in the {}) is not that of the pions in the window of the pairs ('{}', from "
        "pion_window of data_correction_task): it is not compared with their selection.",
        GetName(), purityKey, MapFileOf(MapFileKind::Purity).where, IONames::kCountedPionPurityKey);
      return;
    }
    if (!onlinePionSelection) {
      Logger::Warn("{}: the purity of Pi is not compared with the selection of the pairs: not known (no train configuration).", GetName());
      return;
    }
    RequirePairsPionSelection(MapFileKind::Purity, "purity of Pi");
  }

  // A purity describes the candidates in the mass window it was integrated in: applied to pairs kept in another
  // window, or in none, it corrects the wrong ones (DESIGN_NOTES.md section 12). What each associated species becomes,
  // by what is known of it online (onlineMassWindows says what each case means):
  //  - no mass window to have (the pion): not here, CheckCountedPionPurity compares its selection;
  //  - not known (no train configuration): a warning, not compared;
  //  - known, no window: the run stops;
  //  - known, a window: returned, for CheckPurityWindow.
  PurityWindows PurityWindowsToCompare() const
  {
    PurityWindows windows;
    for (const AnalysisStructures::AssocParticleConfig& assoc : assocParticles) {
      const std::string& particle = assoc.name;
      if (!TrainConfig::FindMassWindowOptions(particle)) {
        continue; // the pion: compared through its selection, in LoadPurities (CheckCountedPionPurity)
      }
      if (!onlineMassWindows) {
        Logger::Warn(
          "{}: the purity of {} is not compared with its online mass window: not known (no train "
          "configuration).",
          GetName(), particle);
        continue;
      }
      const auto& online = onlineMassWindows->at(particle);
      if (!online.value) {
        throw std::runtime_error(std::format(
          "[FATAL] {}: the purity of {} is applied, but the correlation device counted "
          "every mass of it ({}): a purity integrated in a window describes none of "
          "the pairs outside it. Switch 'apply_purity' off, or use an input whose "
          "device kept {} in its signal region.",
          GetName(), particle, online.source, particle));
      }
      windows.emplace(particle, TrainConfig::Sourced<TrainConfig::PtWindows>{*online.value, online.source});
    }
    return windows;
  }

  // The mass window each bin of a purity was integrated in, stamped by DataCorrectionTask next to it (two histograms per class,
  // one per edge), against the window the species was kept in online. Every cell of every class is compared, and the run stops once, naming all those
  // that differ. A purity file without the stamp, produced before it existed, is warned about and not compared.
  void CheckPurityWindow(const MapFile& purityMapFile, const std::vector<std::string>& summaryPath,
                         const std::string& purityKey, const std::vector<double>& ptBinning, const std::string& particle,
                         const TrainConfig::Sourced<TrainConfig::PtWindows>& online) const
  {
    auto edgeName = [&](int multBin, IONames::WindowEdge edge) {
      return IONames::PurityWindow(purityKey, IONames::MultTag(multBinning, multBin), edge);
    };
    auto readEdge = [&](int multBin, IONames::WindowEdge edge) {
      return RootIO::GetUniqueOrThrow<TH1D>(purityMapFile.file.get(), RootIO::ObjectPath(summaryPath, edgeName(multBin, edge)), GetName());
    };

    // Looked for once: DataCorrectionTask writes the stamps with the purities, after clearing its subtree, so a file
    // has them for every class or for none.
    if (!RootIO::FindPath(purityMapFile.file.get(), summaryPath)->GetKey(edgeName(0, IONames::WindowEdge::Low).c_str())) {
      Logger::Warn(
        "{}: '{}' has no record of the mass window the purity of {} was integrated in: it is not compared "
        "with the online one. Re-run data_correction_task to have it.",
        GetName(), purityMapFile.path, particle);
      return;
    }

    const std::string ctx = std::format("{}: the pairs of {} ({})", GetName(), particle, online.source);
    std::string differing;
    for (int multBin : BinningUtils::BinIndices(multBinning)) {
      const std::unique_ptr<TH1D> low = readEdge(multBin, IONames::WindowEdge::Low);
      const std::unique_ptr<TH1D> high = readEdge(multBin, IONames::WindowEdge::High);
      for (int ptBin : BinningUtils::BinIndices(ptBinning)) {
        const AnalysisStructures::Range integrated{HistogramUtils::GetBinValueAndError(low.get(), ptBin).first,
                                                   HistogramUtils::GetBinValueAndError(high.get(), ptBin).first};
        if (!AnalysisStructures::SameWindow(integrated, online.value.At(ptBinning[ptBin], ptBinning[ptBin + 1], ctx))) {
          differing += std::format("  {}: {}\n", IONames::CellTag(multBinning, multBin, ptBinning, ptBin),
                                   AnalysisStructures::DescribeRange(integrated));
        }
      }
    }
    if (!differing.empty()) {
      throw std::runtime_error(std::format(
        "[FATAL] {}: the purity of {} ('{}') was integrated in mass windows other than "
        "the one {} was kept in online, {} ({}):\n{}"
        "Run data_correction_task on the train of these pairs, or use an input selected in the window of the purity.",
        GetName(), particle, purityMapFile.path, particle, TrainConfig::DescribeOnlineWindow(online.value),
        online.source, differing));
    }
  }

  // The final signal of one cell in the 'signals' projection cache, which this task writes and a later run reads back.
  std::string FinalSignalName(const AnalysisStructures::AssocParticleConfig& config, int multBin, int ptAssocBin) const
  {
    return std::format("h1Phi{}Final{}", config.name, CellSuffix(config, multBin, ptAssocBin));
  }

  void RunOptimized()
  {
    Logger::Info("{}: RUNNING OPTIMIZED CORRELATIONS AND QA...", GetName());

    const std::vector<std::string> logicalPath = SectionPath();

    // =========================================================================
    // MODE A: SUPER CACHE MANAGEMENT (LEVEL 2)
    // If active, completely bypasses the CorrelationCalculator and heavy loops.
    // =========================================================================
    if (projectionCache == ProjectionCache::Signals) {
      Logger::Info("{}: projection_cache 'signals': reading the cached final signals, skipping the calculator.", GetName());
      // Here, where the numbers are at risk, and not in the run that cannot update the cache.
      Logger::Warn(
        "{}: projection_cache 'signals' reads the signals an earlier run cached, and nothing records which corrections, "
        "purities and background ratios that run applied: they are not verified (DESIGN_NOTES, \"The signal "
        "cache records nothing\").",
        GetName());

      std::vector<TDirectory*> sourceDirs;
      for (size_t pIdx = 0; pIdx < assocParticles.size(); ++pIdx)
        sourceDirs.push_back(ProjectionCacheDir(pIdx, logicalPath));
      // A legacy rebuild empties the same section and writes no final signals
      const std::string ctx = std::format(
        "{} (projection_cache 'signals'; run once with 'rebuild' and run_mode 'optimized' if the "
        "signals were never cached)",
        GetName());

      for (int multBin : BinningUtils::BinIndices(multBinning)) {
        for (size_t pIdx = 0; pIdx < assocParticles.size(); ++pIdx) {
          const auto& config = assocParticles[pIdx];
          for (int ptAssocBin : BinningUtils::BinIndices(config.binning))
            h1PhiAssocNoPtPhi[pIdx][multBin][ptAssocBin] = RootIO::GetUniqueOrThrow<TH1>(
              sourceDirs[pIdx], FinalSignalName(config, multBin, ptAssocBin), ctx);
        }
        GenerateSpectraAndTrends(multBin);
      }
      return;
    }

    // =========================================================================
    // MODE B: STANDARD CALCULATION (If L2 Cache is disabled)
    // The CorrelationCalculator is invoked here (managing L1 Cache internally)
    // =========================================================================
    CorrelationCalculator corrCalculator(CalculatorOptions(doMoreQA));

    for (int multBin : BinningUtils::BinIndices(multBinning)) {
      AccumulateSignals(corrCalculator, multBin);

      // =======================================================================
      // BATCH WRITE: SAVING AGGREGATED SIGNALS FOR L2 CACHE
      // Written only once per multiplicity bin after trigger aggregation; not at all when the projection files are
      // read-only, and the cache then keeps what the run that last wrote it put there.
      // =======================================================================
      if (RebuildsProjections()) {
        Logger::Info("{}: multiplicity class {} done, its signals written to the projection cache.", GetName(),
                     IONames::MultTag(multBinning, multBin));
        for (size_t pIdx = 0; pIdx < assocParticles.size(); ++pIdx) {
          RootIO::MakePath(projectionFiles[pIdx].get(), logicalPath)->cd();
          for (int ptAssocBin : BinningUtils::BinIndices(assocParticles[pIdx].binning)) {
            if (h1PhiAssocNoPtPhi[pIdx][multBin][ptAssocBin]) {
              h1PhiAssocNoPtPhi[pIdx][multBin][ptAssocBin]->SetName(FinalSignalName(assocParticles[pIdx], multBin, ptAssocBin).c_str());
              h1PhiAssocNoPtPhi[pIdx][multBin][ptAssocBin]->Write(nullptr, TObject::kOverwrite);
            }
          }
        }
      }

      GenerateSpectraAndTrends(multBin);
    }
  }
};
