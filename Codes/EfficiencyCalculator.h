#pragma once

#include "AnalysisStructures.h"
#include "BinningUtils.h"
#include "IONames.h"
#include "HistogramUtils.h"
#include "Logger.h"

#include "TH1.h"
#include "TH2.h"
#include "TH3.h"
#include "THnSparse.h"

#include <array>
#include <cmath>
#include <format>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

class EfficiencyCalculator
{
 public:
  // Enum to specify the type of correction to compute
  enum class ParticleCorrectionMode {
    EfficiencyOnly = 0,
    SignalLossOnly,
    Combined
  };

  // Purely static class
  EfficiencyCalculator() = delete;

  // What a binomial ratio does with a bin that has entries in the numerator and none in the denominator, which
  // TH1::Divide would leave at 0 in silence. A denominator empty in every bin while the numerator is not stops the
  // run in both cases.
  enum class EmptyDenominator {
    Fatal,  // impossible: the numerator counts a subset of the denominator, bin by bin
    Counted // possible: counted and reported, the bin stays at 0 (the caller says why it can happen)
  };

  // num / den with "B", for a numerator that counts a subset of the denominator, named 'name' and otherwise a clone
  // of 'num'. Only the bins inside the axes are looked at, the ones a map keeps.
  template <typename THType>
  static std::unique_ptr<THType> BinomialRatio(const THType* num, const TH1* den, const std::string& name,
                                               EmptyDenominator emptyDenominator, std::string_view errCtx)
  {
    if (num->GetDimension() != den->GetDimension() || num->GetNcells() != den->GetNcells())
      throw std::runtime_error(std::format("[FATAL] {}: '{}' and '{}' do not have the same bins.", errCtx, num->GetName(), den->GetName()));
    if (num->Integral() > 0 && den->Integral() <= 0)
      throw std::runtime_error(std::format("[FATAL] {}: '{}' has entries and '{}', which it is a subset of, has none. The "
                                           "production fills the one and not the other: it has to be produced again.",
                                           errCtx, num->GetName(), den->GetName()));
    int emptyBins = 0;
    for (int cell = 0; cell < num->GetNcells(); ++cell) {
      if (!num->IsBinUnderflow(cell) && !num->IsBinOverflow(cell) && num->GetBinContent(cell) > 0 && den->GetBinContent(cell) <= 0)
        ++emptyBins;
    }
    if (emptyBins > 0 && emptyDenominator == EmptyDenominator::Fatal)
      throw std::runtime_error(std::format("[FATAL] {}: {} bins have entries in '{}' and none in '{}', which it is a subset "
                                           "of bin by bin. The production fills the two differently: it has to be produced again.",
                                           errCtx, emptyBins, num->GetName(), den->GetName()));
    if (emptyBins > 0)
      Logger::Warn("{}: {} bins of '{}' have entries in '{}' and none in '{}': they are left at 0.", errCtx, emptyBins, name,
                   num->GetName(), den->GetName());

    std::unique_ptr<THType> ratio = HistogramUtils::CloneDetached(num, name);
    ratio->Divide(num, den, 1.0, 1.0, "B");
    return ratio;
  }

  // Computes the Global Event Selection Efficiency (Event Loss)
  // Returns a 1D histogram, owned by the caller. Both inputs must exist: the callers read them with GetUniqueOrThrow.
  static std::unique_ptr<TH1> ComputeEventLoss(const TH1* hEventMultGenAssocReco, const TH1* hEventMultGen)
  {
    // Both filled with the multiplicity of the generated collision: a subset bin by bin.
    std::unique_ptr<TH1> hEventLoss = BinomialRatio(hEventMultGenAssocReco, hEventMultGen, IONames::kEventLoss,
                                                                     EmptyDenominator::Fatal,
                                                                     "EfficiencyCalculator: event loss");
    hEventLoss->SetTitle("Event Selection Efficiency;Multiplicity Percentile (%);Efficiency");

    return hEventLoss;
  }

  // The two ratios of every map. The signal loss divides two counts of generated particles, at the same generated
  // kinematics: a subset bin by bin. The efficiency divides reconstructed candidates, at their reconstructed pT and y,
  // by the generated particles they come from, at the generated ones: a candidate can migrate into a bin without
  // generated particles (one, a Lambda at 6.4-7 GeV/c, in the productions of November 2026), so single bins are
  // counted; a denominator empty throughout still stops the run (the productions up to November 2026 filed every
  // generated anti-Lambda under the Lambda).
  static constexpr EmptyDenominator kEfficiencyEmptyBins = EmptyDenominator::Counted;
  static constexpr EmptyDenominator kSignalLossEmptyBins = EmptyDenominator::Fatal;

  // Computes the 3D correction map: efficiency, signal loss or their product, by mode
  static std::unique_ptr<TH3> Compute3DCorrectionMap(const AnalysisStructures::LoadedMC& data, ParticleCorrectionMode mode = ParticleCorrectionMode::EfficiencyOnly)
  {
    const std::vector<HistogramUtils::AxisToCut> cuts = {HistogramUtils::AxisToCut::Whole(0)}; // zvtx

    // Project 3D histograms safely from the THnSparse
    std::unique_ptr<TH3> h3MCGenAssocReco = HistogramUtils::ProjectTHnSparse<TH3>(data.h4MCGenAssocReco.get(), cuts, {1, 2, 3}, std::format("h3{}MCGenAssocRecoTemp", data.name));
    std::unique_ptr<TH3> h3MCReco = HistogramUtils::ProjectTHnSparse<TH3>(data.h4MCReco.get(), cuts, {1, 2, 3}, std::format("h3{}MCRecoTemp", data.name));

    const std::string ctx = std::format("EfficiencyCalculator: '{}' 3D map", data.name);
    // Calculate 3D Efficiency (Reco / GenAssocReco)
    std::unique_ptr<TH3> h3Efficiency = BinomialRatio(h3MCReco.get(), h3MCGenAssocReco.get(), std::format("h3{}EfficiencyTemp", data.name),
                                                                      kEfficiencyEmptyBins, ctx);

    // Calculate 3D Signal Loss (GenAssocReco / Gen)
    std::unique_ptr<TH3> h3SignalLoss = BinomialRatio(h3MCGenAssocReco.get(), data.h3MCGen.get(), std::format("h3{}SignalLossTemp", data.name),
                                                                      kSignalLossEmptyBins, ctx);

    // Compute total 3D correction map: Efficiency, Signal Loss or Efficiency * Signal Loss
    // Named for what it is: the CCDB name is given where the file is written (RootIO::WriteCcdbFile).
    const std::string name = std::format("h3{}CorrectionMap", data.name);
    std::unique_ptr<TH3> h3CorrectionMap;
    switch (mode) {
      case ParticleCorrectionMode::EfficiencyOnly:
        h3CorrectionMap = HistogramUtils::CloneDetached(h3Efficiency.get(), name);
        break;

      case ParticleCorrectionMode::SignalLossOnly:
        h3CorrectionMap = HistogramUtils::CloneDetached(h3SignalLoss.get(), name);
        break;

      case ParticleCorrectionMode::Combined:
        h3CorrectionMap = HistogramUtils::CloneDetached(h3Efficiency.get(), name);
        h3CorrectionMap->Multiply(h3SignalLoss.get());
        break;
    }

    return h3CorrectionMap;
  }

  // Computes the 2D correction map (efficiency, signal loss or their product, by mode) integrated over multiplicity
  static std::unique_ptr<TH2> Compute2DCorrectionMapMultIntegrated(const AnalysisStructures::LoadedMC& data, ParticleCorrectionMode mode = ParticleCorrectionMode::EfficiencyOnly)
  {
    // zvtx, and the whole multiplicity axis: "integrated"
    const std::vector<HistogramUtils::AxisToCut> cuts = {HistogramUtils::AxisToCut::Whole(0), HistogramUtils::AxisToCut::Whole(1)};

    // Project Generator level 2D
    std::unique_ptr<TH2> h2MCGen(static_cast<TH2D*>(data.h3MCGen->Project3D("zy")));
    h2MCGen->SetDirectory(0);

    // Project 2D histograms safely from the THnSparse
    std::unique_ptr<TH2> h2MCGenAssocReco = HistogramUtils::ProjectTHnSparse<TH2>(data.h4MCGenAssocReco.get(), cuts, {3, 2}, std::format("h2{}MCGenAssocRecoTemp", data.name));
    std::unique_ptr<TH2> h2MCReco = HistogramUtils::ProjectTHnSparse<TH2>(data.h4MCReco.get(), cuts, {3, 2}, std::format("h2{}MCRecoTemp", data.name));

    const std::string ctx = std::format("EfficiencyCalculator: '{}' 2D map", data.name);
    // Calculate 2D Efficiency (Reco / GenAssocReco)
    std::unique_ptr<TH2> h2Efficiency = BinomialRatio(h2MCReco.get(), h2MCGenAssocReco.get(), std::format("h2{}EfficiencyTemp", data.name),
                                                                      kEfficiencyEmptyBins, ctx);

    // Calculate 2D Signal Loss (GenAssocReco / Gen)
    std::unique_ptr<TH2> h2SignalLoss = BinomialRatio(h2MCGenAssocReco.get(), h2MCGen.get(), std::format("h2{}SignalLossTemp", data.name),
                                                                      kSignalLossEmptyBins, ctx);

    // Compute total 2D correction map: Efficiency, Signal Loss or Efficiency * Signal Loss
    // Named for what it is: the CCDB name is given where the file is written (RootIO::WriteCcdbFile).
    const std::string name = std::format("h2{}CorrectionMap", data.name);
    std::unique_ptr<TH2> h2CorrectionMap;
    switch (mode) {
      case ParticleCorrectionMode::EfficiencyOnly:
        h2CorrectionMap = HistogramUtils::CloneDetached(h2Efficiency.get(), name);
        break;

      case ParticleCorrectionMode::SignalLossOnly:
        h2CorrectionMap = HistogramUtils::CloneDetached(h2SignalLoss.get(), name);
        break;

      case ParticleCorrectionMode::Combined:
        h2CorrectionMap = HistogramUtils::CloneDetached(h2Efficiency.get(), name);
        h2CorrectionMap->Multiply(h2SignalLoss.get());
        break;
    }

    return h2CorrectionMap;
  }

  // Builds a "twin" TH2 where each bin content is the bin ERROR of the source
  // histogram (instead of its value). Useful for spotting low-statistics regions.
  static std::unique_ptr<TH2> BuildErrorMap(const TH2* h2Source, const std::string& name)
  {
    if (!h2Source)
      return nullptr;

    std::unique_ptr<TH2> h2Error = HistogramUtils::CloneDetached(h2Source, name);
    h2Error->Reset();

    for (int binX = 1; binX <= h2Source->GetNbinsX(); ++binX) {
      for (int binY = 1; binY <= h2Source->GetNbinsY(); ++binY) {
        h2Error->SetBinContent(binX, binY, h2Source->GetBinError(binX, binY));
      }
    }

    return h2Error;
  }

  // Same as BuildErrorMap, but returns the RELATIVE error (error / content) per
  // bin. Bins with zero content are left at 0 to avoid division by zero.
  static std::unique_ptr<TH2> BuildRelativeErrorMap(const TH2* h2Source, const std::string& name)
  {
    if (!h2Source)
      return nullptr;

    std::unique_ptr<TH2> h2RelError = HistogramUtils::CloneDetached(h2Source, name);
    h2RelError->Reset();

    for (int binX = 1; binX <= h2Source->GetNbinsX(); ++binX) {
      for (int binY = 1; binY <= h2Source->GetNbinsY(); ++binY) {
        double content = h2Source->GetBinContent(binX, binY);
        double error = h2Source->GetBinError(binX, binY);
        if (content != 0.0)
          h2RelError->SetBinContent(binX, binY, error / content);
      }
    }

    return h2RelError;
  }

  // The pT binning of the analysis maps of 'data': 'rebinning_pt' when given (RebinCountsIfRequested), otherwise the pT
  // axis of the reconstructed counts, the numerator the efficiency takes its bins from (Compute1DMaps, DivideCounts).
  // That of the window efficiency and of the primary fraction too, so that they fall on the bins of the map they go
  // with.
  static std::vector<double> AnalysisPtBinning(const AnalysisStructures::LoadedMC& data)
  {
    return data.rebinningPt.value_or(BinningUtils::AxisEdges(data.h4MCReco->GetAxis(2)));
  }

  // Computes 1D Efficiency and Signal Loss for a specific multiplicity bin
  // Rebins the COUNTS, before any division. Merging bins of a ratio would sum
  // the ratios - two bins of efficiency 0.5 would give 1.0 - so the only correct
  // coarse efficiency is sum(reco) / sum(genAssocReco) over the merged interval,
  // which is also the efficiency weighted by the generated spectrum.
  //
  // Nothing happens when no target binning is configured for this particle.
  static void RebinCountsIfRequested(const AnalysisStructures::LoadedMC& data, std::unique_ptr<TH1>& h1MCGen,
                                     std::unique_ptr<TH1>& h1MCGenAssocReco, std::unique_ptr<TH1>& h1MCReco)
  {
    if (!data.rebinningPt)
      return;

    const std::vector<double>& target = data.rebinningPt.value();
    const std::string ctx = std::format("EfficiencyCalculator: '{}' rebinning_pt", data.name);

    h1MCGen = HistogramUtils::RebinToTargetBinning(std::move(h1MCGen), target, ctx);
    h1MCGenAssocReco = HistogramUtils::RebinToTargetBinning(std::move(h1MCGenAssocReco), target, ctx);
    h1MCReco = HistogramUtils::RebinToTargetBinning(std::move(h1MCReco), target, ctx);
  }

  // The maps the analysis uses, plus - only when 'rebinning_pt' merged the counts
  // - the same maps at the binning of the input histograms. Those are not used
  // by the analysis: they show the shape the merge averages over, which is the
  // only way to judge whether merging those bins was reasonable.
  //
  // Note the asymmetry: the *SourceBinning members are null exactly when there
  // was no merge, and that is the case in which 'efficiency' and 'signalLoss'
  // ARE at the source binning. So "the maps at the source binning" is
  //     efficiencySourceBinning ? efficiencySourceBinning : efficiency
  // and never just the first of the two.
  struct Maps1D {
    std::unique_ptr<TH1> efficiency;              // analysis binning: merged when requested,
    std::unique_ptr<TH1> signalLoss;              // otherwise the source binning itself
    std::unique_ptr<TH1> efficiencySourceBinning; // null unless 'rebinning_pt' is set
    std::unique_ptr<TH1> signalLossSourceBinning;
    std::unique_ptr<TH1> signalLossOverEventLoss;              // filled by DivideByEventLoss, null without an event
    std::unique_ptr<TH1> signalLossOverEventLossSourceBinning; // loss; the source one also needs 'rebinning_pt'
  };

  // The event loss of a multiplicity class, with its error, read from the per-class histogram; for the
  // multiplicity-integrated maps (no class), the two event histograms collapsed into one bin over the analysis range
  // and handed to the same ComputeEventLoss, the convention of the per-class one.
  static std::pair<double, double> EventLossOfClass(const TH1* hEventLoss, const TH1* hEventMultGenAssocReco, const TH1* hEventMultGen,
                                                    std::span<const double> multBinning, std::optional<int> multBin)
  {
    if (multBin)
      return HistogramUtils::GetBinValueAndError(hEventLoss, *multBin);

    auto collapse = [&](const TH1* h) {
      const auto [integral, error] = HistogramUtils::IntegralAndErrorWholeBins(h, multBinning.front(), multBinning.back());
      auto c = std::make_unique<TH1D>(std::format("{}_analysisRange", h->GetName()).c_str(), "", 1, 0., 1.);
      c->SetDirectory(0);
      c->Sumw2();
      HistogramUtils::SetBinValueAndError(c.get(), 0, {integral, error});
      return c;
    };
    const auto integrated = ComputeEventLoss(collapse(hEventMultGenAssocReco).get(), collapse(hEventMultGen).get());
    return HistogramUtils::GetBinValueAndError(integrated.get(), 0);
  }

  // The signal loss over the event loss of the same class, at both binnings, into 'maps'. The event loss does not
  // depend on pT, so it is put in a histogram on the binning of the signal loss and divided with the default option:
  // errors are propagated as if the two were independent. Not "B": that one assumes the numerator is a subset of the
  // denominator, which is not the case for a ratio of two efficiencies. The maps themselves are untouched. The
  // independence is still an approximation: both come from the same sample. 'eventLoss' must be positive.
  static void DivideByEventLoss(Maps1D& maps, std::pair<double, double> eventLoss, const std::string& particle, const std::string& multTag)
  {
    auto divide = [&](const TH1* signalLoss, IONames::SpectrumBinning binning) -> std::unique_ptr<TH1> {
      if (!signalLoss)
        return nullptr;
      const std::string name = IONames::CorrectionMapName(particle, IONames::CorrectionMap::SignalLossOverEventLoss, multTag, binning);

      std::unique_ptr<TH1> hEventLossConst = HistogramUtils::CloneDetached(signalLoss, std::format("{}_evLossConst", name));
      hEventLossConst->Reset();
      for (int bin = 1; bin <= hEventLossConst->GetNbinsX(); ++bin) {
        hEventLossConst->SetBinContent(bin, eventLoss.first);
        hEventLossConst->SetBinError(bin, eventLoss.second);
      }

      std::unique_ptr<TH1> ratio = HistogramUtils::CloneDetached(signalLoss, name);
      ratio->GetYaxis()->SetTitle("Signal Loss / Event Loss");
      ratio->Divide(hEventLossConst.get());
      return ratio;
    };
    maps.signalLossOverEventLoss = divide(maps.signalLoss.get(), IONames::SpectrumBinning::Analysis);
    maps.signalLossOverEventLossSourceBinning = divide(maps.signalLossSourceBinning.get(), IONames::SpectrumBinning::Source);
  }

  // The two divisions, shared by the per-multiplicity and the integrated case.
  // Raw pointers: it reads the counts, neither owning nor keeping them.
  static std::pair<std::unique_ptr<TH1>, std::unique_ptr<TH1>>
    DivideCounts(const TH1* h1MCGen, const TH1* h1MCGenAssocReco, const TH1* h1MCReco,
                 const std::string& particle, const std::string& multTag, IONames::SpectrumBinning binning)
  {
    // Binomial both: the reconstructed are a subset of the generated-associated,
    // which are a subset of the generated.
    const std::string ctx = std::format("EfficiencyCalculator: '{}' {}", particle, multTag);
    std::unique_ptr<TH1> efficiency = BinomialRatio(
      h1MCReco, h1MCGenAssocReco, IONames::CorrectionMapName(particle, IONames::CorrectionMap::Efficiency, multTag, binning),
      kEfficiencyEmptyBins, ctx);
    efficiency->SetTitle(";p_{T} (GeV/#it{c});Acc #times #epsilon");

    std::unique_ptr<TH1> signalLoss = BinomialRatio(
      h1MCGenAssocReco, h1MCGen, IONames::CorrectionMapName(particle, IONames::CorrectionMap::SignalLoss, multTag, binning),
      kSignalLossEmptyBins, ctx);
    signalLoss->SetTitle(";p_{T} (GeV/#it{c});Signal loss");

    return {std::move(efficiency), std::move(signalLoss)};
  }

  // Divides at the source binning first when a merge is requested, then merges
  // counts and divides again. Order matters: DivideCounts only reads, but
  // RebinCountsIfRequested replaces the histograms.
  static Maps1D BuildMaps1D(const AnalysisStructures::LoadedMC& data, std::unique_ptr<TH1>& h1MCGen,
                            std::unique_ptr<TH1>& h1MCGenAssocReco, std::unique_ptr<TH1>& h1MCReco,
                            const std::string& multTag)
  {
    Maps1D maps;

    if (data.rebinningPt) {
      auto [effFine, lossFine] = DivideCounts(h1MCGen.get(), h1MCGenAssocReco.get(), h1MCReco.get(),
                                              data.name, multTag, IONames::SpectrumBinning::Source);
      maps.efficiencySourceBinning = std::move(effFine);
      maps.signalLossSourceBinning = std::move(lossFine);
    }

    RebinCountsIfRequested(data, h1MCGen, h1MCGenAssocReco, h1MCReco);

    auto [efficiency, signalLoss] = DivideCounts(h1MCGen.get(), h1MCGenAssocReco.get(), h1MCReco.get(),
                                                 data.name, multTag, IONames::SpectrumBinning::Analysis);
    maps.efficiency = std::move(efficiency);
    maps.signalLoss = std::move(signalLoss);

    return maps;
  }

  // Returns the maps for one multiplicity bin, named by its interval in 'multBinning':
  // CorrelationTaskBase::LoadCorrections reads them back by that name.
  static Maps1D Compute1DMaps(const AnalysisStructures::LoadedMC& data, std::span<const double> multBinning, int multBin)
  {
    // zvtx, this multiplicity class, y
    const std::vector<HistogramUtils::AxisToCut> cuts = {HistogramUtils::AxisToCut::Whole(0), HistogramUtils::AxisToCut::Bin(1, multBin),
                                                         HistogramUtils::AxisToCut::Whole(3)};

    // Project Generator level 1D
    const std::string multTag = IONames::MultTag(multBinning, multBin);
    std::string h1GenName = std::format("h1{}MCGen_{}_temp", data.name, multTag);
    const auto mult = BinningUtils::BinRange::Single(multBin);
    std::unique_ptr<TH1> h1MCGen(data.h3MCGen->ProjectionY(h1GenName.c_str(), mult.first, mult.last, 1, data.h3MCGen->GetZaxis()->GetNbins()));
    h1MCGen->SetDirectory(0);

    // Project Sparse levels 1D
    std::unique_ptr<TH1> h1MCGenAssocReco = HistogramUtils::ProjectTHnSparse<TH1>(data.h4MCGenAssocReco.get(), cuts, {2}, "h1AssocTemp");
    std::unique_ptr<TH1> h1MCReco = HistogramUtils::ProjectTHnSparse<TH1>(data.h4MCReco.get(), cuts, {2}, "h1RecoTemp");

    return BuildMaps1D(data, h1MCGen, h1MCGenAssocReco, h1MCReco, multTag);
  }

  // Same, integrated over ALL multiplicity bins: the union of the classes of multBinning, which is read from that axis.
  static Maps1D Compute1DMapsMultIntegrated(const AnalysisStructures::LoadedMC& data, std::span<const double> multBinning)
  {
    // zvtx, the whole multiplicity axis ("integrated"), y
    const std::vector<HistogramUtils::AxisToCut> cuts = {HistogramUtils::AxisToCut::Whole(0), HistogramUtils::AxisToCut::Whole(1),
                                                         HistogramUtils::AxisToCut::Whole(3)};

    // Project Generator level 1D (Integrated)
    std::string h1GenName = std::format("h1{}MCGen_Integrated_temp", data.name);
    std::unique_ptr<TH1> h1MCGen(data.h3MCGen->ProjectionY(h1GenName.c_str(), 1, data.h3MCGen->GetXaxis()->GetNbins(),
                                                           1, data.h3MCGen->GetZaxis()->GetNbins()));
    h1MCGen->SetDirectory(0);

    // Project Sparse levels 1D (Integrated)
    std::unique_ptr<TH1> h1MCGenAssocReco = HistogramUtils::ProjectTHnSparse<TH1>(data.h4MCGenAssocReco.get(), cuts, {2}, "h1AssocTemp_Int");
    std::unique_ptr<TH1> h1MCReco = HistogramUtils::ProjectTHnSparse<TH1>(data.h4MCReco.get(), cuts, {2}, "h1RecoTemp_Int");

    return BuildMaps1D(data, h1MCGen, h1MCGenAssocReco, h1MCReco, IONames::MultUnionTag(multBinning));
  }

  // ε_win^MC: the fraction of the true pions inside the n sigma window, in one multiplicity class (none: the union of
  // multBinning) and at the pT binning of the efficiency (AnalysisPtBinning), the counts merged before they are divided.
  // The denominator holds the pions of the class and pT bin inside the range of the n sigma axes the selection uses
  // (PionWindowInputs::DenominatorBins):
  // the under- and overflow out, as in the window efficiency from data, whose fits do not see them (the owner, 3 December
  // 2026; until then they were in, the owner's choice of 1 December: 0.6-1 % of the true pions beyond ±10 in nσ_TOF in
  // the 2026 MC, a TOF mismatch the window loses, which the data cannot measure; to be revisited). Below the TOF
  // threshold the TOF is no part of the selection, and a pion beyond its axis is counted. The window must fall on
  // edges of the n sigma axes, and the classes and the pT binning on edges of the producer's axes: otherwise the run stops.
  // The axes of the two histograms are checked against each other when PionWindowInputs is built. A cell with no pion
  // gives 0, which the consumer treats as any map bin that is not positive (on_invalid_correction_bin).
  static std::unique_ptr<TH1> ComputeWindowEfficiency(const AnalysisStructures::LoadedMC& data, std::span<const double> multBinning,
                                                      std::optional<int> multBin)
  {
    const std::vector<double> ptBinning = AnalysisPtBinning(data);
    using Inputs = AnalysisStructures::PionWindowInputs;
    const Inputs& in = *data.window;
    const std::string multTag = IONames::MultTag(multBinning, multBin);
    const std::string ctx = std::format("EfficiencyCalculator: {} window efficiency {}", data.name, multTag);
    const THnSparseF* h4 = in.h4WithTOF.get();
    const TH3F* h3 = in.h3NoTOF.get();
    const TAxis* ptAxis = h4->GetAxis(Inputs::kAxisPt);

    // The cuts in bins of the producer's axes (PionWindowInputs::Bins): the class, |nσ| < max, the pT range of the map.
    const BinningUtils::BinRange mult = multBin ? in.Bins(Inputs::kAxisMult, multBinning[*multBin], multBinning[*multBin + 1], ctx, "the multiplicity class")
                                                : in.Bins(Inputs::kAxisMult, multBinning.front(), multBinning.back(), ctx, "the multiplicity classes");
    const std::string windowCtx = std::format("{} (mc_particles.nsigma_window)", ctx);
    const BinningUtils::BinRange tpcWindow = in.WindowBins(Inputs::kAxisNSigmaTPC, windowCtx);
    const BinningUtils::BinRange tofWindow = in.WindowBins(Inputs::kAxisNSigmaTOF, windowCtx);
    const BinningUtils::BinRange tpcDenominator = in.DenominatorBins(Inputs::kAxisNSigmaTPC);
    const BinningUtils::BinRange tofDenominator = in.DenominatorBins(Inputs::kAxisNSigmaTOF);
    const BinningUtils::BinRange pt = in.Bins(Inputs::kAxisPt, ptBinning.front(), ptBinning.back(), ctx, "the pT range of the pion map");
    auto inside = [](int bin, BinningUtils::BinRange range) { return bin >= range.first && bin <= range.last; };

    // The counts, on the producer's pT axis and inside the map's range (the bins outside stay empty).
    const std::vector<double> producerPt = BinningUtils::AxisEdges(ptAxis);
    auto counts = [&](const char* what) {
      auto h = HistogramUtils::MakeHistogram<TH1D>(std::format("h{}Window{}_{}", data.name, what, multTag), "", producerPt);
      h->Sumw2();
      return h;
    };
    std::unique_ptr<TH1D> hIn = counts("In");
    std::unique_ptr<TH1D> hAll = counts("All");
    auto add = [](TH1D& h, int bin, double w, double w2) {
      h.AddBinContent(bin, w); // the content only: the squared error goes in by hand
      (*h.GetSumw2())[bin] += w2;
    };

    // With TOF: where the producer uses the TOF in the PID, a property of the pT bin, the TOF window applies and a pion
    // beyond the nσ_TOF axis is out of the denominator, as one beyond nσ_TPC's; below the threshold the TOF is no part
    // of the selection and the pion is counted whatever its nσ_TOF, as the fit of nσ_TPC alone sees it in the data
    // (data_correction_task's pi_tpc). The rule is asked of every pT bin a pion is counted in: a threshold inside one
    // stops the run. The cells of the under- and overflow of the nσ axes are among those visited (a THnSparse stores
    // them, at coordinate 0 or N + 1).
    std::array<int, Inputs::kDimensions> idx{};
    for (Long64_t i = 0; i < h4->GetNbins(); ++i) {
      const double w = h4->GetBinContent(i, idx.data());
      const int binPt = idx[Inputs::kAxisPt];
      // Skipped outside the map's pT range: no map bin reads them, so they are not counted and the TOF rule is not
      // asked for them. Not a rare case: the producer's axis goes beyond the map (0.2-4 GeV/c against a map to 3 in the
      // local MC of 27 November, 836 pions with TOF in 3-4 and 431 in the overflow, against 101685 inside).
      if (!inside(idx[Inputs::kAxisMult], mult) || !inside(binPt, pt))
        continue;
      if (!inside(idx[Inputs::kAxisNSigmaTPC], tpcDenominator))
        continue;
      const bool tofInPID = in.rule.UsesTOFInPID(ptAxis->GetBinLowEdge(binPt), ptAxis->GetBinUpEdge(binPt), ctx);
      if (tofInPID && !inside(idx[Inputs::kAxisNSigmaTOF], tofDenominator))
        continue;
      const double w2 = h4->GetBinError2(i);
      add(*hAll, binPt, w, w2);
      if (inside(idx[Inputs::kAxisNSigmaTPC], tpcWindow) && (!tofInPID || inside(idx[Inputs::kAxisNSigmaTOF], tofWindow))) {
        add(*hIn, binPt, w, w2);
      }
    }
    // Without TOF: the window is in nσ_TPC alone; the denominator takes the axis's range.
    for (int binPt = pt.first; binPt <= pt.last; ++binPt) {
      const auto [all, allError] = HistogramUtils::IntegralAndErrorInBins(h3, mult, {binPt, binPt}, tpcDenominator);
      const auto [inWindow, inWindowError] = HistogramUtils::IntegralAndErrorInBins(h3, mult, {binPt, binPt}, tpcWindow);
      add(*hAll, binPt, all, allError * allError);
      add(*hIn, binPt, inWindow, inWindowError * inWindowError);
    }

    // Merged to ptBinning before they are divided. The numerator is counted as a subset of the denominator, so a bin
    // with one and not the other cannot happen; the binomial ratio checks it all the same.
    hIn = HistogramUtils::RebinToTargetBinning(std::move(hIn), ptBinning, ctx);
    hAll = HistogramUtils::RebinToTargetBinning(std::move(hAll), ptBinning, ctx);
    std::unique_ptr<TH1> ratio = BinomialRatio(hIn.get(), hAll.get(),
                                               IONames::CorrectionMapName(data.name, IONames::CorrectionMap::WindowEfficiency, multTag),
                                               EmptyDenominator::Fatal, ctx);
    ratio->SetTitle(";p_{T} (GeV/#it{c});n#sigma window efficiency");
    return ratio;
  }

  // The fraction of the primary pions among the true ones the pion producer selects, multiplicity-integrated
  // (PrimaryFractionInputs), named after the union of the classes, at the pT binning of the efficiency
  // (AnalysisPtBinning): primary over primary + secondary from weak decay + secondary from material, the counts merged
  // before they are divided. A pT bin with no pion gives 0, which the consumer treats as any map bin that is not positive
  // (on_invalid_correction_bin).
  static std::unique_ptr<TH1> ComputePrimaryFraction(const AnalysisStructures::LoadedMC& data, std::span<const double> multBinning)
  {
    const AnalysisStructures::PrimaryFractionInputs& in = *data.primaryFraction;
    const std::string multTag = IONames::MultUnionTag(multBinning);
    const std::vector<double> ptBinning = AnalysisPtBinning(data);
    const std::string ctx = std::format("EfficiencyCalculator: {} primary fraction {}", data.name, multTag);
    std::unique_ptr<TH1> hPrimary = HistogramUtils::CloneDetached(in.primary.get(), std::format("h{}PrimFracPrimary_{}", data.name, multTag));
    std::unique_ptr<TH1> hAll = HistogramUtils::CloneDetached(in.primary.get(), std::format("h{}PrimFracAll_{}", data.name, multTag));
    hAll->Add(in.weakDecay.get());
    hAll->Add(in.material.get());

    hPrimary = HistogramUtils::RebinToTargetBinning(std::move(hPrimary), ptBinning, ctx);
    hAll = HistogramUtils::RebinToTargetBinning(std::move(hAll), ptBinning, ctx);
    std::unique_ptr<TH1> ratio = BinomialRatio(hPrimary.get(), hAll.get(), IONames::CorrectionMapName(data.name, IONames::CorrectionMap::PrimaryFraction, multTag),
                                               EmptyDenominator::Fatal, ctx);
    ratio->SetTitle(";p_{T} (GeV/#it{c});primary fraction");
    return ratio;
  }

  // The reconstructed Lambda from the charged Xi and those from the neutral ones, in this order, both per generated charged
  // Xi: (analysis pT of the Lambda, pT of the Xi). The counts merged on the Lambda axis before they are divided, as in every
  // ratio here, and the Xi one kept fine: the correlation tasks weight it with the Xi of the data. Not binomial: the neutral
  // Xi are not among the charged ones, nor are the Xi beyond |y| < 0.5 whose Lambda is inside.
  static std::array<std::unique_ptr<TH2>, 2> ComputeFeedDownMatrices(const AnalysisStructures::LoadedMC& data)
  {
    const AnalysisStructures::FeedDownInputs& in = *data.feedDown;
    const std::vector<double> lambdaBinning = AnalysisPtBinning(data);
    const std::vector<double> xiBinning = BinningUtils::AxisEdges(in.generatedXi->GetXaxis()); // that of the numerators, checked when read

    auto matrixOf = [&](const TH2* lambdaFromXi, const std::string& name) {
      const std::vector<BinningUtils::BinRange> sourceBins = BinningUtils::MapToSourceBins(
        BinningUtils::AxisEdges(lambdaFromXi->GetXaxis()), lambdaBinning, std::format("{} feed-down: an edge of 'rebinning_pt' in '{}'", data.name, lambdaFromXi->GetName()));

      std::unique_ptr<TH2> matrix = HistogramUtils::MakeHistogram<TH2D>(
        name, ";#Lambda p_{T} (GeV/#it{c});#Xi p_{T} (GeV/#it{c});reconstructed #Lambda per generated #Xi^{#pm}", lambdaBinning, xiBinning);
      int emptyBins = 0;
      for (int xiPtBin : BinningUtils::BinIndices(xiBinning)) {
        const auto [xi, xiError] = HistogramUtils::GetBinValueAndError(in.generatedXi.get(), xiPtBin);
        for (int lambdaPtBin : BinningUtils::BinIndices(lambdaBinning)) {
          const auto [sum, sumError] = HistogramUtils::IntegralAndErrorInBins(lambdaFromXi, sourceBins[lambdaPtBin], BinningUtils::BinRange::Single(xiPtBin));
          if (xi > 0.0)
            HistogramUtils::SetBinValueAndError(matrix.get(), lambdaPtBin, xiPtBin, {sum / xi, std::hypot(sumError, sum * xiError / xi) / xi});
          else if (sum > 0.0)
            ++emptyBins;
        }
      }
      if (emptyBins > 0)
        Logger::Warn("EfficiencyCalculator: {} feed-down: {} bins of '{}' have {} and no generated Xi: they are left at 0.", data.name, emptyBins,
                     lambdaFromXi->GetName(), data.name);
      return matrix;
    };
    return {matrixOf(in.fromCharged.get(), IONames::kFeedDownFromCharged), matrixOf(in.fromNeutral.get(), IONames::kFeedDownFromNeutral)};
  }
};
