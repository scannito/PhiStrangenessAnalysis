#pragma once

#include "AnalysisSettings.h"
#include "AnalysisStructures.h"
#include "EfficiencyCalculator.h"
#include "IAnalysisTask.h"
#include "JsonConfigHelpers.h"
#include "Logger.h"
#include "PlotSummaries.h"
#include "RootIOHelpers.h"
#include "TrainConfig.h"

#include "TDirectory.h"
#include "TFile.h"
#include "TH1.h"
#include "TH2.h"
#include "TH3.h"
#include "THnSparse.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <format>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

class MCCorrectionTask : public IAnalysisTask
{
 public:
  // The mode is defined by EfficiencyCalculator, which is what switches on it;
  // this alias only spares the qualification at every mention below.
  using CorrectionMode = EfficiencyCalculator::ParticleCorrectionMode;

  // Tells the WorkflowManager which JSON node to pass to this task
  // The task's name, spelled once: GetName() and its prefix in the registry (WorkflowManager)
  inline static const std::string kName{"mc_correction_task"};
  std::string GetName() const override { return kName; }

  void Init(const rapidjson::Value& taskConfig, const AnalysisSettings& globalSettings) override
  {
    Logger::Info("{}: INITIALIZING...", GetName());

    globalCfgs = globalSettings; // Store the global settings for later use

    provenance = RootIO::StartProvenance(JsonConfig::Serialize(taskConfig));

    // 1. Check if a list of particle to compute MC corrections is provided
    auto particles = JsonConfig::RequireArray(taskConfig, "mc_particles", GetName());

    // Task-level input file. Required: a particle may point somewhere else with
    // its own "input_mc_file", but there must be a file to fall back on, and an
    // empty string is not one.
    std::string defaultInputFile = JsonConfig::RequireString(taskConfig, "input_mc_file", GetName());

    // 2. Allow JSON to override the internal ROOT directory base path
    mcBasePath = JsonConfig::RequireString(taskConfig, "mc_base_path", GetName());

    outputDir = JsonConfig::RequireString(taskConfig, "output_dir", GetName());
    outputPrefix = JsonConfig::OptionalString(taskConfig, "output_prefix", "", GetName());

    // CCDB-ready per-particle maps live under outputDir/{binningName}/ on disk, one file each, since the ROOT object
    // inside must be named literally "ccdb_object", at the top of the file (RootIO::WriteCcdbFile). Ensure the
    // directory exists — TFile won't create it.
    ccdbOutputDir = std::format("{}{}/", outputDir, globalCfgs.binningName);
    RootIO::CreateDirectoriesOrThrow(ccdbOutputDir, GetName());

    // Required: it changes every number of the maps, so it is declared, not left to a default the provenance would
    // not show (CLAUDE.md, Configuration); the uploader puts it in the maps' CCDB metadata.
    particleCorrectionMode = JsonConfig::RequireEnum<CorrectionMode>(taskConfig, "particle_correction_mode",
                                                                     {{"efficiency_only", CorrectionMode::EfficiencyOnly},
                                                                      {"signal_loss_only", CorrectionMode::SignalLossOnly},
                                                                      {"combined", CorrectionMode::Combined}},
                                                                     GetName());

    // Input files may be shared across particles (default) or overridden per
    // particle via "input_mc_file". Open each distinct file only once, with the production it comes from: its train
    // record (TrainConfig.h) and the device that wrote mc_base_path in it, the same for every particle, as
    // TrainConfig::Describe writes them for the provenance, or "none". Keyed on the path made lexically normal, as
    // CorrelationTaskBase::LoadTrainInputs does, so that one file written two ways is opened once.
    struct InputFile {
      std::unique_ptr<TFile> file;
      std::vector<TrainConfig::Record> records;
      std::vector<TrainConfig::Device> devices; // point into records
      std::string production;
    };
    std::map<std::string, InputFile> openInputFiles;

    auto getOrOpenFile = [&](const std::string& path) -> const InputFile& {
      const auto [input, isNew] = openInputFiles.try_emplace(std::filesystem::path(path).lexically_normal().string());
      if (isNew) {
        input->second.file = RootIO::OpenOrThrow(path, "READ", GetName());
        // A record that is not of this file stops the run, as in every reader of the records: recording it would
        // record a false production. The selection of every particle is read from it and stamped next to its map,
        // for the correlation tasks to compare; the mass windows are not (DESIGN_NOTES.md section 12).
        input->second.records = TrainConfig::Load(path, GetName());
        input->second.devices = TrainConfig::Devices(input->second.records, mcBasePath, GetName());
        input->second.production = TrainConfig::Describe(input->second.devices);
        for (const auto& device : input->second.devices) {
          Logger::Info("{}: '{}' was produced by {}.", GetName(), path, TrainConfig::Source(device));
        }
      }
      return input->second;
    };

    dataCollection.reserve(particles.Size());

    // 3+4. Build the particle list from JSON and load its histograms directly.
    // By convention, histogram paths follow "{dirName}/h3{Name}MCGen",
    // "{dirName}/h4{Name}MCGenAssocReco", "{dirName}/h4{Name}MCReco", where
    // dirName defaults to the lowercased particle name ("dir_name" overrides it).
    // Each entry may specify its own "input_mc_file" — useful when different
    // species live in different MC production files (e.g. K0S vs Xi vs Pi).
    int pIdx = 0;
    for (const auto& p : particles) {
      const std::string ctx = std::format("{} mc_particles[{}]", GetName(), pIdx++);
      JsonConfig::RequireKnownKeys(p, {"name", "dir_name", "input_mc_file", "rebinning_pt", "producer_path", "nsigma_window", "primary_fraction", "feed_down"}, ctx);
      std::string name = JsonConfig::RequireString(p, "name", ctx);
      for (const auto& [key, species] : kSpeciesSpecificKeys) {
        if (JsonConfig::OptionalMember(p, key.c_str()) && std::ranges::find(species, name) == species.end())
          throw std::runtime_error(std::format("[FATAL] {}: '{}' does not apply to {}.", ctx, key, name));
      }
      const rapidjson::Value* windowNode = JsonConfig::TryObject(p, "nsigma_window", ctx);
      const bool primaryFraction = JsonConfig::OptionalBool(p, "primary_fraction", false, ctx);
      const bool feedDown = JsonConfig::OptionalBool(p, "feed_down", false, ctx);
      // Where the producer's histograms are, for all three: O2Physics paths, so declared (CLAUDE.md, Configuration); once,
      // since those of a particle read the same producer, and required by any
      const std::optional<std::string> producerPath =
        windowNode || primaryFraction || feedDown ? std::optional(JsonConfig::RequireString(p, "producer_path", ctx)) : std::nullopt;
      if (!producerPath && JsonConfig::OptionalMember(p, "producer_path"))
        throw std::runtime_error(std::format("[FATAL] {}: 'producer_path' of {} is read only with 'nsigma_window', 'primary_fraction' or 'feed_down'.", ctx, name));

      // Default: the particle name lowercased, which is how the O2 task names
      // its output directories ("lambda", "antilambda"). Override it for a
      // production whose directory of a species is named otherwise: the
      // histogram name still carries the species, only the folder differs.
      std::string dirName = name;
      std::ranges::transform(dirName, dirName.begin(), [](unsigned char c) { return std::tolower(c); });
      dirName = JsonConfig::OptionalString(p, "dir_name", dirName, ctx);

      std::string particleInputFile = JsonConfig::OptionalString(p, "input_mc_file", defaultInputFile, ctx);
      // The task-level key is required, so this only fires on an explicitly
      // empty string, in the JSON or in the per-particle override.
      if (particleInputFile.empty()) {
        throw std::runtime_error(std::format("[FATAL] {}: empty 'input_mc_file' for particle '{}'!", ctx, name));
      }

      // The production the maps of this particle come from, one key per particle: each map is uploaded alone
      const InputFile& input = getOrOpenFile(particleInputFile);
      provenance[TrainConfig::ProvenanceKey(std::format("mc_{}", name))] = input.production;
      // The selection the pion map is counted with, the same in every part of a sum; not known without a record
      if (name == IONames::kPionParticle) {
        pionSelection = TrainConfig::OnlinePionSelection(input.devices, GetName());
        if (pionSelection) {
          Logger::Info("{}: Pion map counted with: {} ({}).", GetName(), TrainConfig::DescribePionSelection(pionSelection->value),
                       pionSelection->source);
        } else {
          Logger::Warn(
            "{}: the selection the pion map is counted with is not known (no train configuration for '{}'): it "
            "is not stamped, and the correlation tasks cannot compare it with that of their pairs.",
            GetName(), particleInputFile);
        }
      }

      candidateCuts[name] = TrainConfig::OnlineCuts(input.devices, name, GetName());

      AnalysisStructures::LoadedMC data;
      data.name = name;

      std::string h3MCGenName = std::format("{}{}/h3{}MCGen", mcBasePath, dirName, name);
      std::string h4MCGenAssocRecoName = std::format("{}{}/h4{}MCGenAssocReco", mcBasePath, dirName, name);
      std::string h4MCRecoName = std::format("{}{}/h4{}MCReco", mcBasePath, dirName, name);

      data.h3MCGen = RootIO::GetUniqueOrThrow<TH3F>(input.file.get(), h3MCGenName, GetName());
      data.h4MCGenAssocReco = RootIO::GetUniqueOrThrow<THnSparseF>(input.file.get(), h4MCGenAssocRecoName, GetName());
      data.h4MCReco = RootIO::GetUniqueOrThrow<THnSparseF>(input.file.get(), h4MCRecoName, GetName());

      // These three are divided by each other to build efficiency and signal
      // loss, so they must share their axes whatever the configuration says.
      // Checked directly between them: it holds even with nothing declared.
      // h3MCGen axes: (mult, pT, y) -- h4* axes: (zvtx, mult, pT, y)
      BinningUtils::RequireSameAxis(data.h3MCGen->GetYaxis(), data.h4MCReco->GetAxis(2),
                                    std::format("{} pT", h3MCGenName), std::format("{} pT", h4MCRecoName), GetName());
      BinningUtils::RequireSameAxis(data.h4MCGenAssocReco->GetAxis(2), data.h4MCReco->GetAxis(2),
                                    std::format("{} pT", h4MCGenAssocRecoName), std::format("{} pT", h4MCRecoName), GetName());
      BinningUtils::RequireSameAxis(data.h3MCGen->GetXaxis(), data.h4MCReco->GetAxis(1),
                                    std::format("{} multiplicity", h3MCGenName), std::format("{} multiplicity", h4MCRecoName), GetName());
      BinningUtils::RequireSameAxis(data.h4MCGenAssocReco->GetAxis(1), data.h4MCReco->GetAxis(1),
                                    std::format("{} multiplicity", h4MCGenAssocRecoName), std::format("{} multiplicity", h4MCRecoName), GetName());
      BinningUtils::RequireSameAxis(data.h4MCGenAssocReco->GetAxis(0), data.h4MCReco->GetAxis(0),
                                    std::format("{} zvtx", h4MCGenAssocRecoName), std::format("{} zvtx", h4MCRecoName), GetName());
      BinningUtils::RequireSameAxis(data.h4MCGenAssocReco->GetAxis(3), data.h4MCReco->GetAxis(3),
                                    std::format("{} rapidity", h4MCGenAssocRecoName), std::format("{} rapidity", h4MCRecoName), GetName());
      BinningUtils::RequireSameAxis(data.h3MCGen->GetZaxis(), data.h4MCReco->GetAxis(3),
                                    std::format("{} rapidity", h3MCGenName), std::format("{} rapidity", h4MCRecoName), GetName());

      // The multiplicity binning is kept because the loops below address its
      // bins. The pT binning is not: this task consumes the pT dimension by
      // projecting the whole axis, so nothing here indexes it - it is resolved
      // only to have it verified against the declared production.
      multBinning = globalCfgs.ResolveMultBinning(data.h3MCGen->GetXaxis(), std::format("{} in '{}'", h3MCGenName, particleInputFile));
      globalCfgs.ResolvePtBinning(name, data.h3MCGen->GetYaxis(), std::format("{} in '{}'", h3MCGenName, particleInputFile));

      // The producer whose histograms ε_win^MC, the primary fraction and the feed-down are counted from must be the one of
      // the particle's map, in the same records: its selection, stamped for the correlation tasks to compare with their
      // pairs', is that of the map. Called for the check: a map is of one device per record.
      if (producerPath)
        TrainConfig::PairsWithCandidatesFrom(input.records, *producerPath, input.devices, std::format("{}.producer_path", ctx));

      // The window efficiency ε_win^MC (DESIGN_NOTES.md section 13, "The ε_win design"), from the producer's histograms
      // of the same input. Its window is declared here and not read from the MC wagon, whose pidTPCMax and pidTOFMax act
      // on nothing with selectPionInSigRegion off; it is stamped, and the correlation tasks compare it with their pairs'.
      // The producer's TOF rule is that MC's: without a record, which pions use the TOF is not known.
      if (windowNode) {
        const std::string wctx = std::format("{}.nsigma_window", ctx);
        if (!pionSelection) {
          throw std::runtime_error(std::format(
            "[FATAL] {}: the window efficiency needs the producer's TOF rule, from the train "
            "configuration of '{}', which has none.",
            wctx, particleInputFile));
        }
        auto requirePositive = [&](const char* key) {
          const double max = JsonConfig::RequireDouble(*windowNode, key, wctx);
          if (!(max > 0))
            throw std::runtime_error(std::format("[FATAL] {}: '{}' is {}: the window is |nσ| < {}, so it must be positive.", wctx, key, max, key));
          return max;
        };
        data.window.emplace(
          RootIO::GetUniqueOrThrow<THnSparseF>(input.file.get(), std::format("{}h4RecMCPionTPCTOFnSigma", *producerPath), GetName()),
          RootIO::GetUniqueOrThrow<TH3F>(input.file.get(), std::format("{}h3RecMCPionTPCnSigmaNoTOF", *producerPath), GetName()),
          AnalysisStructures::PionNSigmaWindow{requirePositive("tpc_max"), requirePositive("tof_max")}, pionSelection->value.producer.tof, wctx);
        Logger::Info("{}: Window efficiency of {} counted in {}.", GetName(), name, TrainConfig::DescribeWindow(data.window->window));
      }

      // The primary fraction (DESIGN_NOTES.md section 13, "The π"), from the producer's histograms of the true pions by
      // origin, in the same input. It holds for the selection of that producer; without a record it is written unstamped.
      if (primaryFraction) {
        // The pT spectrum of the pions of one origin, over the other axes whole, under- and overflow in. DCA_xy: the pions
        // have passed the cut, and the axis is the producer's QA range, not a selection. Multiplicity: every event the
        // producer selects, as in the histograms before O2Physics #19402, h2 of (pT, DCA_xy), now h3 of (multiplicity, pT,
        // DCA_xy). Both in one file is a sum of trains from before and after: each holds its part only.
        auto read = [&](const char* origin) {
          const std::string h2Path = std::format("{}h2RecMCDCAxy{}Pi", *producerPath, origin);
          const std::string h3Path = std::format("{}h3RecMCDCAxy{}Pi", *producerPath, origin);
          const auto h2 = RootIO::TryGetUnique<TH2F>(input.file.get(), h2Path, GetName());
          const auto h3 = h2 ? RootIO::TryGetUnique<TH3F>(input.file.get(), h3Path, GetName())
                             : RootIO::GetUniqueOrThrow<TH3F>(input.file.get(), h3Path, GetName());
          if (h2 && h3) {
            throw std::runtime_error(std::format(
              "[FATAL] {}: '{}' has both '{}' and '{}': it sums trains from before and after O2Physics #19402, and each "
              "histogram holds its part only. Sum trains of one kind.",
              ctx, particleInputFile, h2Path, h3Path));
          }
          const std::string h1Name = std::format("h1RecMC{}Pi", origin);
          std::unique_ptr<TH1> h1Pt(h2 ? h2->ProjectionX(h1Name.c_str(), 0, h2->GetNbinsY() + 1, "e")
                                       : h3->ProjectionY(h1Name.c_str(), 0, h3->GetNbinsX() + 1, 0, h3->GetNbinsZ() + 1, "e"));
          h1Pt->SetDirectory(0);
          return h1Pt;
        };
        data.primaryFraction.emplace(read("Prim"), read("SecWeakDecay"), read("SecMaterial"), GetName());
        if (!pionSelection) {
          Logger::Warn(
            "{}: the selection the primary fraction of {} is counted with is not known (no train configuration for '{}'): "
            "it is not stamped, and the correlation tasks cannot compare it with that of their pairs.",
            GetName(), name, particleInputFile);
        }
      }

      if (feedDown)
        data.feedDown = ReadFeedDown(input.file.get(), input.devices, *producerPath, name, ctx);

      data.rebinningPt = JsonConfig::TryEdges(p, "rebinning_pt", ctx);

      dataCollection.push_back(std::move(data));
    }

    // 5. Load Event-Level Histograms for Global Event Loss.
    // From the task-level "input_mc_file", whichever files the particles read: one file, named in the configuration.
    // O2 writes them into every MC file, but files of different productions count different events.
    const InputFile& eventInput = getOrOpenFile(defaultInputFile);
    provenance[TrainConfig::ProvenanceKey("mc_event_loss")] = eventInput.production;

    // Every input read by now: whether their MC counted only the events with a phi, stamped for the correlation tasks to
    // check that each corrections file is the one its key says (IONames::kPhiTriggeredMC). The inputs must agree: one
    // file with maps of both kinds of MC would be right for neither key.
    // An input without a train configuration leaves it unknown: the others would stamp a fact it may not share.
    std::vector<TrainConfig::Device> correlations;
    bool everyInputRecorded = true;
    for (const auto& [path, in] : openInputFiles) {
      everyInputRecorded = everyInputRecorded && !in.devices.empty();
      correlations.insert(correlations.end(), in.devices.begin(), in.devices.end());
    }
    phiTriggered = everyInputRecorded ? TrainConfig::PhiTriggered(correlations, GetName()) : std::nullopt;
    if (phiTriggered) {
      Logger::Info("{}: The MC counted {} ({}).", GetName(), TrainConfig::DescribePhiTriggered(phiTriggered->value), phiTriggered->source);
    } else {
      Logger::Warn(
        "{}: whether the MC counted only the events with a phi is not known (an input without a train configuration): not stamped, and the "
        "correlation tasks cannot check that the corrections file is the one their key says.",
        GetName());
    }
    if (phiTriggered && phiTriggered->value && std::ranges::any_of(dataCollection, [](const auto& data) { return data.feedDown.has_value(); }))
      throw std::runtime_error(std::format(
        "[FATAL] {}: 'feed_down' cannot be measured on this MC, which counted only the events with a phi ({}): the generated "
        "Xi are those of these events alone, while the Lambda from their decays are counted in other events too. Ask for "
        "'feed_down' in the block of the MC without trigger, the one of the efficiencies, and remove it from this one.",
        GetName(), phiTriggered->source));
    std::string genAssocRecoEventPath = std::format("{}event/hGenMCAssocRecoMultiplicityPercent", mcBasePath);
    std::string genEventPath = std::format("{}event/hGenMCMultiplicityPercent", mcBasePath);

    hEventMultGenAssocReco = RootIO::GetUniqueOrThrow<TH1F>(eventInput.file.get(), genAssocRecoEventPath, GetName());
    hEventMultGen = RootIO::GetUniqueOrThrow<TH1F>(eventInput.file.get(), genEventPath, GetName());

    // The event loss is addressed below with the multiplicity bin index of the
    // particle maps, so the two must share their axis.
    if (!dataCollection.empty()) {
      BinningUtils::RequireSameAxis(hEventMultGen->GetXaxis(), dataCollection.front().h3MCGen->GetXaxis(),
                                    std::format("{} multiplicity", genEventPath), "h3MCGen multiplicity", GetName());
      BinningUtils::RequireSameAxis(hEventMultGenAssocReco->GetXaxis(), hEventMultGen->GetXaxis(),
                                    std::format("{} multiplicity", genAssocRecoEventPath), std::format("{} multiplicity", genEventPath), GetName());
    }

    for (auto& [path, input] : openInputFiles) {
      input.file->Close();
    }

    // 6. Open the master output file for corrections
    std::string outputPath = std::format("{}{}Corrections.root", outputDir, outputPrefix);
    outputFile = RootIO::OpenOrThrow(outputPath, "UPDATE", GetName());

    // This run rewrites its whole scheme directory - AccEff, SigLoss, EvLoss and the
    // stamps - so anything a previous one left there would sit beside the new maps
    // with nothing to tell them apart. Not hypothetical: the moment the object names
    // change, the file would carry both generations and the reader would have no way
    // to know which is current.
    //
    // UPDATE and not RECREATE because only this subtree is ours: a run under a
    // different 'binning_name' writing to the same file keeps its own.
    RootIO::ClearPath(outputFile.get(), {globalCfgs.binningName});

    Logger::Info("{}: Initialization complete.", GetName());
  }

  void Run() override
  {
    Logger::Info("{}: RUNNING EFFICIENCY COMPUTATIONS...", GetName());

    // Writes one object at its path, creating the directories; nothing when there is no object.
    auto writeInto = [&](const std::vector<std::string>& path, TH1* h) {
      if (!h)
        return;
      RootIO::MakePath(outputFile.get(), path)->cd();
      h->Write(nullptr, TObject::kOverwrite);
    };

    // Both histograms are read with GetUniqueOrThrow in Init: the event loss always exists here.
    Logger::Info("{}: computing the event loss.", GetName());
    const std::unique_ptr<TH1> hEventLoss = EfficiencyCalculator::ComputeEventLoss(hEventMultGenAssocReco.get(), hEventMultGen.get());
    writeInto(IONames::EventLossPath(globalCfgs.binningName), hEventLoss.get());

    for (auto& data : dataCollection) {
      Logger::Info("{}: computing the maps of {}.", GetName(), data.name);

      // Prepare the 3D generator-level histogram
      data.h3MCGen->SetName(std::format("h3{}MCGen", data.name).c_str());
      data.h3MCGen->GetZaxis()->SetRange(1, data.h3MCGen->GetZaxis()->GetNbins());
      // Only create the error structure if the histogram read from file lacks it
      if (data.h3MCGen->GetSumw2N() == 0)
        data.h3MCGen->Sumw2();

      // 1. Compute and save the 3D and 2D correction map
      std::unique_ptr<TH3> h3CorrectionMap = EfficiencyCalculator::Compute3DCorrectionMap(data, particleCorrectionMode);

      std::string ccdbPath3D = std::format("{}{}h3EffMap{}.root", ccdbOutputDir, outputPrefix, data.name);
      RootIO::WriteCcdbFile(ccdbPath3D, h3CorrectionMap.get(), provenance, GetName());

      std::unique_ptr<TH2> h2CorrectionMap = EfficiencyCalculator::Compute2DCorrectionMapMultIntegrated(data, particleCorrectionMode);

      std::string ccdbPath2D = std::format("{}{}h2EffMap{}.root", ccdbOutputDir, outputPrefix, data.name);
      RootIO::WriteCcdbFile(ccdbPath2D, h2CorrectionMap.get(), provenance, GetName());
      // The pion's map uploaded carries the selection it was counted with, which uploadToCCDB.py reads: the online pion
      // map must be without the n sigma window, and the uploader refuses one with it (DESIGN_NOTES.md section 13, "The
      // ε_win design"). Without a train record nothing is stamped, and the uploader refuses the map for that already.
      if (data.name == IONames::kPionParticle && pionSelection) {
        std::unique_ptr<TFile> file = RootIO::OpenOrThrow(ccdbPath2D, "UPDATE", GetName());
        TrainConfig::WritePionSelection(file.get(), {IONames::kCcdbPionSelectionDir}, pionSelection->value);
      }

      // QA: error/relative-error maps alongside the CCDB map
      std::unique_ptr<TH2> h2CorrectionMapError = EfficiencyCalculator::BuildErrorMap(h2CorrectionMap.get(), std::format("h2EffMapError{}", data.name));
      std::unique_ptr<TH2> h2CorrectionMapRelError = EfficiencyCalculator::BuildRelativeErrorMap(h2CorrectionMap.get(), std::format("h2EffMapRelError{}", data.name));

      std::string errorMapPath = std::format("{}{}h2EffMapError{}.root", ccdbOutputDir, outputPrefix, data.name);
      std::unique_ptr<TFile> errorMapFile = RootIO::OpenOrThrow(errorMapPath, "RECREATE", GetName());
      errorMapFile->cd();
      // h2CorrectionMapError->SetName("ccdb_object");
      if (h2CorrectionMapError)
        h2CorrectionMapError->Write(nullptr, TObject::kOverwrite);
      // h2CorrectionMapRelError->SetName("ccdb_object");
      if (h2CorrectionMapRelError)
        h2CorrectionMapRelError->Write(nullptr, TObject::kOverwrite);
      errorMapFile->Close();

      // 2. Compute 1D Spectra across multiplicity bins.
      // One multiplicity class (none: the multiplicity-integrated maps): its maps, and the signal loss over the event
      // loss of the class, written; the summaries are drawn from the file in Terminate (PlotSummaries).
      auto summarise = [&](EfficiencyCalculator::Maps1D maps, std::optional<int> multBin) {
        const std::string multTag = IONames::MultTag(multBinning, multBin);

        const auto eventLoss = EfficiencyCalculator::EventLossOfClass(hEventLoss.get(), hEventMultGenAssocReco.get(), hEventMultGen.get(),
                                                                      multBinning, multBin);
        if (eventLoss.first > 0.)
          EfficiencyCalculator::DivideByEventLoss(maps, eventLoss, data.name, multTag);
        else
          Logger::Warn("{}: event loss is zero for {}, {}: its signal loss over event loss is not written.", GetName(), data.name, multTag);

        // The source-binning maps get a subdirectory of their own rather than
        // sitting next to the analysis ones, and it is created by the write itself:
        // the directory then exists if and only if something was put in it, with no
        // second condition to keep in agreement. The name suffix stays anyway, since
        // once an object leaves the file its directory is no longer part of its
        // identity.
        auto write = [&](CorrectionMap map, SpectrumBinning binning, TH1* h) {
          writeInto(IONames::CorrectionMapPath(globalCfgs.binningName, map, binning), h);
        };
        write(CorrectionMap::Efficiency, SpectrumBinning::Analysis, maps.efficiency.get());
        write(CorrectionMap::SignalLoss, SpectrumBinning::Analysis, maps.signalLoss.get());
        write(CorrectionMap::SignalLossOverEventLoss, SpectrumBinning::Analysis, maps.signalLossOverEventLoss.get());
        write(CorrectionMap::Efficiency, SpectrumBinning::Source, maps.efficiencySourceBinning.get());
        write(CorrectionMap::SignalLoss, SpectrumBinning::Source, maps.signalLossSourceBinning.get());
        write(CorrectionMap::SignalLossOverEventLoss, SpectrumBinning::Source, maps.signalLossOverEventLossSourceBinning.get());

        // The window efficiency, at the binning of the map it multiplies.
        if (data.window) {
          const std::unique_ptr<TH1> h = EfficiencyCalculator::ComputeWindowEfficiency(
            data, multBinning, multBin);
          write(CorrectionMap::WindowEfficiency, SpectrumBinning::Analysis, h.get());
        }
      };

      for (int multBin : BinningUtils::BinIndices(multBinning)) {
        // 'rebinning_pt' is applied inside the calculator, on the counts, before
        // they are divided: rebinning the ratio afterwards would sum efficiencies.
        summarise(EfficiencyCalculator::Compute1DMaps(data, multBinning, multBin), multBin);
      }
      // The union, unless it is the only class, whose maps are already written under its name.
      if (BinningUtils::HasMultUnion(multBinning))
        summarise(EfficiencyCalculator::Compute1DMapsMultIntegrated(data, multBinning), std::nullopt);
      // The primary fraction, multiplicity-integrated only: once, under the union's name. The producer counts every
      // event it selects, so the map is of the union only when the classes cover the whole range.
      if (data.primaryFraction) {
        if (multBinning.front() != 0.0 || multBinning.back() != 100.0) {
          Logger::Warn(
            "{}: the primary fraction of {} counts the events of every multiplicity, and is named after the union "
            "of the classes, {}, which does not cover them all.",
            GetName(), data.name, IONames::MultUnionTag(multBinning));
        }
        const std::unique_ptr<TH1> h = EfficiencyCalculator::ComputePrimaryFraction(data, multBinning);
        writeInto(IONames::CorrectionMapPath(globalCfgs.binningName, CorrectionMap::PrimaryFraction, SpectrumBinning::Analysis), h.get());
      }
      // The feed-down of the Lambda, multiplicity-integrated: how a Xi decays does not depend on it, and its numerators
      // have no such axis
      if (data.feedDown) {
        const std::vector<std::string> path = IONames::FeedDownPath(globalCfgs.binningName, data.name);
        for (const auto& matrix : EfficiencyCalculator::ComputeFeedDownMatrices(data))
          writeInto(path, matrix.get());
        writeInto(path, data.feedDown->generatedXi.get());
      }
    }
  }

  void Terminate() override
  {
    Logger::Info("{}: TERMINATING AND CLEANING UP...", GetName());

    // The pT binning of every correction is its own axis; the multiplicity binning is
    // in the names, and stamped (RootIO::RequireMatchingBinningStamp).
    TDirectory* schemeDir = RootIO::MakePath(outputFile.get(), {globalCfgs.binningName});
    RootIO::WriteBinningStamp(schemeDir, RootIO::kStampMult, multBinning);
    // The particles this file holds maps of, for a reader with no configuration.
    std::vector<std::string> particles;
    for (const auto& data : dataCollection)
      particles.push_back(data.name);
    RootIO::WriteTable(schemeDir, IONames::kCorrectionParticles, particles);
    if (phiTriggered) {
      RootIO::WriteParameter(schemeDir, IONames::kPhiTriggeredMC, phiTriggered->value);
    }
    if (pionSelection) {
      TrainConfig::WritePionSelection(outputFile.get(), IONames::OnlineSelectionPath(globalCfgs.binningName, IONames::kPionParticle), pionSelection->value);
    }
    TrainConfig::WriteCandidateCuts(outputFile.get(), globalCfgs.binningName, candidateCuts);
    for (const auto& data : dataCollection) {
      // ε_win^MC with its window and the selection of its producer, which a window efficiency always has (Init); the
      // primary fraction with that selection, counted without a window, when known
      if (data.window) {
        TrainConfig::WritePionSelection(outputFile.get(), IONames::CorrectionStampPath(globalCfgs.binningName, IONames::CorrectionMap::WindowEfficiency),
                                        {data.window->window, pionSelection->value.producer});
      }
      if (data.primaryFraction && pionSelection) {
        TrainConfig::WritePionSelection(outputFile.get(), IONames::CorrectionStampPath(globalCfgs.binningName, IONames::CorrectionMap::PrimaryFraction),
                                        {std::nullopt, pionSelection->value.producer});
      }
    }

    RootIO::WriteProvenance(outputFile.get(), globalCfgs.binningName, provenance);

    const std::string fileName = outputFile->GetName();
    outputFile->Close();

    // The summaries are drawn from what was written, as any reader of the file would draw them, and written into it
    // (their directories are under the scheme ClearPath emptied in Init).
    PlotSummaries::WriteInto(fileName, GetName(), {globalCfgs.binningName});

    Logger::Info("{}: DONE.", GetName());
  }

 private:
  // The keys of an entry of mc_particles that apply to some species only, and those species
  inline static const std::map<std::string, std::vector<std::string>> kSpeciesSpecificKeys{
    {"feed_down", IONames::kFeedDownSpecies},
    {"nsigma_window", {IONames::kPionParticle}},
    {"primary_fraction", {IONames::kPionParticle}}};

  using CorrectionMap = IONames::CorrectionMap;
  using SpectrumBinning = IONames::SpectrumBinning;

  // The histograms of the feed-down of 'name', the Lambda or the anti-Lambda: the true ones from a Xi decay among the
  // candidates of 'producerPath', and the generated Xi of mc_base_path, the sum of the two charges
  AnalysisStructures::FeedDownInputs ReadFeedDown(TFile* file, const std::vector<TrainConfig::Device>& devices, const std::string& producerPath,
                                                  const std::string& name, const std::string& ctx) const
  {
    // The numerators are counted without a mass window whatever the options, and are divided by the efficiency: it must be
    // counted without one too
    const auto window = TrainConfig::OnlineMassWindow(devices, *TrainConfig::FindMassWindowOptions(name), ctx); // Empty: not known
    if (!window) {
      Logger::Warn(
        "{}: 'feed_down': whether the efficiency of {} is counted in a mass window is not known (an input without a train configuration): with "
        "one, the feed-down is too large by what the window loses.",
        GetName(), name);
    } else if (window->value) {
      throw std::runtime_error(std::format(
        "[FATAL] {}: 'feed_down': the efficiency of {} is counted in the mass window {} ({}), and the {} from Xi decays "
        "without one. Use the MC wagon without the window.",
        ctx, name, TrainConfig::DescribeOnlineWindow(window->value), window->source, name));
    }

    AnalysisStructures::FeedDownInputs in;
    in.fromCharged = RootIO::GetUniqueOrThrow<TH2F>(file, std::format("{}h2{}FromChargedXi", producerPath, name), GetName());
    in.fromNeutral = RootIO::GetUniqueOrThrow<TH2F>(file, std::format("{}h2{}FromNeutralXi", producerPath, name), GetName());
    // O2Physics books both charges and fills each only with the Lambda it decays into (Xi- to Lambda, anti-Xi+ to AntiLambda)
    // among activeCorrelationTypes
    auto readXi = [&](const char* charge, const char* daughter) {
      const std::string path = std::format("{}xi/h2Xi{}MCGenAssocRecoFeedDown", mcBasePath, charge);
      auto h2 = RootIO::GetUniqueOrThrow<TH2F>(file, path, GetName());
      if (!(h2->Integral() > 0.0))
        throw std::runtime_error(std::format(
          "[FATAL] {}: 'feed_down': no generated Xi{} ('{}' is empty). The Xi of both charges are needed, and the MC wagon "
          "counts the Xi{} only with {} in activeCorrelationTypes.",
          ctx, charge, path, charge, daughter));
      return h2;
    };
    // The sum of the charges for the Lambda and for the anti-Lambda alike, though each comes from one of them: the matrix
    // multiplies the Xi measured in the data, where the two are counted together. Over its own charge alone it would be twice
    // as large. It assumes in the data the anti-Xi+/Xi- ratio of the MC (DESIGN_NOTES.md section 13, "The Λ feed-down")
    const auto h2Xi = readXi("Minus", "Lambda");
    h2Xi->Add(readXi("Plus", "AntiLambda").get());
    // Summed over multiplicity, under- and overflow included: the numerators have no such axis and count every event, also
    // those a shorter binsMult would leave outside
    in.generatedXi.reset(h2Xi->ProjectionY(IONames::kFeedDownGeneratedXi.c_str(), 0, h2Xi->GetNbinsX() + 1, "e"));
    in.generatedXi->SetDirectory(0);
    in.generatedXi->SetTitle(";#Xi p_{T} (GeV/#it{c});generated #Xi^{-} + #bar{#Xi}^{+}");

    for (const TH2* h : {in.fromCharged.get(), in.fromNeutral.get()}) {
      BinningUtils::RequireSameAxis(h->GetYaxis(), in.generatedXi->GetXaxis(), std::format("{} Xi pT", h->GetName()), "generated Xi pT", ctx);
      const double inRange = h->Integral();
      if (!(inRange > 0.0))
        throw std::runtime_error(std::format("[FATAL] {}: 'feed_down': '{}{}' is empty.", ctx, producerPath, h->GetName()));
      // Of the bins of the Lambda axis, those whose Xi is off its own
      const double all = h->Integral(1, h->GetNbinsX(), 0, h->GetNbinsY() + 1);
      if (all > inRange)
        Logger::Warn("{}: '{}': {:.2g}% of the {} come from a Xi outside its pT axis, and are not in the feed-down.", GetName(), h->GetName(),
                     100.0 * (all - inRange) / all, name);
    }
    return in;
  }

  AnalysisSettings globalCfgs;

  std::vector<AnalysisStructures::LoadedMC> dataCollection;

  // Read from the input files in Init(), never from the configuration
  std::vector<double> multBinning;

  std::unique_ptr<TFile> outputFile;

  std::string outputDir;
  std::string ccdbOutputDir;

  // Filled in Init, written into the output file in Terminate
  std::map<std::string, std::string> provenance;
  std::string outputPrefix;
  std::string mcBasePath;

  // --- Variables for Global Event Loss ---
  std::unique_ptr<TH1F> hEventMultGenAssocReco;
  std::unique_ptr<TH1F> hEventMultGen;

  CorrectionMode particleCorrectionMode{CorrectionMode::EfficiencyOnly};

  // The selection the pion map was counted with, from the record of its MC input; empty without the pion or the record
  std::optional<TrainConfig::Sourced<TrainConfig::PionSelection>> pionSelection;
  // The cuts of the other particles, by name, from the same records; empty where not known
  std::map<std::string, TrainConfig::CandidateCuts> candidateCuts;
  // Whether the MC counted only the events with a phi (IONames::kPhiTriggeredMC), the same in every input; empty without
  // records
  std::optional<TrainConfig::Sourced<bool>> phiTriggered;
};
