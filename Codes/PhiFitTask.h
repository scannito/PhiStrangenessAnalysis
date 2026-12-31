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
#include "RootIOHelpers.h"
#include "TrainConfig.h"

#include "TDirectory.h"
#include "TFile.h"
#include "TH1.h"
#include "TH2.h"
#include "TH3.h"

#include <format>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

class PhiFitTask : public IAnalysisTask
{
 public:
  // The task's name, spelled once: GetName() and its prefix in the registry (WorkflowManager)
  inline static const std::string kName{"phi_fit_task"};
  std::string GetName() const override { return kName; }

  void Init(const rapidjson::Value& taskConfig, const AnalysisSettings& globalSettings) override
  {
    Logger::Info("{}: INITIALIZING...", GetName());

    globalCfgs = globalSettings; // Store the global settings for later use

    provenance = RootIO::StartProvenance(JsonConfig::Serialize(taskConfig));

    // 1. Input Configuration
    std::string inputPath = JsonConfig::RequireString(taskConfig, "input_data_file", GetName());
    std::unique_ptr<TFile> inputFile = RootIO::OpenOrThrow(inputPath, "READ", GetName());

    basePathData = JsonConfig::RequireString(taskConfig, "base_path_data", GetName());
    h3PhiData = RootIO::GetUniqueOrThrow<TH3F>(inputFile.get(), std::format("{}phi/h3PhiData", basePathData), GetName());

    // Whether the input weighted the phi online, for CorrelationTask to compare with its pairs (IONames::
    // kPhiWeightedOnline). Unknown, so not written, when the input has no train configuration; the parts of a sum must
    // agree, or h3PhiData would mix weighted and unweighted entries.
    const std::vector<TrainConfig::Record> records = TrainConfig::Load(inputPath, GetName());
    const std::vector<TrainConfig::Device> devices = TrainConfig::Devices(records, basePathData, GetName());
    provenance[TrainConfig::ProvenanceKey("data")] = TrainConfig::Describe(devices);
    if (const auto weighted = TrainConfig::WeightedOnline(devices, {"Phi"}, GetName())) {
      phiWeightedOnline = weighted->value.contains("Phi");
      Logger::Info("{}: The phi of '{}' is {}weighted online.", GetName(), basePathData, *phiWeightedOnline ? "" : "not ");
    }

    phiCuts = TrainConfig::OnlineCuts(devices, "Phi", GetName());

    // The binning comes from the file, never from the configuration: the loops
    // below address these very bins. h3PhiData axes: (mult, pT, invariant mass).
    const std::string origin = std::format("h3PhiData in '{}'", inputPath);
    multBinning = globalCfgs.ResolveMultBinning(h3PhiData->GetXaxis(), origin);
    ptPhiBinning = globalCfgs.ResolvePtBinning("Phi", h3PhiData->GetYaxis(), origin);

    // 2. Fit Configuration
    std::string fitCfgPath = JsonConfig::RequireString(taskConfig, "fit_config_file", GetName());
    fitConfigManager = std::make_unique<FitConfigManager>(fitCfgPath);
    CheckFitWindowsAgainstTrain(fitConfigManager->DeclareCells(kFitSection, {multBinning}, {ptPhiBinning}, FitConfigManager::WindowFrom::Config), devices);

    // A snapshot, not a path: this is the file being edited while the fits are
    // tuned, so knowing which one it was says nothing about what was in it.
    provenance["fit_config"] = JsonConfig::ReadFileText(fitCfgPath);

    // 3. Output Configuration
    std::string basePathProj = JsonConfig::RequireString(taskConfig, "projections_dir", GetName());
    std::string outputPrefix = JsonConfig::OptionalString(taskConfig, "output_prefix", "", GetName());

    // UPDATE and this binning's subtree cleared, not RECREATE: the file holds one subtree per
    // binning_name, and another scheme's must survive this one's run (CLAUDE.md, How a task
    // opens the file it writes).
    std::string outputPath = std::format("{}{}{}", basePathProj, outputPrefix, IONames::kPhiDataFile);
    outputFile = RootIO::OpenOrThrow(outputPath, "UPDATE", GetName());
    RootIO::ClearPath(outputFile.get(), {globalCfgs.binningName});

    // Real bin edges on both axes, not 0..N counters: these matrices cross the
    // boundary to CorrelationTask, and with index axes the association to a pT
    // interval would exist only in the shared configuration, unverifiable.
    const std::string axesTitles = ";Multiplicity percentile (%);p_{T} (GeV/#it{c})";

    auto makeTriggerMatrix = [&](const std::string& name, const std::string& title) {
      return HistogramUtils::MakeHistogram<TH2D>(name, title + axesTitles, multBinning, ptPhiBinning);
    };

    h2TriggerSignal = makeTriggerMatrix(IONames::kTriggerSignal, "Raw Signal Yield");
    h2TriggerBkgSigRegion = makeTriggerMatrix("h2TriggerBkgSigRegion", "Bkg in Signal Region");
    h2TriggerBkgSideRegion = makeTriggerMatrix("h2TriggerBkgSideRegion", "Bkg in Sideband Region");
    h2TriggerBkgRatio = makeTriggerMatrix(IONames::kTriggerBkgRatio, "Bkg(SigRegion)/Bkg(Sideband)");

    // In double, as the matrices: the edges are compared with the online ones, which a float would round
    using IONames::PhiWindow, IONames::WindowEdge;
    h2SignalWindowLow = makeTriggerMatrix(IONames::PhiMassWindow(PhiWindow::Signal, WindowEdge::Low), "Signal window, low edge");
    h2SignalWindowHigh = makeTriggerMatrix(IONames::PhiMassWindow(PhiWindow::Signal, WindowEdge::High), "Signal window, high edge");
    h2SidebandWindowLow = makeTriggerMatrix(IONames::PhiMassWindow(PhiWindow::Sideband, WindowEdge::Low), "Sideband window, low edge");
    h2SidebandWindowHigh = makeTriggerMatrix(IONames::PhiMassWindow(PhiWindow::Sideband, WindowEdge::High), "Sideband window, high edge");
  }

  void Run() override
  {
    Logger::Info("{}: RUNNING TRIGGER SIGNAL EXTRACTION...", GetName());

    TDirectory* fitDir = RootIO::MakePath(outputFile.get(), IONames::PhiFitsPath(globalCfgs.binningName));

    for (int multBin : BinningUtils::BinIndices(multBinning)) {
      for (int ptPhiBin : BinningUtils::BinIndices(ptPhiBinning)) {
        const std::string cell = IONames::CellTag(multBinning, multBin, ptPhiBinning, ptPhiBin);
        std::string phiHistName = std::format("h1PhiData_{}", cell);
        const auto mult = BinningUtils::BinRange::Single(multBin), ptPhi = BinningUtils::BinRange::Single(ptPhiBin);
        std::unique_ptr<TH1> h1PhiData(static_cast<TH1D*>(h3PhiData->ProjectionZ(phiHistName.c_str(), mult.first, mult.last, ptPhi.first, ptPhi.last)));
        h1PhiData->SetDirectory(0);

        // Fetch configuration dynamically from JSON
        AnalysisStructures::FitConfig cfg = fitConfigManager->GetConfig(kFitSection, cell);

        // Initialize RooFit Engine
        DynamicRooFitter fitter(h1PhiData.get(), cfg);
        fitter.DoFit();
        fitQuality.Add(kFitSection, FitQualityRecorder::kAnalysisBinning, multBinning, multBin, ptPhiBinning, ptPhiBin, cfg,
                       fitter.Diagnostics());

        auto res = fitter.ExtractYieldsAndPurity();

        // The fitter draws; the canvas, the label, the file and the lifetime are the
        // task's. Written and destroyed here, per cell, and not left to a WriteAll in
        // Terminate: nothing in the run reads a fit canvas back, and holding all of them until
        // the end would only cost memory.
        const std::string canvasName = IONames::PhiFitCanvas(cell);
        const std::string title = IONames::CellTitle("#phi", multBinning, multBin, ptPhiBinning, ptPhiBin);
        TCanvas* cFit = canvasManager.CreateCanvas(canvasName, title, 800, 800);
        fitter.DrawFit(cFit, title, /*logY=*/false); // a peak on a smooth background, which log scale flattens
        CanvasManager::DrawAliceLabel(cFit, 0.18, 0.84, "Work in progress", "", 0.045);
        canvasManager.WriteAndDestroy(canvasName, fitDir);

        // Save the results for CorrelationTask
        HistogramUtils::SetBinValueAndError(h2TriggerSignal.get(), multBin, ptPhiBin, res.signalAndError);
        HistogramUtils::SetBinValueAndError(h2TriggerBkgSigRegion.get(), multBin, ptPhiBin, res.bkgInSignalRegionAndError);
        HistogramUtils::SetBinValueAndError(h2TriggerBkgSideRegion.get(), multBin, ptPhiBin, res.bkgInSidebandAndError);
        HistogramUtils::SetBinValueAndError(h2TriggerBkgRatio.get(), multBin, ptPhiBin, res.bkgRatioAndError);
        HistogramUtils::SetBinValueAndError(h2SignalWindowLow.get(), multBin, ptPhiBin, {res.signalWindow.min, 0.0});
        HistogramUtils::SetBinValueAndError(h2SignalWindowHigh.get(), multBin, ptPhiBin, {res.signalWindow.max, 0.0});
        HistogramUtils::SetBinValueAndError(h2SidebandWindowLow.get(), multBin, ptPhiBin, {res.sidebandWindow.min, 0.0});
        HistogramUtils::SetBinValueAndError(h2SidebandWindowHigh.get(), multBin, ptPhiBin, {res.sidebandWindow.max, 0.0});
      }
    }
  }

  void Terminate() override
  {
    Logger::Info("{}: TERMINATING...", GetName());

    const std::vector<std::string> summaryPath = IONames::SummaryPath(globalCfgs.binningName);
    TDirectory* summaryDir = RootIO::MakePath(outputFile.get(), summaryPath);
    summaryDir->cd();

    h2TriggerSignal->Write(nullptr, TObject::kOverwrite);
    h2TriggerBkgSigRegion->Write(nullptr, TObject::kOverwrite);
    h2TriggerBkgSideRegion->Write(nullptr, TObject::kOverwrite);
    h2TriggerBkgRatio->Write(nullptr, TObject::kOverwrite);
    h2SignalWindowLow->Write(nullptr, TObject::kOverwrite);
    h2SignalWindowHigh->Write(nullptr, TObject::kOverwrite);
    h2SidebandWindowLow->Write(nullptr, TObject::kOverwrite);
    h2SidebandWindowHigh->Write(nullptr, TObject::kOverwrite);
    if (phiWeightedOnline) {
      RootIO::WriteParameter(summaryDir, IONames::kPhiWeightedOnline, *phiWeightedOnline);
    }

    // The trigger matrices cross into CorrelationTask, so this file is a link in
    // the chain and not a by-product: it has to say what produced it.
    RootIO::WriteProvenance(outputFile.get(), globalCfgs.binningName, provenance);

    // The matrices carry their binnings on their axes; the fit canvases carry them only in their names (CellTag), so
    // the binnings are stamped as well, for a reader that looks a fit up by its cell.
    TDirectory* schemeDir = RootIO::MakePath(outputFile.get(), {globalCfgs.binningName});
    RootIO::WriteBinningStamp(schemeDir, RootIO::kStampMult, multBinning);
    RootIO::WriteBinningStamp(schemeDir, RootIO::kStampPtPhi, ptPhiBinning);
    TrainConfig::WriteCandidateCuts(outputFile.get(), globalCfgs.binningName, {{"Phi", phiCuts}});
    fitQuality.Write(schemeDir, GetName());

    outputFile->Close();

    Logger::Info("{}: DONE.", GetName());
  }

 private:
  // The trigger yield and the background ratio R describe the signal and sideband pairs only if every cell was integrated
  // in the windows the correlation device split the pairs with (TrainConfig::OnlinePhiMassWindows): 'configs',
  // DeclareCells', against those of 'devices', the device of the input. Here, before any fit, as the binnings are
  // checked; CorrelationTask compares the stamped windows again with the device whose pairs it reads, which may be
  // another (CorrelationTask::CheckPhiMassWindows). A cell without a sideband differs from the online one, which always
  // exists. Without a record there is nothing to compare, and Load has said so. So the windows of the fit are those of
  // the device it reads: fitting its h3PhiData, filled at every mass, in the windows of another device stops here,
  // although CorrelationTask would accept it; base_path_data is then that other device's.
  void CheckFitWindowsAgainstTrain(const std::map<std::string, AnalysisStructures::FitConfig>& configs,
                                   const std::vector<TrainConfig::Device>& devices) const
  {
    const auto online = TrainConfig::OnlinePhiMassWindows(devices, GetName());
    if (!online)
      return;
    std::string differing; // one line per cell
    for (const auto& [cell, cfg] : configs) {
      const AnalysisStructures::Range& signal = cfg.integration.signalWindow.value(); // DeclareCells requires it
      const std::optional<AnalysisStructures::Range> sideband = cfg.integration.sideband ? std::optional(cfg.integration.sideband->range) : std::nullopt;
      if (!AnalysisStructures::SameWindow(signal, online->value.signal) || !sideband || !AnalysisStructures::SameWindow(*sideband, online->value.sideband))
        differing += std::format("  {}: integrated in {}, sideband {}\n", cell, AnalysisStructures::DescribeRange(signal), AnalysisStructures::DescribeFitSideband(sideband));
    }
    if (!differing.empty()) {
      throw std::runtime_error(std::format(
        "[FATAL] {}: the phi is integrated in windows other than those its correlation device split the pairs with, {} ({}):\n{}"
        "Set 'integration_range' and 'sideband.range' of '{}' in the fit configuration to them, or read the phi from "
        "the device whose pairs these triggers are for (base_path_data).",
        GetName(), TrainConfig::DescribePhiMassWindows(online->value), online->source, differing, kFitSection));
    }
    Logger::Info("{}: Phi mass windows of the fit: the same as those of the pairs, {} ({}).", GetName(),
                 TrainConfig::DescribePhiMassWindows(online->value), online->source);
  }

  AnalysisSettings globalCfgs;

  CanvasManager canvasManager;

  std::string basePathData;
  std::optional<bool> phiWeightedOnline; // from the input's train configuration; empty when it has none
  // The cuts of the phi, from the same configuration, for CorrelationTask to compare with those of its pairs; empty
  // when it has none
  TrainConfig::CandidateCuts phiCuts;

  // Read from the input file in Init(), never from the configuration
  std::vector<double> multBinning;
  std::vector<double> ptPhiBinning;
  std::unique_ptr<TH3F> h3PhiData;

  std::unique_ptr<TFile> outputFile;
  FitQualityRecorder fitQuality;

  // Filled in Init, written into the output file in Terminate
  std::map<std::string, std::string> provenance;

  std::unique_ptr<TH2D> h2TriggerSignal;
  std::unique_ptr<TH2D> h2TriggerBkgSigRegion;
  std::unique_ptr<TH2D> h2TriggerBkgSideRegion;
  std::unique_ptr<TH2D> h2TriggerBkgRatio;

  // The phi mass windows each cell was integrated in, for CorrelationTask (IONames::PhiMassWindow)
  std::unique_ptr<TH2D> h2SignalWindowLow, h2SignalWindowHigh;
  std::unique_ptr<TH2D> h2SidebandWindowLow, h2SidebandWindowHigh;

  // The section of the fit configuration this task fits with. A name fixed by what the
  // task is, unlike DataCorrectionTask's, which comes from each particle's 'purity_key'.
  static constexpr const char* kFitSection = "phi";

  std::unique_ptr<FitConfigManager> fitConfigManager;
};
