#pragma once

#include "AnalysisStructures.h"
#include "BinningUtils.h"
#include "HistogramUtils.h"
#include "Logger.h"
#include "RootIOHelpers.h"

#include "TAxis.h"
#include "TDirectory.h"
#include "TF1.h"
#include "TH1.h"
#include "TH2.h"

#include <format>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

class CorrelationCalculator
{
 public:
  enum class AxisTarget { DeltaPhi_X = 0,
                          DeltaY_Y };

  // How the mixed event is normalised before it divides the same event: a choice that changes the numbers, so the
  // configuration declares it (me_normalization)
  enum class MENormalization { Area,                // its integral over Delta y, that of an acceptance that is 1 at zero
                               BinsAtZero,          // the mean of the bins at zero, which is below the value at zero
                               BinsAtZeroCorrected, // the value at zero: that mean over BinsAtZeroOverPeak
                               Fit };               // the value at zero, a0 of a0 + a1|x| + a2 x^2 fitted near Delta y = 0

  // Whether a normalisation depends on the |y| the particles were selected in (Options::rapidityCut)
  static bool NeedsRapidityCut(MENormalization normalization)
  {
    return normalization == MENormalization::Area || normalization == MENormalization::BinsAtZeroCorrected;
  }

  // What the calculator does, fixed for a run. Built with designated initialisers, so the
  // call site says which switch is which; what it does not write is off.
  struct Options {
    // Named as the tasks name them, after their configuration keys, so one switch has one name in both layers
    // (readProjectionCache: the bool the calculator needs of projection_cache, which has three values).
    bool applyME{false};                                          // apply_mixed_events: divide by the mixed event
    bool readProjectionCache{false};                              // projection_cache other than "rebuild": read the projections from ioDir instead of projecting the THnSparse
    bool engine2D{false};                                         // the 2D engine (Extract2D) instead of the 1D one (Extract1D)
    bool doMoreQA{false};                                         // do_more_qa: write the 2D and 1D QA objects into qaDir (2D engine only)
    MENormalization meNormalization{MENormalization::BinsAtZero}; // me_normalization, always set by the tasks
    std::optional<double> rapidityCut{};                          // the |y| of the candidates, where NeedsRapidityCut
    AxisTarget projectionAxis{AxisTarget::DeltaY_Y};              // projection_axis, the same for every cell of a run; Delta phi only with the 2D engine, and refused by the tasks for now
  };

  // One cell of the containers: the cut that selects it and the name its projections are written and read under, in
  // one object, since the name is what a cache is read by.
  struct Cell {
    std::vector<HistogramUtils::AxisToCut> cuts;
    std::string nameBase;
  };

  // One extraction: the cell to cut, the corrections to apply, where to read and write. The mixed event has a cell of
  // its own, which is the same event's or a wider one (me_mult: the union of the multiplicity classes).
  struct Request {
    const Cell& cell;
    const Cell& meCell;
    double totalCorrection;
    double triggerBkgRatio;
    TDirectory* ioDir{nullptr};                               // projections cache, written or read
    TDirectory* qaDir{nullptr};                               // QA objects (2D engine with doMoreQA)
    std::optional<AnalysisStructures::Range> orthogonalCut{}; // range on the other axis (2D engine)
  };

  explicit CorrelationCalculator(Options options) : opt(options) {}

  // Which projections each engine can make, stated once. The 1D engine projects on Delta y
  // only: Delta phi there needs a normalisation of the mixed event that is still to be
  // decided (DESIGN_NOTES.md section 6). Delta phi is refused by the tasks in every engine for now, before this is
  // asked (CorrelationTaskBase::InitCommonFlags): this is the rule that applies once that is lifted. Asked by the tasks at Init
  // (CorrelationTaskBase::RequireEngineSettingsSupported), which stop before loading any
  // data and can name the keys to change; an engine asked for an axis it does not support
  // would otherwise answer with a Delta y projection.
  static bool Supports(bool engine2D, AxisTarget axis) { return engine2D || axis == AxisTarget::DeltaY_Y; }

  // The corrected, sideband-subtracted correlation of one cell, projected on projectionAxis.
  std::unique_ptr<TH1> ExtractCorrectedSignal(const AnalysisStructures::LoadedAssocData& data, const Request& req) const
  {
    return opt.engine2D ? Extract2D(data, req) : Extract1D(data, req);
  }

 private:
  Options opt;

  constexpr static int kAxisDeltaY = 3;   // Axis index for Delta y in the THnSparse
  constexpr static int kAxisDeltaPhi = 4; // Axis index for Delta Phi in the THnSparse

  // The four inputs of an extraction - signal and sideband, same event and mixed event - with
  // what follows from the engine, which is the histogram type: TH2 for the 2D engine, TH1 for
  // the 1D one. The names (under which the four are projected, written to the cache and read
  // back, so the two sides cannot drift apart) and the axes to project are derived from H
  // here, once; a 1D input with the 2D suffix cannot be written. The names are fixed at
  // construction and given to the histograms, not a second copy of what they hold.
  template <typename H>
  struct Inputs {
    static constexpr bool k2D = std::is_base_of_v<TH2, H>;

    Inputs(const Cell& cell, const Cell& meCell)
      : nameSig(std::format("{}Signal{}", cell.nameBase, Suffix())), nameSb(std::format("{}Sideband{}", cell.nameBase, Suffix())), nameMeSig(std::format("{}MESignal{}", meCell.nameBase, Suffix())), nameMeSb(std::format("{}MESideband{}", meCell.nameBase, Suffix())) {}

    const std::string nameSig, nameSb, nameMeSig, nameMeSb;
    std::unique_ptr<H> sig, sb, meSig, meSb;

    // Y = Delta y, X = Delta phi in the 2D projection.
    static std::vector<int> ProjAxes() { return k2D ? std::vector<int>{kAxisDeltaY, kAxisDeltaPhi} : std::vector<int>{kAxisDeltaY}; }

   private:
    static const char* Suffix() { return k2D ? "2D" : ""; }
  };

  // Shared by the two engines: the four inputs, read from the cache or projected. Only freshly
  // projected histograms are written to the cache; what was read from it is already there.
  template <typename H>
  Inputs<H> LoadOrProject(const AnalysisStructures::LoadedAssocData& data, const Request& req) const
  {
    return opt.readProjectionCache ? ReadFromCache<H>(req) : ProjectAndCache<H>(data, req);
  }

  // Reads only. The sideband may be missing (a warning, not an error); with mixed events, a
  // sideband comes with its mixed event, the rule ProjectAndCache follows, so a sideband without
  // it means a damaged cache and stops the run (the cell would subtract a sideband never divided
  // by the mixed event from a signal that was). A
  // missing cache directory is the caller's to report (CorrelationTaskBase::ProjectionCacheDir,
  // which names the file and what to do); a null ioDir reaching here stops in RootIO.
  template <typename H>
  Inputs<H> ReadFromCache(const Request& req) const
  {
    static constexpr std::string_view ctx =
      "CorrelationCalculator, projection cache (it holds its last build only: rebuild it with 'projection_cache': 'rebuild')";
    Inputs<H> in(req.cell, req.meCell);
    in.sig = RootIO::GetUniqueOrThrow<H>(req.ioDir, in.nameSig, ctx);
    in.sb = RootIO::GetUniqueOrWarn<H>(req.ioDir, in.nameSb, "CorrelationCalculator");
    if (opt.applyME) {
      in.meSig = RootIO::GetUniqueOrThrow<H>(req.ioDir, in.nameMeSig, ctx);
      if (in.sb)
        in.meSb = RootIO::GetUniqueOrThrow<H>(req.ioDir, in.nameMeSb, ctx);
    }
    return in;
  }

  // Projects the THnSparse and, when ioDir is given, writes the result to the cache: the only
  // place the cache is written. The sideband is optional; with mixed events, a sideband comes
  // with its mixed event (CorrelationTaskBase::AssocContainerKinds declares them as a pair), and one without stops here.
  // The signal and its mixed event are always loaded (LoadAssocData), so they are not checked.
  template <typename H>
  Inputs<H> ProjectAndCache(const AnalysisStructures::LoadedAssocData& data, const Request& req) const
  {
    const std::vector<int> projAxes = Inputs<H>::ProjAxes();
    Inputs<H> in(req.cell, req.meCell);
    in.sig = HistogramUtils::ProjectTHnSparse<H>(data.h5DataSignal.get(), req.cell.cuts, projAxes, in.nameSig);
    if (data.h5DataSideband)
      in.sb = HistogramUtils::ProjectTHnSparse<H>(data.h5DataSideband.get(), req.cell.cuts, projAxes, in.nameSb);

    if (opt.applyME) {
      in.meSig = HistogramUtils::ProjectTHnSparse<H>(data.h5DataMESignal.get(), req.meCell.cuts, projAxes, in.nameMeSig);
      if (in.sb) {
        if (!data.h5DataMESideband)
          throw std::runtime_error(std::format("[FATAL] CorrelationCalculator: a sideband for {} without its mixed-event sideband THnSparse", data.name));
        in.meSb = HistogramUtils::ProjectTHnSparse<H>(data.h5DataMESideband.get(), req.meCell.cuts, projAxes, in.nameMeSb);
      }
    }

    if (req.ioDir) {
      req.ioDir->cd();
      in.sig->Write(nullptr, TObject::kOverwrite);
      if (in.sb)
        in.sb->Write(nullptr, TObject::kOverwrite);
      if (opt.applyME) {
        in.meSig->Write(nullptr, TObject::kOverwrite);
        if (in.meSb)
          in.meSb->Write(nullptr, TObject::kOverwrite);
      }
    }
    return in;
  }

  // The normalisation of the mixed event, chosen by opt.meNormalization: divided by it, the mixed event is the acceptance
  // of the pairs, the fraction of them kept at each Delta y. Two particles flat in |y| < ycut are kept as
  // 1 - |Delta y| / (2 ycut), a triangle of height 1 and area 2 ycut (DESIGN_NOTES.md section 6).

  // The height of the triangle that has the area of this mixed event, in counts. It is the norm also with an efficiency
  // that depends on y, when the mixed event at zero is not at that height: the area stays that of the triangle, as long
  // as the efficiency divided out is the average over y (one per pT cell, applied here) or the pairs were weighted
  // candidate by candidate (online).
  double AreaNorm(const TH1* deltaY) const
  {
    const TAxis* axis = deltaY->GetXaxis();
    const double reach = 2.0 * opt.rapidityCut.value(); // the largest |Delta y| of a pair
    if (axis->GetXmin() > -reach + BinningUtils::kEdgeTolerance || axis->GetXmax() < reach - BinningUtils::kEdgeTolerance)
      throw std::runtime_error(std::format(
        "[FATAL] CorrelationCalculator: the mixed event covers {:g} < Delta y < {:g}, and its pairs go to {:g}: its area "
        "is not known. Use another 'me_normalization', or a train with the whole Delta y axis.",
        axis->GetXmin(), axis->GetXmax(), reach));
    return deltaY->Integral("width") / reach;
  }

  // The mean of the bins at zero (BinsAtZero) over the height of the triangle: 0.95 with two bins of 0.1 and ycut = 0.5,
  // closer to 1 the narrower the bins. PWGCF has the same factor (CorrelationContainer::getSumOfRatios, "finite bin
  // correction").
  double BinsAtZeroOverPeak(const TAxis* deltaYAxis) const
  {
    const double reach = deltaYAxis->GetBinUpEdge(BinsAtZero(deltaYAxis).second); // the bins go from -reach to reach
    return 1.0 - reach / (4.0 * opt.rapidityCut.value());                         // their mean |Delta y| is reach / 2
  }

  // The norm of a mixed event, from its Delta y distribution
  double DeltaYNorm(const TH1* deltaY) const
  {
    switch (opt.meNormalization) {
      case MENormalization::Area:
        return AreaNorm(deltaY);
      case MENormalization::BinsAtZero:
        return GetZeroAvg(deltaY);
      case MENormalization::BinsAtZeroCorrected:
        return GetZeroAvg(deltaY) / BinsAtZeroOverPeak(deltaY->GetXaxis());
      case MENormalization::Fit: {
        // On a copy, so that the fit is not attached to the histogram
        const std::unique_ptr<TH1> copy = HistogramUtils::CloneDetached(deltaY, deltaY->GetName());
        return GetZeroAvgFromFit(copy.get());
      }
    }
    throw std::logic_error("[FATAL] CorrelationCalculator: unknown MENormalization.");
  }

  // The norm of a mixed event in (Delta phi, Delta y). Area and Fit: that of its Delta y projection per Delta phi bin,
  // AVERAGED OVER Delta phi. The bins at zero: those at (Delta phi, Delta y) = (0, 0), the value AT Delta phi = 0. They
  // agree only if the mixed event is flat in Delta phi.
  double DeltaPhiDeltaYNorm(const TH2* me) const
  {
    switch (opt.meNormalization) {
      case MENormalization::BinsAtZero:
        return GetZeroZeroAvg(me);
      case MENormalization::BinsAtZeroCorrected:
        return GetZeroZeroAvg(me) / BinsAtZeroOverPeak(me->GetYaxis());
      // Both from the Delta y projection: DeltaYNorm chooses between them
      case MENormalization::Area:
      case MENormalization::Fit: {
        const std::unique_ptr<TH1> deltaY(me->ProjectionY(std::format("{}_deltaY", me->GetName()).c_str()));
        deltaY->SetDirectory(0);
        return DeltaYNorm(deltaY.get()) / me->GetNbinsX();
      }
    }
    throw std::logic_error("[FATAL] CorrelationCalculator: unknown MENormalization.");
  }

  void NormalizeME1D(TH1* me) const { ScaleMixedEvent(me, DeltaYNorm(me)); }
  void NormalizeME2D(TH2* me) const { ScaleMixedEvent(me, DeltaPhiDeltaYNorm(me)); }

  // A normalisation that cannot be computed (an empty mixed event, or empty at zero, in a cell with few
  // pairs) leaves the mixed event as it is, so the same event is divided by raw mixed-event
  // counts and the cell is off by orders of magnitude. Kept as it was, but no longer silent
  // (CLAUDE.md: a correction that cannot be computed is not a correction of 1).
  static void ScaleMixedEvent(TH1* me, double norm)
  {
    if (norm > 0) {
      me->Scale(1.0 / norm);
      return;
    }
    // One constant text, so the end-of-run summary counts it once with (xN) instead of filling
    // its list of distinct warnings cell by cell; which cell is in the Info line before it.
    Logger::Info("CorrelationCalculator: mixed event '{}': normalisation {}", me->GetName(), norm);
    Logger::Warn(
      "CorrelationCalculator: the normalisation of a mixed event is not positive and it is left unnormalised; its cell is "
      "divided by raw mixed-event counts (the cells are in the Info lines above each)");
  }

  // The bins at zero of an axis: the two that meet there, or twice the one around it
  static std::pair<int, int> BinsAtZero(const TAxis* axis) { return {axis->FindFixBin(-1e-6), axis->FindFixBin(1e-6)}; }

  // The content at x = 0: the bin around zero, or the mean of the two bins that meet at zero.
  static double GetZeroAvg(const TH1* h)
  {
    if (!h)
      return 0.0;
    const auto [left, right] = BinsAtZero(h->GetXaxis());
    return (h->GetBinContent(left) + h->GetBinContent(right)) / 2.0;
  }

  // The content at (0, 0): the bin around it, or the mean of the bins that meet there, two (zero on an edge of one axis)
  // or four. A bin taken twice counts twice, so the mean over four is right in every case.
  static double GetZeroZeroAvg(const TH2* h)
  {
    if (!h)
      return 0.0;
    const auto [left, right] = BinsAtZero(h->GetXaxis());
    const auto [down, up] = BinsAtZero(h->GetYaxis());
    return (h->GetBinContent(left, down) + h->GetBinContent(left, up) +
            h->GetBinContent(right, down) + h->GetBinContent(right, up)) / 4.0;
  }

  // Constant term of a fit near zero. The range (0.5) and the shape are fixed here: with the fit
  // available to both engines they may become configurable (DESIGN_NOTES.md section 6).
  double GetZeroAvgFromFit(TH1* h, double fitRange = 0.5) const
  {
    if (!h)
      return 0.0;

    // Fit a constant in the range [-fitRange, fitRange]
    std::unique_ptr<TF1> fitFunc = std::make_unique<TF1>("fitFunc", "[0] + [1]*abs(x) + [2]*x*x", -fitRange, fitRange);
    // R = use range, Q = quiet mode. A non-zero status is reported, not interpreted: it is the
    // minimiser's code, and some non-zero values leave a usable minimum. a0 is used as before.
    const int status = h->Fit(fitFunc.get(), "RQ");
    if (status != 0) {
      Logger::Info("CorrelationCalculator: fit normalising mixed event '{}': status {}", h->GetName(), status);
      Logger::Warn(
        "CorrelationCalculator: a fit normalising a mixed event returned a non-zero status (see TH1::Fit; "
        "0 is a successful fit); its a0 is used as it is (the cells are in the Info lines above each)");
    }

    return fitFunc->GetParameter(0);
  }

  // =========================================================================
  // UNIVERSAL 2D ENGINE
  // =========================================================================
  std::unique_ptr<TH1> Extract2D(const AnalysisStructures::LoadedAssocData& data, const Request& req) const
  {
    // Short names for the body below, which is the engine as it was.
    const std::string& histNameBase = req.cell.nameBase;
    const double totalCorrection = req.totalCorrection;
    const double triggerBkgRatio = req.triggerBkgRatio;
    TDirectory* qaDir = req.qaDir;
    const auto& orthogonalCut = req.orthogonalCut;

    // 1. Loading / Projection. Y = Delta y, X = Delta phi.
    Inputs<TH2> in = LoadOrProject<TH2>(data, req);
    std::unique_ptr<TH2>& h2Signal = in.sig;
    std::unique_ptr<TH2>& h2Sideband = in.sb;
    std::unique_ptr<TH2>& h2MESignal = in.meSig;
    std::unique_ptr<TH2>& h2MESideband = in.meSb;

    // 2. ME normalization (if requested)
    if (opt.applyME) {
      NormalizeME2D(h2MESignal.get());
      if (h2MESideband)
        NormalizeME2D(h2MESideband.get());
    }

    // 3. Correction: divided by efficiency x signal loss
    h2Signal->Scale(1.0 / totalCorrection);
    // Sideband Scaling
    if (h2Sideband)
      h2Sideband->Scale(triggerBkgRatio / totalCorrection);

    // 4. 2D Division
    if (opt.applyME && h2MESignal)
      h2Signal->Divide(h2MESignal.get());

    if (h2Sideband) {
      if (opt.applyME && h2MESideband)
        h2Sideband->Divide(h2MESideband.get());
    }

    std::unique_ptr<TH1> h1Final1D;

    // 5. Uncut QA (if requested)
    if (qaDir && opt.doMoreQA) {
      qaDir->cd();
      h2Signal->Write(std::format("{}Signal2D_MECorrected_Uncut", histNameBase).c_str(), TObject::kOverwrite);
      if (h2Sideband)
        h2Sideband->Write(std::format("{}Sideband2D_MECorrected_Uncut", histNameBase).c_str(), TObject::kOverwrite);

      // QA: X axis (Delta Phi)
      std::unique_ptr<TH1> h1QASignalDPhi(h2Signal->ProjectionX(std::format("{}Signal1D_dPhi_Uncut", histNameBase).c_str()));
      h1QASignalDPhi->SetDirectory(0);
      std::unique_ptr<TH1> h1QASidebandDPhi = h2Sideband ? std::unique_ptr<TH1>(h2Sideband->ProjectionX(std::format("{}Sideband1D_dPhi_Uncut", histNameBase).c_str())) : nullptr;
      if (h1QASidebandDPhi)
        h1QASidebandDPhi->SetDirectory(0);
      std::unique_ptr<TH1> h1QAFinalDPhi = HistogramUtils::CloneDetached(h1QASignalDPhi.get(), std::format("{}Final_dPhi_Uncut", histNameBase));
      if (h1QASidebandDPhi && triggerBkgRatio > 0)
        h1QAFinalDPhi->Add(h1QASidebandDPhi.get(), -1);

      // QA: Y axis (Delta y)
      std::unique_ptr<TH1> h1QASignalDy(h2Signal->ProjectionY(std::format("{}Signal1D_dy_Uncut", histNameBase).c_str()));
      h1QASignalDy->SetDirectory(0);
      std::unique_ptr<TH1> h1QASidebandDy = h2Sideband ? std::unique_ptr<TH1>(h2Sideband->ProjectionY(std::format("{}Sideband1D_dy_Uncut", histNameBase).c_str())) : nullptr;
      if (h1QASidebandDy)
        h1QASidebandDy->SetDirectory(0);
      std::unique_ptr<TH1> h1QAFinalDy = HistogramUtils::CloneDetached(h1QASignalDy.get(), std::format("{}Final_dy_Uncut", histNameBase));
      if (h1QASidebandDy && triggerBkgRatio > 0)
        h1QAFinalDy->Add(h1QASidebandDy.get(), -1);

      if (!orthogonalCut) {
        TH1* targetQA = (opt.projectionAxis == AxisTarget::DeltaPhi_X) ? h1QAFinalDPhi.get() : h1QAFinalDy.get();

        h1Final1D = HistogramUtils::CloneDetached(targetQA, std::format("{}Final{}", histNameBase, (opt.projectionAxis == AxisTarget::DeltaPhi_X) ? "_dPhi" : "_dy"));
      }

      h1QASignalDPhi->Write(nullptr, TObject::kOverwrite);
      if (h1QASidebandDPhi)
        h1QASidebandDPhi->Write(nullptr, TObject::kOverwrite);
      h1QAFinalDPhi->Write(nullptr, TObject::kOverwrite);

      h1QASignalDy->Write(nullptr, TObject::kOverwrite);
      if (h1QASidebandDy)
        h1QASidebandDy->Write(nullptr, TObject::kOverwrite);
      h1QAFinalDy->Write(nullptr, TObject::kOverwrite);
    }

    if (!h1Final1D) {
      // 6. Orthogonal Cut (If requested)
      if (orthogonalCut) {
        auto [cutMin, cutMax] = *orthogonalCut;
        if (opt.projectionAxis == AxisTarget::DeltaPhi_X) {
          // If projecting onto X, cut the Y axis (Delta y)
          int binMin = h2Signal->GetYaxis()->FindBin(cutMin + 1e-6);
          int binMax = h2Signal->GetYaxis()->FindBin(cutMax - 1e-6);
          h2Signal->GetYaxis()->SetRange(binMin, binMax);
          if (h2Sideband)
            h2Sideband->GetYaxis()->SetRange(binMin, binMax);
        } else {
          // If projecting onto Y, cut the X axis (Delta Phi)
          int binMin = h2Signal->GetXaxis()->FindBin(cutMin + 1e-6);
          int binMax = h2Signal->GetXaxis()->FindBin(cutMax - 1e-6);
          h2Signal->GetXaxis()->SetRange(binMin, binMax);
          if (h2Sideband)
            h2Sideband->GetXaxis()->SetRange(binMin, binMax);
        }
      }

      std::unique_ptr<TH1> h1Sig1D = (opt.projectionAxis == AxisTarget::DeltaPhi_X)
                                       ? std::unique_ptr<TH1>(h2Signal->ProjectionX(std::format("{}Signal1D_dPhi", histNameBase).c_str()))
                                       : std::unique_ptr<TH1>(h2Signal->ProjectionY(std::format("{}Signal1D_dy", histNameBase).c_str()));
      h1Sig1D->SetDirectory(0);

      std::unique_ptr<TH1> h1Sideband1D;
      if (h2Sideband) {
        h1Sideband1D = (opt.projectionAxis == AxisTarget::DeltaPhi_X)
                         ? std::unique_ptr<TH1>(h2Sideband->ProjectionX(std::format("{}Sideband1D_dPhi", histNameBase).c_str()))
                         : std::unique_ptr<TH1>(h2Sideband->ProjectionY(std::format("{}Sideband1D_dy", histNameBase).c_str()));
        h1Sideband1D->SetDirectory(0);
      }

      h1Final1D = HistogramUtils::CloneDetached(h1Sig1D.get(), std::format("{}Final{}", histNameBase, (opt.projectionAxis == AxisTarget::DeltaPhi_X) ? "_dPhi" : "_dy"));
      if (h1Sideband1D && triggerBkgRatio > 0) {
        h1Final1D->Add(h1Sideband1D.get(), -1);
      }

      if (qaDir && opt.doMoreQA && orthogonalCut) {
        qaDir->cd();
        h2Signal->Write(std::format("{}Signal2D_MECorrected_Cut", histNameBase).c_str(), TObject::kOverwrite);
        if (h2Sideband)
          h2Sideband->Write(std::format("{}Sideband2D_MECorrected_Cut", histNameBase).c_str(), TObject::kOverwrite);
        h1Sig1D->Write(nullptr, TObject::kOverwrite);
        if (h1Sideband1D)
          h1Sideband1D->Write(nullptr, TObject::kOverwrite);
        h1Final1D->Write(nullptr, TObject::kOverwrite);
      }
    }

    return h1Final1D;
  }

  // =========================================================================
  // 1D ENGINE (used if opt.engine2D is false): projects on Delta y only, see ExtractCorrectedSignal
  // =========================================================================
  std::unique_ptr<TH1> Extract1D(const AnalysisStructures::LoadedAssocData& data, const Request& req) const
  {
    // 1. Load from cache or project THnSparse on the fly
    Inputs<TH1> in = LoadOrProject<TH1>(data, req);

    // 2. Correction: divided by efficiency x signal loss
    in.sig->Scale(1.0 / req.totalCorrection);

    // 3. Mixed Event Correction
    if (opt.applyME) {
      NormalizeME1D(in.meSig.get());
      in.sig->Divide(in.meSig.get());
    }

    if (in.sb) {
      if (opt.applyME && in.meSb) {
        NormalizeME1D(in.meSb.get());
        in.sb->Divide(in.meSb.get());
      }
      in.sb->Scale(req.triggerBkgRatio / req.totalCorrection);
    }

    // 4. Final Subtraction
    std::unique_ptr<TH1> h1FinalSignal = HistogramUtils::CloneDetached(in.sig.get(), req.cell.nameBase);
    if (in.sb && req.triggerBkgRatio > 0)
      h1FinalSignal->Add(in.sb.get(), -1);

    return h1FinalSignal;
  }
};
