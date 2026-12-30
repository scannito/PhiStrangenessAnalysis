#pragma once

#include "AnalysisStructures.h"
#include "BinningUtils.h"
#include "HistogramUtils.h"
#include "IONames.h"
#include "Logger.h"

#include "TF1.h"
#include "TH1.h"
#include "TH2.h"

#include <cmath>
#include <format>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

// The Lambda from Xi decays in the spectrum of one cell (multiplicity class, |Delta y| window), from the corrected Xi
// spectrum of the same cell (DESIGN_NOTES.md section 13, "The Λ feed-down"). With i a pT bin of the Lambda, j one of the
// Xi analysis, k one of the fine Xi bins of the matrix:
//   fromXi(i) = sum_k f(i, k) X(k) / (eff(i) width(i)),  X(k) = Y_Xi(j) width(j) w(k, j) for k in j
// f is reconstructed Lambda per generated Xi, so 'eff' turns fromXi into the corrected yield it is subtracted from. The
// Xi yields are the measured ones: the fit, or the MC, gives only w, how the Xi of a wide bin are spread inside it.
namespace FeedDown
{

// The Xi spectrum of a cell and the function fitted to it, null where the fit did not converge
struct XiSpectrum {
  std::unique_ptr<TH1> spectrum;
  std::unique_ptr<TF1> fit;

  bool Empty() const { return spectrum->GetMaximum() == 0.0 && spectrum->GetMinimum() == 0.0; }
};

// The Lambda from Xi decays in the spectrum of one cell, and what they were made from
struct LambdaFromXi {
  std::unique_ptr<TH1> total;    // What is subtracted
  std::unique_ptr<TH1> outside;  // The part of it from the Xi outside the measured pT, which only the fit gives
  std::unique_ptr<TH1> xiYields; // X(k)
};

// w is the fit's or the MC's (maps.xiShape), and the MC's without a fit. The Xi outside the measured pT come from the fit
// whatever the shape; without a fit they are left out. The signal losses, null when not applied: f counts the Xi of the
// reconstructed events and Y_Xi those of all, so the Xi yields are multiplied by theirs, and fromXi is divided by the
// Lambda's as the spectrum was.
// Errors: that of Y_Xi(j) moves all its k together (summed linearly inside j, in quadrature between them); those of f
// and of eff in quadrature. Not followed, so not in the errors of what is made from the bins: one Xi bin moves several
// Lambda bins together, which a trend adds as independent; the Lambda and the Xi of a cell share the error of the Xi, and
// so does their ratio; the error of eff is common to the spectrum itself and to every class. The choice of the shape and of
// the neutral Xi are systematics, not in the bins.
inline LambdaFromXi Compute(const AnalysisStructures::FeedDownMaps& maps, const XiSpectrum& xi, const TH1* signalLossXi,
                            const TH1* signalLossLambda, const std::string& spectrum)
{
  // Two binnings of the Xi: 'wideXiPtBin' is a bin of its analysis (wideXiBinning, j above), 'fineXiPtBin' one of the
  // matrix (fineXiBinning, k).
  const std::vector<double> lambdaBinning = BinningUtils::AxisEdges(maps.matrix->GetXaxis());
  const std::vector<double> fineXiBinning = BinningUtils::AxisEdges(maps.matrix->GetYaxis());
  const std::vector<double> wideXiBinning = BinningUtils::AxisEdges(xi.spectrum->GetXaxis());
  const bool shapeOfFit = maps.xiShape == AnalysisStructures::XiShape::Fit && xi.fit;

  auto fitted = [&](int fineXiPtBin) { return xi.fit->Integral(fineXiBinning[fineXiPtBin], fineXiBinning[fineXiPtBin + 1]); };
  auto lossOfXi = [&](int wideXiPtBin) { return signalLossXi ? HistogramUtils::GetBinValueAndError(signalLossXi, wideXiPtBin).first : 1.0; };

  LambdaFromXi fromXi;
  fromXi.xiYields = HistogramUtils::MakeHistogram<TH1D>(IONames::FeedDownRecordName(spectrum, IONames::FeedDownRecord::XiYields),
                                                        ";#Xi p_{T} (GeV/#it{c});#Xi per trigger and unit of #Deltay, per bin", fineXiBinning);

  // The Xi of each measured bin, spread over the fine ones: one range per measured bin
  const std::vector<BinningUtils::BinRange> inside = BinningUtils::MapToSourceBins(fineXiBinning, wideXiBinning, "FeedDown: the Xi analysis binning");
  for (int wideXiPtBin : BinningUtils::BinIndices(wideXiBinning)) {
    auto weight = [&](int fineXiPtBin) { return shapeOfFit ? fitted(fineXiPtBin) : HistogramUtils::GetBinValueAndError(maps.generatedXi.get(), fineXiPtBin).first; };
    double sumOfWeights = 0.0;
    for (int fineXiPtBin : BinningUtils::BinIndices(inside[wideXiPtBin]))
      sumOfWeights += weight(fineXiPtBin);
    const auto [density, densityError] = HistogramUtils::GetBinValueAndError(xi.spectrum.get(), wideXiPtBin);
    if (density == 0.0 && densityError == 0.0) {
      Logger::Warn("FeedDown: '{}': no Xi measured at pT {}: none of its Lambda is subtracted.", spectrum, BinningUtils::BinLabel(wideXiBinning, wideXiPtBin));
      continue;
    }
    if (!(sumOfWeights > 0.0))
      throw std::runtime_error(std::format("[FATAL] FeedDown: '{}': no Xi in {} GeV/c from the {}, so how those measured there are spread is not known.",
                                           spectrum, BinningUtils::BinLabel(wideXiBinning, wideXiPtBin), shapeOfFit ? "fit" : "MC"));
    const double scale = (wideXiBinning[wideXiPtBin + 1] - wideXiBinning[wideXiPtBin]) * lossOfXi(wideXiPtBin) / sumOfWeights;
    for (int fineXiPtBin : BinningUtils::BinIndices(inside[wideXiPtBin]))
      HistogramUtils::SetBinValueAndError(fromXi.xiYields.get(), fineXiPtBin, {density * scale * weight(fineXiPtBin), densityError * scale * weight(fineXiPtBin)});
  }

  // The Xi below the first measured bin and above the last one, their error still to be propagated
  // (DESIGN_NOTES.md, The Lambda feed-down): the covariance of the fit does not come with the function
  std::vector<BinningUtils::BinRange> outside;
  for (int fineXiPtBin : BinningUtils::BinIndices(fineXiBinning)) {
    const bool below = fineXiBinning[fineXiPtBin + 1] <= wideXiBinning.front() + BinningUtils::kEdgeTolerance;
    const bool above = fineXiBinning[fineXiPtBin] >= wideXiBinning.back() - BinningUtils::kEdgeTolerance;
    if (!xi.fit || !(below || above))
      continue;
    const double loss = lossOfXi(below ? 0 : BinningUtils::NBins(wideXiBinning) - 1); // that of the nearest measured bin
    HistogramUtils::SetBinValueAndError(fromXi.xiYields.get(), fineXiPtBin, {fitted(fineXiPtBin) * loss, 0.0});
    outside.push_back(BinningUtils::BinRange::Single(fineXiPtBin));
  }

  // The Lambda from the Xi of 'ranges', each a set of fine bins whose yields move together
  auto fold = [&](std::span<const BinningUtils::BinRange> ranges, const std::string& histName) {
    auto h = HistogramUtils::MakeHistogram<TH1D>(histName, ";p_{T} (GeV/#it{c});#Lambda from #Xi decays", lambdaBinning);
    for (int lambdaPtBin : BinningUtils::BinIndices(lambdaBinning)) {
      double sum = 0.0, variance = 0.0;
      for (const auto& range : ranges) {
        double rangeError = 0.0; // of the yields that move together, summed linearly
        for (int fineXiPtBin : BinningUtils::BinIndices(range)) {
          const auto [f, fError] = HistogramUtils::GetBinValueAndError(maps.matrix.get(), lambdaPtBin, fineXiPtBin);
          const auto [yield, yieldError] = HistogramUtils::GetBinValueAndError(fromXi.xiYields.get(), fineXiPtBin);
          sum += f * yield;
          rangeError += f * yieldError;
          variance += fError * fError * yield * yield;
        }
        variance += rangeError * rangeError;
      }
      const auto [efficiency, efficiencyError] = HistogramUtils::GetBinValueAndError(maps.efficiency.get(), lambdaPtBin);
      const double loss = signalLossLambda ? HistogramUtils::GetBinValueAndError(signalLossLambda, lambdaPtBin).first : 1.0;
      const double divisor = efficiency * loss * (lambdaBinning[lambdaPtBin + 1] - lambdaBinning[lambdaPtBin]);
      const double value = sum / divisor;
      HistogramUtils::SetBinValueAndError(h.get(), lambdaPtBin, {value, std::hypot(std::sqrt(variance) / divisor, value * efficiencyError / efficiency)});
    }
    return h;
  };
  std::vector<BinningUtils::BinRange> allRanges = inside;
  allRanges.insert(allRanges.end(), outside.begin(), outside.end());
  fromXi.total = fold(allRanges, IONames::FeedDownRecordName(spectrum, IONames::FeedDownRecord::Subtracted));
  fromXi.outside = fold(outside, IONames::FeedDownRecordName(spectrum, IONames::FeedDownRecord::Outside));
  return fromXi;
}

} // namespace FeedDown
