#pragma once

#include "AnalysisSettings.h"
#include "AnalysisStructures.h"
#include "CanvasManager.h"
#include "DynamicRooFitter.h"
#include "FitConfigManager.h"
#include "FitQualityRecorder.h"
#include "HistogramUtils.h"
#include "IAnalysisTask.h"
#include "IONames.h"
#include "JsonConfigHelpers.h"
#include "Logger.h"
#include "PlotSummaries.h"
#include "RootIOHelpers.h"
#include "TrainConfig.h"

#include "TCanvas.h"
#include "TFile.h"
#include "TH2.h"
#include "TH3.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

class DataCorrectionTask : public IAnalysisTask
{
 public:
  // Tells the WorkflowManager which JSON node to pass to this task
  // The task's name, spelled once: GetName() and its prefix in the registry (WorkflowManager)
  inline static const std::string kName{"data_correction_task"};
  std::string GetName() const override { return kName; }

  void Init(const rapidjson::Value& taskConfig, const AnalysisSettings& globalSettings) override
  {
    Logger::Info("{}: INITIALIZING...", GetName());

    globalCfgs = globalSettings; // Store the global settings for later use

    provenance = RootIO::StartProvenance(JsonConfig::Serialize(taskConfig));

    // 1. Open input file, extract 3D histograms to RAM, and immediately close it
    std::string inputPath = JsonConfig::RequireString(taskConfig, "input_data_file", GetName());
    std::unique_ptr<TFile> inputFile = RootIO::OpenOrThrow(inputPath, "READ", GetName());

    // 2. Open the output file: one for every particle of the block. UPDATE and this binning's
    // subtree cleared, not RECREATE: the file holds one subtree per binning_name, and another
    // scheme's must survive this one's run (CLAUDE.md, How a task opens the file it writes).
    std::string outputDir = JsonConfig::RequireString(taskConfig, "output_dir", GetName());

    // Prefix to specify the type of analysis (Data vs MCClosure)
    outputPrefix = JsonConfig::OptionalString(taskConfig, "output_prefix", "", GetName());
    outputFile = RootIO::OpenOrThrow(std::format("{}{}{}", outputDir, outputPrefix, IONames::kPurityFile), "UPDATE", GetName());

    // CCDB-ready maps live under outputDir/{binningName}/ on disk, one file each, since the ROOT object inside must
    // be named literally "ccdb_object", at the top of the file (RootIO::WriteCcdbFile). Same layout as
    // MCCorrectionTask, so the two kinds of correction sit side by side.
    ccdbOutputDir = std::format("{}{}/", outputDir, globalCfgs.binningName);
    RootIO::CreateDirectoriesOrThrow(ccdbOutputDir, GetName());

    // 3. The fit configuration, kept in a file of its own for physics tuning, before the purities that declare their
    // cells in it. A snapshot in the provenance, not a path: this is the file being edited while the fits are tuned,
    // so knowing which one it was says nothing about what was in it.
    std::string fitCfgPath = JsonConfig::RequireString(taskConfig, "fit_config_file", GetName());
    provenance["fit_config"] = JsonConfig::ReadFileText(fitCfgPath);
    fitConfigManager = std::make_unique<FitConfigManager>(fitCfgPath);

    // 4. The train record of the input and its correlation devices: each purity below, and the pion's window, is of the
    // candidates of some of them, and is compared with those (PairsWithCandidatesFrom).
    const std::vector<TrainConfig::Record> records = TrainConfig::Load(inputPath, GetName());
    const std::vector<TrainConfig::Device> correlations = TrainConfig::CorrelationDevices(records);

    // 5. The purities to fit
    auto particles = JsonConfig::RequireArray(taskConfig, "purity_particles", GetName());

    int pIdx = 0;
    for (const auto& entry : particles) {
      const std::string ctx = std::format("{} purity_particles[{}]", GetName(), pIdx++);
      JsonConfig::RequireKnownKeys(entry, {"name", "purity_key", "hist_name", "rebinning_pt"}, ctx);
      std::string particle = JsonConfig::RequireString(entry, "name", ctx);
      std::string purityKey = JsonConfig::RequireString(entry, "purity_key", ctx);
      std::string histName = JsonConfig::RequireString(entry, "hist_name", ctx);
      const std::vector<TrainConfig::Device> pairDevices = TrainConfig::PairsWithCandidatesFrom(records, histName, correlations, ctx);
      provenance[TrainConfig::ProvenanceKey(std::format("purity_{}", purityKey))] = TrainConfig::Describe(pairDevices);
      const auto configs = AddPurityFit(particle, purityKey, RootIO::GetUniqueOrThrow<TH3F>(inputFile.get(), histName, GetName()),
                                        std::format("{} in '{}'", histName, inputPath), JsonConfig::TryEdges(entry, "rebinning_pt", ctx),
                                        /*ccdbMap=*/true);
      CheckFitWindowsAgainstTrain(particle, purityKey, configs, pairDevices);
      candidateCuts[purityKey] = TrainConfig::OnlineCuts(pairDevices, particle, ctx);
    }

    // Required, null for none: a block must be able to switch it off under a parent that has it (CLAUDE.md, Configuration).
    if (const rapidjson::Value* pionNode = JsonConfig::RequireObjectOrNull(taskConfig, "pion_window", GetName()))
      InitPionWindow(*pionNode, inputFile.get(), inputPath, records, correlations);

    // Last, once the whole configuration has been read: a mistake in it must not cost the previous production.
    RootIO::ClearPath(outputFile.get(), {globalCfgs.binningName});
  }

  void Run() override
  {
    Logger::Info("{}: RUNNING FITS...", GetName());

    for (int multBin : BinningUtils::BinIndices(multBinning))
      FitClassOfAll(multBin);

    // The union of the classes, fitted on its merged mass distribution like any class: a purity is a ratio, and an
    // average of the classes' would not be it. Written next to them, for what compares a class with the whole; not
    // in the CCDB map, which O2 reads class by class.
    if (BinningUtils::HasMultUnion(multBinning))
      FitClassOfAll(std::nullopt);
  }

  void Terminate() override
  {
    Logger::Info("{}: TERMINATING AND SAVING...", GetName());

    // 1. The provenance, the stamp and the fit quality
    RootIO::WriteProvenance(outputFile.get(), globalCfgs.binningName, provenance);

    // The pT binning is the axis of each purity spectrum; the multiplicity binning is
    // in the names, and stamped (RootIO::RequireMatchingBinningStamp).
    TDirectory* schemeDir = RootIO::MakePath(outputFile.get(), {globalCfgs.binningName});
    RootIO::WriteBinningStamp(schemeDir, RootIO::kStampMult, multBinning);
    // The purity keys this file holds, for a reader with no configuration: those of the fits, and the counted pion's,
    // which pion_window composes from them.
    std::vector<std::string> purityKeys;
    for (const auto& purity : purityFits)
      purityKeys.push_back(purity.purityKey);
    if (countedPion)
      purityKeys.push_back(IONames::kCountedPionPurityKey);
    RootIO::WriteTable(schemeDir, IONames::kPurityKeys, purityKeys);
    fitQuality.Write(schemeDir, GetName());
    TrainConfig::WriteCandidateCuts(outputFile.get(), globalCfgs.binningName, candidateCuts);
    // The selection the window efficiency is of, for the correlation tasks to compare with their pairs'
    // (CorrelationTaskBase::CheckPionWindowCorrectedOnce), where mc_correction_task stamps ε_win^MC's
    if (countedPion)
      TrainConfig::WritePionSelection(outputFile.get(), IONames::CorrectionStampPath(globalCfgs.binningName, IONames::CorrectionMap::WindowEfficiency), countedPion->selection);

    // 2. Write the CCDB-ready maps, one file per particle, object named "ccdb_object"
    for (auto& purity : purityFits) {
      if (!purity.h2PurityCCDB)
        continue;

      std::string ccdbPath = std::format("{}{}h2PurityMap{}.root", ccdbOutputDir, outputPrefix, purity.purityKey);
      RootIO::WriteCcdbFile(ccdbPath, purity.h2PurityCCDB.get(), provenance, GetName());
    }
    for (const auto& [purityKey, h2Peak] : peakMaps)
      RootIO::WriteCcdbFile(std::format("{}{}h2PeakMap{}.root", ccdbOutputDir, outputPrefix, purityKey), h2Peak.get(), provenance, GetName());

    // 3. Close the output file, then draw the summaries from it, as anyone else would read it (PlotSummaries)
    const std::string fileName = outputFile->GetName();
    outputFile->Close();
    PlotSummaries::WriteInto(fileName, GetName(), {globalCfgs.binningName});

    Logger::Info("{}: DONE.", GetName());
  }

 private:
  AnalysisSettings globalCfgs;

  CanvasManager canvasManager;

  std::string ccdbOutputDir;
  std::string outputPrefix;

  // Filled in Init, written into the output file in Terminate
  std::map<std::string, std::string> provenance;

  std::unique_ptr<TFile> outputFile;
  std::vector<AnalysisStructures::PurityFit> purityFits;
  std::map<std::string, std::unique_ptr<TH2D>> peakMaps; // by purity key, of the species cut in mass online
  FitQualityRecorder fitQuality;                         // every fit of every particle, both binnings

  // Read from the input file in Init(), never from the configuration
  std::vector<double> multBinning;

  std::unique_ptr<FitConfigManager> fitConfigManager{nullptr};

  // The pion as the pairs count it ('pion_window', DESIGN_NOTES.md section 13, "The ε_win design"): the selection of the
  // pairs, from the train record of the input, and the side of the producer's TOF threshold each bin of the analysis
  // binning is on, asked in Init so that a threshold inside a bin stops the run before the output is cleared.
  struct CountedPion {
    TrainConfig::PionSelection selection;
    // The first pT bin whose pions use the TOF in the PID: the rule is monotonic in pT (none below the threshold, all
    // from it up, all with the old rule), so the bins from this one up are counted with the TOF; NBins when none is.
    int firstBinWithTOF;
  };
  std::optional<CountedPion> countedPion;
  // The cuts of the candidates of each purity, by its key, from the train record of the input; empty where not known
  std::map<std::string, TrainConfig::CandidateCuts> candidateCuts;
  // The keys fitted for it. They are fixed here, not written in the task's configuration: pion_window passes them to
  // AddPurityFit itself, as the loop over purity_particles passes the keys of its entries, and they appear in the
  // configurations only as the names of their fitConfig sections. What is written from them is
  // IONames::kCountedPionPurityKey, which the correlation tasks read.
  inline static const std::string kPiTPC{"pi_tpc"};             // nσ_TPC of every pion, with TOF or without
  inline static const std::string kPiTOFInTPC{"pi_tof_in_tpc"}; // nσ_TOF of the pions with TOF in the TPC window
  inline static const std::string kPiTPCInTOF{"pi_tpc_in_tof"}; // nσ_TPC of the pions with TOF in the TOF window

  // Which of the two binnings a spectrum is produced at. One parameter and not
  // three because the edges, the bin mapping and the name suffix are three faces
  // of a single choice: passed separately, nothing would stop them disagreeing.
  using SpectrumBinning = IONames::SpectrumBinning;

  // A purity spectrum and, on its axis, the edges of the mass window each of its bins was integrated in, the fraction of
  // the signal inside it and the fitted peak.
  struct PuritySpectrum {
    std::unique_ptr<TH1> purity;
    std::unique_ptr<TH1> windowLow;
    std::unique_ptr<TH1> windowHigh;
    // The fraction of the signal pdf inside the window, over the observable's range: the efficiency of the window for
    // the signal. Of the pion it makes the window efficiency (WriteCountedPion); of the other species it is applied to
    // nothing.
    std::unique_ptr<TH1> signalFraction;
    std::unique_ptr<TH1> peakCentre;
    std::unique_ptr<TH1> peakWidth;
  };

  // The fits of one class: at the analysis binning, and at the source binning when 'rebinning_pt' asked for a coarser
  // analysis binning.
  struct ClassFit {
    PuritySpectrum analysis;
    std::optional<PuritySpectrum> source;
    // What the CCDB map takes: the source binning's (FillCCDBColumn checks the axis)
    const TH1* CcdbColumn() const { return source ? source->purity.get() : analysis.purity.get(); }
  };

  // Every particle in one multiplicity class (none: the union, which the CCDB maps do not take: O2 reads them class by
  // class), and the pion as the pairs count it, from the fits of its keys
  void FitClassOfAll(std::optional<int> multBin)
  {
    std::map<std::string, PuritySpectrum> spectra;
    for (auto& purity : purityFits) {
      ClassFit fit = FitClass(purity, multBin);
      if (multBin && purity.h2PurityCCDB)
        FillCCDBColumn(purity, *multBin, fit.CcdbColumn());
      // The peak integrated over multiplicity: of the union, or of the only class when there is no union
      if (TrainConfig::FindMassWindowOptions(purity.particle) && (!multBin || !BinningUtils::HasMultUnion(multBinning)))
        peakMaps[purity.purityKey] = MakePeakMap(fit.analysis);
      spectra.emplace(purity.purityKey, std::move(fit.analysis));
    }
    // The pion as the pairs count it combines three of the keys fitted above, the pion_window ones
    if (countedPion)
      WriteCountedPion(spectra.at(kPiTPC), spectra.at(kPiTOFInTPC), spectra.at(kPiTPCInTOF), multBin);
  }

  // The purity of one multiplicity class (none: of the union of the classes), fitted and written into the summary
  // directory. The binning the class is a bin of follows from the class.
  ClassFit FitClass(AnalysisStructures::PurityFit& purity, std::optional<int> multBin)
  {
    // The union is a binning of one class, so that it is fitted, named and recorded as a class is.
    const std::vector<double> classes = multBin ? multBinning : BinningUtils::Whole(multBinning);
    const int classBin = multBin.value_or(0);

    // Once per binning: fit, write.
    auto fitAt = [&](SpectrumBinning which) {
      PuritySpectrum spectrum = CreatePuritySpectrum(purity, classes, classBin, which);
      // The source-binning spectrum in a subdirectory of its own rather than next to the analysis one, created by the
      // write itself: it exists if and only if something was written into it.
      RootIO::MakePath(outputFile.get(), IONames::SummaryPath(globalCfgs.binningName, which))->cd();
      for (const auto& h : {spectrum.purity.get(), spectrum.windowLow.get(), spectrum.windowHigh.get(), spectrum.signalFraction.get(),
                            spectrum.peakCentre.get(), spectrum.peakWidth.get()}) {
        h->Write(nullptr, TObject::kOverwrite);
      }
      return spectrum;
    };
    ClassFit fit{fitAt(SpectrumBinning::Analysis), std::nullopt};

    // When 'rebinning_pt' asked for a coarser analysis binning, the purity is produced at the source binning as well.
    // It is a second full set of fits, not a reshaping of the first: a purity is a ratio, so the fine values cannot be
    // recovered from the merged ones. It is not what the analysis uses - a per-candidate correction needs the fine
    // one. Without a merge the analysis spectrum IS at the source binning and fitting it twice would be wasted work.
    // FillCCDBColumn checks the axis, so that a coarse spectrum can never reach the map.
    if (purity.rebinningPt)
      fit.source = fitAt(SpectrumBinning::Source);
    return fit;
  }

  // Builds one purity spectrum: for every bin, fits the mass distribution obtained
  // by merging the source bins it covers and reads S/(S+B) off the fit. At the
  // source binning each bin covers exactly itself. The same holds on the
  // multiplicity axis: class 'classBin' of 'classes' (multBinning itself, or its union: an index of
  // 'classes', not of multBinning) covers the bins of multBinning between its edges.
  PuritySpectrum CreatePuritySpectrum(AnalysisStructures::PurityFit& purity, std::span<const double> classes, int classBin,
                                      SpectrumBinning which)
  {
    // Every particle's fits in a directory of its own, per binning: they share the file.
    TDirectory* fitDir = RootIO::MakePath(outputFile.get(), IONames::PurityFitsPath(globalCfgs.binningName, purity.purityKey, which));
    const bool atSource = (which == SpectrumBinning::Source);
    const std::vector<double>& binning = atSource ? purity.sourceBinning : purity.AnalysisBinning();
    const std::string nameSuffix{IONames::BinningSuffix(which)};
    const std::string titleSuffix = atSource ? ", source binning" : "";
    // The purity_key as a TLatex label: an underscore would make the rest a subscript ("pi_tpc").
    std::string label = purity.purityKey;
    std::ranges::replace(label, '_', ' ');

    const std::string multTag = IONames::MultTag(classes, classBin);
    PuritySpectrum spectrum;
    spectrum.purity = HistogramUtils::MakeHistogram<TH1F>(IONames::Purity(purity.purityKey, multTag, which), "; p_{T} (GeV/#it{c}); S/(S+B)", binning);
    // In double: the edges are compared with the online ones, which a float would round.
    auto make = [&](const std::string& name, std::string_view yTitle) {
      return HistogramUtils::MakeHistogram<TH1D>(name, std::format("; p_{{T}} (GeV/#it{{c}}); {}", yTitle), binning);
    };
    using IONames::PeakQuantity, IONames::WindowEdge;
    spectrum.windowLow = make(IONames::PurityWindow(purity.purityKey, multTag, WindowEdge::Low, which), "lower edge of the integrated mass window");
    spectrum.windowHigh = make(IONames::PurityWindow(purity.purityKey, multTag, WindowEdge::High, which), "upper edge of the integrated mass window");
    spectrum.signalFraction = make(IONames::PuritySignalFraction(purity.purityKey, multTag, which), "fraction of the signal in the integrated window");
    spectrum.peakCentre = make(IONames::Peak(purity.purityKey, multTag, PeakQuantity::Centre, which), "centre of the fitted peak");
    spectrum.peakWidth = make(IONames::Peak(purity.purityKey, multTag, PeakQuantity::Width, which), "effective width of the fitted peak");

    const BinningUtils::BinRange mult = BinningUtils::MapToSourceBins(multBinning, classes)[classBin];
    for (int ptBin : BinningUtils::BinIndices(binning)) {
      const std::string cell = IONames::CellTag(classes, classBin, binning, ptBin);
      std::string histName = std::format("h1{}_{}{}", purity.purityKey, cell, nameSuffix);

      const BinningUtils::BinRange pt = atSource ? BinningUtils::BinRange::Single(ptBin) : purity.mappedSourceBins[ptBin];
      std::unique_ptr<TH1> h1Data(static_cast<TH1D*>(purity.h3Source->ProjectionZ(histName.c_str(), mult.first, mult.last, pt.first, pt.last)));
      h1Data->SetDirectory(0);

      // Run Fitter using JSON-based configuration
      AnalysisStructures::FitConfig cfg = fitConfigManager->GetConfig(purity.purityKey, cell);
      DynamicRooFitter fitter(h1Data.get(), cfg);

      fitter.DoFit();
      fitQuality.Add(purity.purityKey, atSource ? FitQualityRecorder::kSourceBinning : FitQualityRecorder::kAnalysisBinning, classes,
                     classBin, binning, ptBin, cfg, fitter.Diagnostics());

      auto res = fitter.ExtractYieldsAndPurity();
      HistogramUtils::SetBinValueAndError(spectrum.purity.get(), ptBin, res.purityAndError);
      HistogramUtils::SetBinValueAndError(spectrum.windowLow.get(), ptBin, {res.signalWindow.min, 0.0});
      HistogramUtils::SetBinValueAndError(spectrum.windowHigh.get(), ptBin, {res.signalWindow.max, 0.0});
      HistogramUtils::SetBinValueAndError(spectrum.signalFraction.get(), ptBin, res.signalFractionAndError);
      // Without an error, as the window edges: they are where a window is put, not a measurement to propagate.
      const AnalysisStructures::SignalPeak peak = fitter.Peak();
      HistogramUtils::SetBinValueAndError(spectrum.peakCentre.get(), ptBin, {peak.centre, 0.0});
      HistogramUtils::SetBinValueAndError(spectrum.peakWidth.get(), ptBin, {peak.width, 0.0});

      // The fit's diagnostic canvas, written into the particle's directory and destroyed
      // per fit, as in PhiFitTask: holding them all for the WriteAll in Terminate would
      // only cost memory, since nothing in the run reads a fit canvas back.
      const std::string cName = IONames::PurityFitCanvas(purity.purityKey, cell, which);
      const std::string title = IONames::CellTitle(label, classes, classBin, binning, ptBin) + titleSuffix;
      TCanvas* cFit = canvasManager.CreateCanvas(cName, title, 800, 800);
      // log: the background under a peak of 1e5-1e8 counts is at 1e-2-1e-4 of it, and it decides the purity
      fitter.DrawFit(cFit, title, /*logY=*/true);
      CanvasManager::DrawAliceLabel(cFit, 0.18, 0.84, "Work in progress", "", 0.045);
      canvasManager.WriteAndDestroy(cName, fitDir);
    }

    return spectrum;
  }

  // One purity to fit, from h3Source (mult, pT, observable), 'origin' naming it in the messages. A coarser analysis
  // binning ('rebinning_pt') is obtained by fitting the MERGED mass distribution of the source bins it covers, not by
  // merging the purities afterwards: a purity is a ratio, and ratios do not add up. 'ccdbMap': whether its purity map is
  // written, for O2 to apply per candidate. Its cells are declared in the fit configuration, whose configuration of
  // each is returned.
  std::map<std::string, AnalysisStructures::FitConfig> AddPurityFit(const std::string& particle, const std::string& purityKey,
                                                                    std::unique_ptr<TH3> h3Source, const std::string& origin,
                                                                    std::optional<std::vector<double>> rebinningPt, bool ccdbMap)
  {
    // Two sources fill this file with purities: purity_particles, one fit of one histogram per entry, written under its
    // purity_key (k0s, xi, ..., and pi_tpc or pi_tof where the pion is still fitted that way); and pion_window, which
    // fits three keys of its own (kPiTPC, kPiTOFInTPC, kPiTPCInTOF) and combines them, bin by bin, into the pion with
    // the selection the pairs use (the TPC below the producer's TOF threshold, TPC and TOF from it up). That
    // combination is written under "pi" and is the only purity stamped with the pairs' selection; the correlation
    // reads "pi" and compares the stamp with the pairs' selection. An entry of purity_particles named "pi" would write,
    // under that name, a pion selected in one variable only, which the correlation would take for the pion of the
    // pairs (or, with pion_window on as well, overwrite it, or be overwritten). So "pi" is reserved: pion_window
    // writes it, purity_particles never does. The pion stays allowed in purity_particles under any other key.
    if (purityKey == IONames::kCountedPionPurityKey) {
      throw std::runtime_error(std::format(
        "[FATAL] {}: the purity key '{}' is reserved for the pion as the pairs count it, which pion_window writes. "
        "Give this entry of purity_particles another purity_key.",
        GetName(), purityKey));
    }
    // A key stands for one set of names in the file and one section of the fitConfig: a second fit under the same key
    // overwrites the first's output and reads the same fit settings. This holds for every key, but it is how the pion
    // usually meets it: pion_window fits pi_tpc itself, so a block that keeps pi_tpc in purity_particles (as the blocks
    // before pion_window do) and turns pion_window on fits it twice. purity_particles is read first, so this stops on
    // pion_window's fit.
    if (std::ranges::any_of(purityFits, [&](const auto& other) { return other.purityKey == purityKey; })) {
      throw std::runtime_error(std::format(
        "[FATAL] {}: the purity key '{}' is fitted twice: twice in purity_particles, or in purity_particles and among "
        "the keys pion_window fits ({}, {}, {}). Rename one of the two.",
        GetName(), purityKey, kPiTPC, kPiTOFInTPC, kPiTPCInTOF));
    }

    // The binning comes from the file, never from the configuration: the loops
    // below address these very bins, and the purity spectrum is built on these
    // very edges. h3 axes: (mult, pT, invariant mass).
    multBinning = globalCfgs.ResolveMultBinning(h3Source->GetXaxis(), origin);
    std::vector<double> sourceBinning = globalCfgs.ResolvePtBinning(particle, h3Source->GetYaxis(), origin);

    // Real bin edges on both axes: the map leaves this framework, so the pT
    // interval a bin stands for must be readable from the object itself.
    std::unique_ptr<TH2F> h2CCDB;
    if (ccdbMap) {
      h2CCDB = HistogramUtils::MakeHistogram<TH2F>(std::format("h2{}Purity", purityKey), ";Multiplicity percentile (%);p_{T} (GeV/#it{c})", multBinning,
                                                   sourceBinning);
    }

    // The mapping between the two binnings is derived by the constructor, so it
    // is not passed here: an analysis edge that is not an edge of the source
    // makes this line throw, before any fit has run.
    purityFits.emplace_back(particle, purityKey, std::move(h3Source), std::move(sourceBinning), std::move(rebinningPt), std::move(h2CCDB));
    const AnalysisStructures::PurityFit& purity = purityFits.back();
    return fitConfigManager->DeclareCells(purityKey, BinningUtils::ClassesAndUnion(multBinning), {purity.sourceBinning, purity.AnalysisBinning()});
  }

  // A purity is that of the pairs of its species only if every cell was integrated in the mass window the correlation
  // device kept the species in (TrainConfig::OnlineMassWindow): 'configs', AddPurityFit's, against the window of
  // 'devices', the correlation devices whose pairs hold these candidates (PairsWithCandidatesFrom). Here, before any
  // fit, as the binnings are checked; the correlation tasks compare the stamped windows again with the device whose
  // pairs they read, which may be of another train (CorrelationTask::CheckPurityWindow). A species not cut in mass
  // online (the pion) has nothing to compare.
  // The devices must agree, as for pion_window. One that selects its own candidates has its own purity, so a subwagon may
  // vary the window; devices that read the producers' tables share one histogram, and with different windows they stop
  // here: that case has no purity per window yet, and would need the block to say which device it is for.
  void CheckFitWindowsAgainstTrain(const std::string& particle, const std::string& purityKey,
                                   const std::map<std::string, AnalysisStructures::FitConfig>& configs,
                                   const std::vector<TrainConfig::Device>& devices) const
  {
    const TrainConfig::MassWindowOptions* options = TrainConfig::FindMassWindowOptions(particle);
    if (!options)
      return;
    const auto online = TrainConfig::OnlineMassWindow(devices, *options, GetName());
    if (!online) {
      Logger::Warn(
        "{}: the integration window of '{}' is not compared here with the online mass window of {}: not known (no train "
        "configuration, or no {} device in it). The correlation tasks compare it.",
        GetName(), purityKey, particle, TrainConfig::kCorrelationTask);
      return;
    }
    // A warning and not a stop, unlike in the correlation: this purity may never be applied to those pairs, and the
    // correlation stops the run if it is (CorrelationTask::PurityWindowsToCompare).
    if (!online->value) {
      Logger::Warn(
        "{}: the correlation devices counted every mass of {} ({}): the purity '{}', integrated in a window, "
        "describes none of their pairs outside it, and cannot be applied to them.",
        GetName(), particle, online->source, purityKey);
      return;
    }
    if (const std::string differing = FitConfigManager::CellsNotIntegratedIn(configs, *online->value, std::nullopt, purityKey); !differing.empty()) {
      throw std::runtime_error(std::format(
        "[FATAL] {}: the purity '{}' is integrated in windows other than the mass window the correlation devices kept {} "
        "in, {} ({}):\n{}Set 'integration_range' of '{}' in the fit configuration to it.",
        GetName(), purityKey, particle, TrainConfig::DescribeMassWindow(online->value), online->source, differing, purityKey));
    }
    Logger::Info("{}: Integration window of '{}': the same as the online mass window of {}, {} ({}).", GetName(), purityKey,
                 particle, TrainConfig::DescribeMassWindow(online->value), online->source);
  }

  // 'pion_window': the pion as the pairs count it, its purity and its window efficiency ε_win from fits of the data
  // (DESIGN_NOTES.md section 13, "The ε_win design"). The window and the producer's TOF rule are the pairs', read from
  // the train record of the input; three purities are fitted, built here from the pion producer's histograms of the
  // pions with TOF (mult, pT, nσ_TPC, nσ_TOF) and without (mult, pT, nσ_TPC):
  //  - pi_tpc, nσ_TPC of every pion, with TOF or without, the TOF axis whole: the population of h3PionTPCnSigma, so the
  //    overrides of a pi_tpc section written for it hold. Below the threshold, the pions as counted;
  //  - pi_tof_in_tpc, nσ_TOF of the pions with TOF in the TPC window; pi_tpc_in_tof, nσ_TPC of those in the TOF window.
  //    Above the threshold the pions are counted in both windows, and these are its two projections.
  // Each is fitted at every pT bin and in both binnings, as any purity: restricted to its side of the threshold, the
  // overrides of the other side would stop the run, or be accepted and never applied. WriteCountedPion takes each bin
  // from the side it is on. No CCDB map: O2 applies none of them, and the pion as counted is not one fit.
  void InitPionWindow(const rapidjson::Value& node, TFile* inputFile, const std::string& inputPath,
                      const std::vector<TrainConfig::Record>& records, const std::vector<TrainConfig::Device>& correlations)
  {
    using Inputs = AnalysisStructures::PionWindowInputs;
    const std::string ctx = std::format("{}.pion_window", GetName());
    JsonConfig::RequireKnownKeys(node, {"producer_path", "rebinning_pt"}, ctx);
    // Where the producer's histograms are: O2Physics paths, so declared (CLAUDE.md, Configuration).
    const std::string producerPath = JsonConfig::RequireString(node, "producer_path", ctx);

    // The selection of the pairs whose pions these histograms hold, the same for every correlation device that counted them
    // (SameOnAllDevices): ε_win is the efficiency of their window, and is stamped with it for the correlation tasks to
    // compare with theirs.
    const std::vector<TrainConfig::Device> pairDevices = TrainConfig::PairsWithCandidatesFrom(records, producerPath, correlations, ctx);
    provenance[TrainConfig::ProvenanceKey("pion_window")] = TrainConfig::Describe(pairDevices);
    std::optional<TrainConfig::Sourced<TrainConfig::PionSelection>> selection = TrainConfig::OnlinePionSelection(pairDevices, ctx);
    if (!selection) {
      throw std::runtime_error(std::format(
        "[FATAL] {}: the window efficiency is that of the window the pairs were counted in, "
        "read from the train configuration of '{}': it has none, or no {} device.",
        ctx, inputPath, TrainConfig::kCorrelationTask));
    }
    if (!selection->value.window) {
      throw std::runtime_error(std::format(
        "[FATAL] {}: the pairs were counted without the n sigma window ({}): there is "
        "no window loss to correct. Remove 'pion_window'.",
        ctx, selection->source));
    }
    // Below the threshold every pion is kept in the TPC window, above it every pion has a TOF signal and is kept in
    // both windows: the two samples the fits describe. With the TOF not required, the pions without it would be
    // counted above the threshold in the TPC window alone, and no fit here describes them; with the old rule, the TOF
    // would be in the PID of the pions that have it at any pT.
    const AnalysisStructures::PionTOFRule& rule = selection->value.producer.tof;
    if (!rule.tofRequired || rule.tofInPID != AnalysisStructures::TOFInPID::FromMinPt) {
      throw std::runtime_error(std::format(
        "[FATAL] {}: the window efficiency from the data needs the TOF required and in "
        "the PID from one threshold (cfgIsTOFChecked on, minPtTOFInPID): {} ({}).",
        ctx, TrainConfig::DescribeTOFRule(rule), selection->source));
    }
    Logger::Info("{}: Window efficiency of the pion for the pairs counted with: {} ({}).", GetName(),
                 TrainConfig::DescribePionSelection(selection->value), selection->source);

    Inputs in(RootIO::GetUniqueOrThrow<THnSparseF>(inputFile, std::format("{}h4PionTPCTOFnSigma", producerPath), GetName()),
              RootIO::GetUniqueOrThrow<TH3F>(inputFile, std::format("{}h3PionTPCnSigmaNoTOF", producerPath), GetName()),
              *selection->value.window, rule, ctx);
    const std::string origin = std::format("the pion window histograms of '{}' in '{}'", producerPath, inputPath);
    const std::optional<std::vector<double>> rebinningPt = JsonConfig::TryEdges(node, "rebinning_pt", ctx);

    // One fit: the pions with TOF projected on the 'observable' nσ axis, 'cuts' on the others, plus those without TOF
    // when given; added, and checked against the window on that axis.
    auto add = [&](const std::string& key, std::vector<HistogramUtils::AxisToCut> cuts, Inputs::Axis observable, const TH3* withoutTOF) {
      std::unique_ptr<TH3> h3 = HistogramUtils::ProjectTHnSparse<TH3>(in.h4WithTOF.get(), cuts, {Inputs::kAxisMult, Inputs::kAxisPt, observable},
                                                                      std::format("h3{}", key));
      h3->SetDirectory(0);
      if (withoutTOF)
        h3->Add(withoutTOF);
      const TAxis* axis = h3->GetZaxis();
      const auto configs = AddPurityFit(IONames::kPionParticle, key, std::move(h3), origin, rebinningPt, /*ccdbMap=*/false);
      return CheckPionWindowFit(key, axis, configs, Inputs::kAxisNames[observable], in.WindowMax(observable));
    };
    // pi_tpc with no range on the TOF axis: THnBase::IsInRange skips an axis without one, so its under- and overflow are in.
    std::string differing = add(kPiTPC, {}, Inputs::kAxisNSigmaTPC, in.h3NoTOF.get());
    differing += add(kPiTOFInTPC, {{Inputs::kAxisNSigmaTPC, in.WindowBins(Inputs::kAxisNSigmaTPC, ctx)}}, Inputs::kAxisNSigmaTOF, nullptr);
    differing += add(kPiTPCInTOF, {{Inputs::kAxisNSigmaTOF, in.WindowBins(Inputs::kAxisNSigmaTOF, ctx)}}, Inputs::kAxisNSigmaTPC, nullptr);
    if (!differing.empty()) {
      throw std::runtime_error(std::format(
        "[FATAL] {}: fits other than what the stamp says, each section's observable over the "
        "producer's nσ axis and every cell integrated in the pairs' window ({}):\n{}"
        "Set 'observable' and 'integration_range' of these sections in the fit configuration.",
        ctx, TrainConfig::DescribeWindow(*selection->value.window), differing));
    }

    // On the binning of the spectra WriteCountedPion fills, pi_tpc's; the other two keys share it: one rebinning_pt, one
    // pT axis of the producer
    const std::vector<double>& edges = std::ranges::find(purityFits, kPiTPC, &AnalysisStructures::PurityFit::purityKey)->AnalysisBinning();
    // Every bin asked, so that one straddling the threshold stops the run here and not after the fits
    int firstBinWithTOF = BinningUtils::NBins(edges);
    for (int ptBin : BinningUtils::BinIndices(edges)) {
      if (rule.UsesTOFInPID(edges[ptBin], edges[ptBin + 1], ctx) && ptBin < firstBinWithTOF)
        firstBinWithTOF = ptBin;
    }
    countedPion = CountedPion{std::move(selection->value), firstBinWithTOF};
  }

  // A fit of pion_window measures the window the stamp says: its observable, one per section (FitConfigManager::GetConfig),
  // is the producer's nσ axis as fitted, 'axis': ε_win is the fraction of the pion inside the window over that range, its
  // under- and overflow out, in data as in MC (DESIGN_NOTES.md section 13); and every cell integrates the pairs' window
  // on that axis, |nσ| < max, as a fixed range. Otherwise ε_win and the purity would be those of another window, and the
  // stamp would not say it. One line per difference, empty when none.
  static std::string CheckPionWindowFit(const std::string& key, const TAxis* axis,
                                        const std::map<std::string, AnalysisStructures::FitConfig>& configs, std::string_view axisName, double max)
  {
    std::string differing;
    const AnalysisStructures::ObservableConfig& obs = configs.begin()->second.obs; // the section's
    if (!AnalysisStructures::SameWindow({obs.min, obs.max}, {axis->GetXmin(), axis->GetXmax()})) {
      differing += std::format("  {}: observable [{}, {}], the producer's {} axis [{}, {}]\n", key, obs.min, obs.max, axisName,
                               axis->GetXmin(), axis->GetXmax());
    }
    if (const std::string cells = FitConfigManager::CellsNotIntegratedIn(configs, {-max, max}, std::nullopt, key); !cells.empty())
      differing += std::format("  {}, the window |{}| < {}:\n{}", key, axisName, max, cells);
    return differing;
  }

  // The pion as the pairs count it, in one class (none: the union), from the fits of the pion_window keys, bin by bin on
  // the side of the producer's TOF threshold the bin is on (CountedPion::firstBinWithTOF):
  //  - below it, the pions are kept in the TPC window alone: purity and ε_win are pi_tpc's;
  //  - above it, in both windows: ε_win = ε_TPC × ε_TOF, ε_TOF from pi_tof_in_tpc and ε_TPC from pi_tpc_in_tof, the two
  //    taken independent (on the true pions of the MC the fraction in both windows is the product of the two to 4e-4,
  //    3 December 2026); the purity is pi_tof_in_tpc's, the purity in the 2D window seen along the TOF axis, which
  //    separates the kaons and protons better. pi_tpc_in_tof's, seen along the other axis, is written under its own key.
  // The purity goes next to the other purities; ε_win where mc_correction_task writes ε_win^MC, under the same names,
  // so that the correlation tasks read either the same way. No window edges: the window is two-dimensional above the
  // threshold, and the stamp records it (IONames::CorrectionStampPath).
  void WriteCountedPion(const PuritySpectrum& tpc, const PuritySpectrum& tofInTPC, const PuritySpectrum& tpcInTOF, std::optional<int> multBin)
  {
    const std::string multTag = IONames::MultTag(multBinning, multBin);

    // Clones, for the type and the axis of the spectra the readers take
    auto emptyCopy = [](const TH1* h, const std::string& name, const char* title) {
      std::unique_ptr<TH1> copy = HistogramUtils::CloneDetached(h, name);
      copy->Reset();
      copy->SetTitle(title);
      return copy;
    };
    const std::unique_ptr<TH1> purity = emptyCopy(tpc.purity.get(), IONames::Purity(IONames::kCountedPionPurityKey, multTag), "; p_{T} (GeV/#it{c}); S/(S+B)");
    const std::unique_ptr<TH1> efficiency =
      emptyCopy(tpc.signalFraction.get(), IONames::CorrectionMapName(IONames::kPionParticle, IONames::CorrectionMap::WindowEfficiency, multTag),
                "; p_{T} (GeV/#it{c}); #varepsilon_{win}");

    for (int ptBin : BinningUtils::BinIndices(BinningUtils::AxisEdges(purity->GetXaxis()))) {
      const bool withTOF = ptBin >= countedPion->firstBinWithTOF;
      const PuritySpectrum& counted = withTOF ? tofInTPC : tpc;
      HistogramUtils::SetBinValueAndError(purity.get(), ptBin, HistogramUtils::GetBinValueAndError(counted.purity.get(), ptBin));
      std::pair<double, double> eps = HistogramUtils::GetBinValueAndError(counted.signalFraction.get(), ptBin);
      if (withTOF) {
        const auto [tpcEps, tpcErr] = HistogramUtils::GetBinValueAndError(tpcInTOF.signalFraction.get(), ptBin);
        eps = {eps.first * tpcEps, std::hypot(eps.second * tpcEps, eps.first * tpcErr)};
      }
      HistogramUtils::SetBinValueAndError(efficiency.get(), ptBin, eps);
    }

    RootIO::MakePath(outputFile.get(), IONames::SummaryPath(globalCfgs.binningName))->cd();
    purity->Write(nullptr, TObject::kOverwrite);
    RootIO::MakePath(outputFile.get(), IONames::CorrectionMapPath(globalCfgs.binningName, IONames::CorrectionMap::WindowEfficiency))->cd();
    efficiency->Write(nullptr, TObject::kOverwrite);
  }

  // The CCDB map of a fitted peak, (pT, IONames::PeakQuantity), for an online window in units of its width. At the analysis
  // binning, unlike the purity's map: that is the binning of the pairs, whose bins the purity is integrated in, so one
  // online window per bin leaves one window per fit.
  static std::unique_ptr<TH2D> MakePeakMap(const PuritySpectrum& spectrum)
  {
    auto h2Peak = HistogramUtils::MakeHistogram<TH2D>("h2Peak", ";p_{T} (GeV/#it{c});", BinningUtils::AxisEdges(spectrum.peakCentre->GetXaxis()),
                                                      std::vector<double>{0.0, 1.0, 2.0});
    auto fill = [&](IONames::PeakQuantity quantity, const TH1* h, const char* label) {
      const int quantityBin = static_cast<int>(quantity);
      h2Peak->GetYaxis()->SetBinLabel(BinningUtils::RootBin(quantityBin), label);
      for (int ptBin = 0; ptBin < h->GetNbinsX(); ++ptBin)
        HistogramUtils::SetBinValueAndError(h2Peak.get(), ptBin, quantityBin, HistogramUtils::GetBinValueAndError(h, ptBin));
    };
    fill(IONames::PeakQuantity::Centre, spectrum.peakCentre.get(), "centre");
    fill(IONames::PeakQuantity::Width, spectrum.peakWidth.get(), "effective width");
    return h2Peak;
  }

  // Copies one multiplicity column into the CCDB map. The map must stay at the
  // source binning whatever the offline analysis chose: O2 applies it to single
  // candidates, so a coarser binning there would be this framework's choice
  // leaking into a correction that is not its own. Edges are compared, not bin
  // counts: two different binnings can have the same number of bins.
  static void FillCCDBColumn(AnalysisStructures::PurityFit& purity, int multBin, const TH1* h1Purity)
  {
    BinningUtils::RequireSameAxis(h1Purity->GetXaxis(), purity.h2PurityCCDB->GetYaxis(),
                                  std::format("spectrum given to the '{}' CCDB map", purity.purityKey),
                                  "that map's pT axis (the source binning)", kName);

    for (int ptBin = 0; ptBin < h1Purity->GetNbinsX(); ++ptBin)
      HistogramUtils::SetBinValueAndError(purity.h2PurityCCDB.get(), multBin, ptBin, HistogramUtils::GetBinValueAndError(h1Purity, ptBin));
  }
};
