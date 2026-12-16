#pragma once

#include "Logger.h"
#include "RootIOHelpers.h"

#include "TCanvas.h"
#include "TClass.h"
#include "TColor.h"
#include "TDirectory.h"
#include "TFile.h"
#include "TH1.h"
#include "THLimitsFinder.h"
#include "TKey.h"
#include "TLatex.h"
#include "TLegend.h"
#include "TLine.h"
#include "TPad.h"
#include "TROOT.h"
#include "TStyle.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <format>
#include <initializer_list>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

// =============================================================================
// CanvasManager: centralized lifecycle, layout factory, ALICE styling, and IO
// for ROOT canvases.
//
// Solves four problems that grew across the analysis tasks:
// 1. Proliferation of hardcoded std::unique_ptr<TCanvas> members in data structures
//    (e.g. LoadedMC, LoadedPurity), which required touching multiple structs and
//    lambdas whenever a new diagnostic or ratio plot was introduced.
// 2. ROOT global canvas list collisions: TCanvas registers itself globally in
//    gROOT->GetListOfCanvases() regardless of TDirectory, causing segfaults or
//    warnings on duplicate names across tasks or loops.
// 3. Lack of standardized layout factories (split ratio pads 70/30 with seamless
//    borders, font-size compensation on smaller pads, multibin grid pads).
// 4. Repeated writeCanvas boilerplate across tasks, and missing unified export to
//    multi-page PDF reports or disk images.
// =============================================================================

// These two live outside the class on purpose: a nested struct with default member
// initializers cannot be used as a default argument (`= PadMargins{}`) of a member
// function of its enclosing class - a real compiler rejects it, Cling lets it pass.
// CanvasManager re-exports them below, so CanvasManager::PadMargins and
// CanvasManager::YRangeOptions keep working unchanged for every caller.
namespace CanvasInfo
{
struct PadMargins {
  double left{0.14};
  double right{0.05};
  double top{0.08};
  double bottom{0.12};
};

// Options for multi-histogram automatic Y-range determination
struct YRangeOptions {
  bool isLogY{false};
  bool zeroBaseline{false};  // If true and min >= 0, sets Y min to 0.0 (e.g. counts/spectra)
  bool includeErrors{true};  // Includes bin error bars in min/max evaluation
  double topMargin{0.25};    // Headroom above maximum, as a fraction of the span (of its decades in log scale)
  double bottomMargin{0.10}; // Footroom below minimum, the same way
};
} // namespace CanvasInfo

class CanvasManager
{
 public:
  using PadMargins = CanvasInfo::PadMargins;
  using YRangeOptions = CanvasInfo::YRangeOptions;

  // The size of a single-pad canvas when none is given (CreateCanvas)
  static constexpr int kDefaultWidth = 800;
  static constexpr int kDefaultHeight = 600;

  // Holds the components of a dual-pad canvas (e.g. distribution on top, ratio on bottom)
  struct RatioCanvas {
    TCanvas* canvas{nullptr};
    TPad* topPad{nullptr};
    TPad* bottomPad{nullptr};
    double fontScale{1.0}; // Compensates font sizes in bottom pad (pad height ratio)
  };
  struct JoinedPads { // CreateJoinedPads
    TCanvas* canvas{nullptr};
    std::vector<TPad*> pads;
  };

  CanvasManager(bool showStats = false)
  {
    SetOptStat(showStats);
  }
  ~CanvasManager() = default;

  CanvasManager(const CanvasManager&) = delete;
  CanvasManager& operator=(const CanvasManager&) = delete;
  CanvasManager(CanvasManager&&) noexcept = default;
  CanvasManager& operator=(CanvasManager&&) noexcept = default;

  // ---------------------------------------------------------------------------
  // 1. Registry & Lifecycle Management
  // ---------------------------------------------------------------------------

  // Creates a standard single-pad canvas, unregistering any existing colliding object
  // from ROOT's global canvas list.
  TCanvas* CreateCanvas(const std::string& name, const std::string& title = "",
                        int width = kDefaultWidth, int height = kDefaultHeight,
                        const PadMargins& margins = PadMargins{})
  {
    return CreateCanvas(name, title, std::vector<std::string>{}, width, height, margins);
  }

  // Creates a standard single-pad canvas with an associated target directory path in ROOT files.
  TCanvas* CreateCanvas(const std::string& name, const std::string& title,
                        const std::vector<std::string>& targetPath,
                        int width = kDefaultWidth, int height = kDefaultHeight,
                        const PadMargins& margins = PadMargins{})
  {
    CleanGlobalCollision(name);
    const std::string cTitle = title.empty() ? name : title;
    auto c = std::make_unique<TCanvas>(name.c_str(), cTitle.c_str(), width, height);
    SetPadMargins(c.get(), margins);
    if (!targetPath.empty()) {
      canvasPaths[name] = targetPath;
    }
    return RecordCanvas(std::move(c));
  }

  // Registers an existing unique_ptr<TCanvas>, taking ownership.
  TCanvas* RegisterCanvas(std::unique_ptr<TCanvas> canvas, const std::vector<std::string>& targetPath = {})
  {
    if (!canvas)
      return nullptr;
    if (!targetPath.empty()) {
      canvasPaths[canvas->GetName()] = targetPath;
    }
    return RecordCanvas(std::move(canvas));
  }

  // Sets or updates the target directory path in ROOT files for a managed canvas.
  void SetCanvasPath(const std::string& name, const std::vector<std::string>& targetPath)
  {
    canvasPaths[name] = targetPath;
  }

  std::vector<std::string> GetCanvasPath(const std::string& name) const
  {
    auto it = canvasPaths.find(name);
    return it != canvasPaths.end() ? it->second : std::vector<std::string>{};
  }

  // Lookups
  TCanvas* GetCanvas(const std::string& name) const
  {
    auto it = canvases.find(name);
    return it != canvases.end() ? it->second.get() : nullptr;
  }

  TCanvas* RequireCanvas(const std::string& name) const
  {
    TCanvas* c = GetCanvas(name);
    if (!c) {
      throw std::runtime_error(std::format("[FATAL] CanvasManager: Canvas '{}' not found in registry", name));
    }
    return c;
  }

  bool HasCanvas(const std::string& name) const
  {
    return canvases.contains(name);
  }

  // Releases ownership to caller, removing from manager. [[nodiscard]] because
  // discarding the result destroys the canvas, which is a different intention:
  // that one is DestroyCanvas, and should be said by name.
  [[nodiscard]] std::unique_ptr<TCanvas> ReleaseCanvas(const std::string& name)
  {
    canvasPaths.erase(name);
    autoYRanges.erase(name);
    auto it = canvases.find(name);
    if (it == canvases.end())
      return nullptr;
    auto c = std::move(it->second);
    canvases.erase(it);
    std::erase(canvasOrder, name);
    return c;
  }

  // Removes a canvas from the registry and destroys it, together with every
  // primitive drawn on it with kCanDelete. Unknown names are a no-op.
  void DestroyCanvas(const std::string& name)
  {
    canvasPaths.erase(name);
    autoYRanges.erase(name);
    canvases.erase(name);
    std::erase(canvasOrder, name);
  }

  const std::map<std::string, std::unique_ptr<TCanvas>>& GetAllCanvases() const { return canvases; }
  const std::vector<std::string>& GetCanvasOrder() const { return canvasOrder; }

  void Clear()
  {
    canvases.clear();
    canvasOrder.clear();
    canvasPaths.clear();
    autoYRanges.clear();
  }

  // Declares, next to the creation of a canvas, that its Y axis is to be fitted to
  // the histograms drawn on it. The adjustment is applied by the manager itself,
  // every time it writes or exports the canvas - so after the last histogram has
  // been drawn, which for a summary canvas filled over a loop is the only moment
  // the range is known.
  //
  // It takes the canvas and not a name on purpose: the name then appears once, where
  // the canvas is created. Adjusting at write time by a name rebuilt elsewhere was
  // the alternative, and a rebuilt name that drifts is skipped without a word.
  // Log scale is read from the pad when the adjustment runs, so SetLogy may come
  // before or after this call.
  void SetAutoYRange(TCanvas* canvas, const YRangeOptions& opts = YRangeOptions{})
  {
    if (!canvas || GetCanvas(canvas->GetName()) != canvas) {
      throw std::runtime_error(std::format("[FATAL] CanvasManager::SetAutoYRange: canvas '{}' is not managed by this manager",
                                           canvas ? canvas->GetName() : "nullptr"));
    }
    autoYRanges[canvas->GetName()] = opts;
  }

  // ---------------------------------------------------------------------------
  // 2. Layout Factory (Ratio pads, Grids, Margins)
  // ---------------------------------------------------------------------------

  // Creates a HEP-standard 2-pad ratio canvas (top: spectrum/fit, bottom: ratio/pull).
  // Pads are joined without gap (top bottom-margin = bottom top-margin = 0): the ratio reads as the continuation of
  // the plot above, on its X axis. Whoever draws on them calls HideLabelAtJoint for each pad, once its range is set.
  RatioCanvas CreateRatioCanvas(const std::string& name, const std::string& title = "",
                                int width = 800, int height = 800,
                                double splitRatio = 0.30)
  {
    return CreateRatioCanvas(name, title, std::vector<std::string>{}, width, height, splitRatio);
  }

  // Creates a HEP-standard 2-pad ratio canvas with an associated target directory path.
  RatioCanvas CreateRatioCanvas(const std::string& name, const std::string& title,
                                const std::vector<std::string>& targetPath,
                                int width = 800, int height = 800,
                                double splitRatio = 0.30)
  {
    if (splitRatio <= 0.0 || splitRatio >= 1.0) {
      throw std::runtime_error("[FATAL] CanvasManager: splitRatio must be between 0.0 and 1.0");
    }

    CleanGlobalCollision(name);
    const std::string cTitle = title.empty() ? name : title;
    auto c = std::make_unique<TCanvas>(name.c_str(), cTitle.c_str(), width, height);
    c->cd();

    // Top Pad (Distribution / Fit / Numerator & Denominator)
    TPad* topPad = new TPad(std::format("{}_top", name).c_str(), "top", 0.0, splitRatio, 1.0, 1.0);
    SetPadMargins(topPad, {.left = 0.14, .right = 0.05, .top = 0.08, .bottom = 0.0}); // Seamless junction with bottom pad
    topPad->Draw();

    // Bottom Pad (Ratio / Residuals / Pulls)
    TPad* bottomPad = new TPad(std::format("{}_bottom", name).c_str(), "bottom", 0.0, 0.0, 1.0, splitRatio);
    // Seamless junction with the top pad; ample space below for the X axis labels and title.
    SetPadMargins(bottomPad, {.left = 0.14, .right = 0.05, .top = 0.0, .bottom = 0.35});
    bottomPad->Draw();

    // In ROOT fractional coordinates, text on the smaller bottom pad appears
    // shrunken unless multiplied by the height ratio:
    double fontScale = (1.0 - splitRatio) / splitRatio;

    if (!targetPath.empty()) {
      canvasPaths[name] = targetPath;
    }
    TCanvas* raw = RecordCanvas(std::move(c));
    return RatioCanvas{raw, topPad, bottomPad, fontScale};
  }

  // On a pad joined to another at its lower edge ('upper' false: the top pad of a ratio canvas) or at its upper one
  // (the bottom pad), the Y label that falls on the joint is not drawn: the joint would cut it and it would run into
  // the other pad. On the joint means within half a label's height of it, measured on this pad; where the labels fall
  // is what THLimitsFinder::Optimize gives for the axis's primary divisions over [lo, hi], the pad's Y range, as the
  // painter draws them. Linear axes only: the caller skips a logarithmic one.
  static void HideLabelAtJoint(const TPad* pad, TAxis* axis, double lo, double hi, bool upper)
  {
    const double padPx = pad->GetWh() * pad->GetHNDC();
    const double plotPx = padPx * (1.0 - pad->GetTopMargin() - pad->GetBottomMargin());
    // A size in pixels with a font of precision 3, otherwise a fraction of the pad's smaller side.
    const double labelPx = axis->GetLabelFont() % 10 == 3 ? axis->GetLabelSize()
                                                          : axis->GetLabelSize() * std::min(padPx, pad->GetWw() * pad->GetWNDC());
    double first = 0., last = 0., width = 0.;
    int n = 0;
    THLimitsFinder::Optimize(lo, hi, axis->GetNdivisions() % 100, first, last, n, width);
    if (std::abs(upper ? hi - last : first - lo) < 0.5 * labelPx / plotPx * (hi - lo))
      axis->ChangeLabel(upper ? -1 : 1, -1, 0);
  }

  // Creates a canvas divided into nCols x nRows subpads with uniform margins
  TCanvas* CreateGridCanvas(const std::string& name, const std::string& title,
                            int nCols, int nRows,
                            int width = 1200, int height = 900,
                            const PadMargins& margins = PadMargins{0.12, 0.04, 0.06, 0.10})
  {
    return CreateGridCanvas(name, title, std::vector<std::string>{}, nCols, nRows, width, height, margins);
  }

  // Creates a grid canvas with an associated target directory path.
  TCanvas* CreateGridCanvas(const std::string& name, const std::string& title,
                            const std::vector<std::string>& targetPath,
                            int nCols, int nRows,
                            int width = 1200, int height = 900,
                            const PadMargins& margins = PadMargins{0.12, 0.04, 0.06, 0.10})
  {
    if (nCols <= 0 || nRows <= 0) {
      throw std::runtime_error("[FATAL] CanvasManager: nCols and nRows must be positive");
    }
    CleanGlobalCollision(name);
    const std::string cTitle = title.empty() ? name : title;
    auto c = std::make_unique<TCanvas>(name.c_str(), cTitle.c_str(), width, height);
    c->Divide(nCols, nRows, 0.001, 0.001);

    for (int i = 1; i <= nCols * nRows; ++i) {
      if (TPad* p = static_cast<TPad*>(c->GetPad(i))) {
        SetPadMargins(p, margins);
      }
    }

    if (!targetPath.empty()) {
      canvasPaths[name] = targetPath;
    }
    return RecordCanvas(std::move(c));
  }

  // 'nPads' pads in a row with no gap between them: the first pad carries the left margin and the last the right one,
  // each widened by it, so that the plotting areas are equal. The caller draws the Y axis on the first pad only, and
  // sizes the text in pixels (fonts of precision 3, such as 43): a size given as a fraction of the pad would come out
  // larger on the wider end pads.
  JoinedPads CreateJoinedPads(const std::string& name, const std::string& title, int nPads, int width = 1500, int height = 600,
                              const PadMargins& margins = PadMargins{.left = 0.10, .right = 0.02, .top = 0.06, .bottom = 0.14})
  {
    if (nPads <= 0)
      throw std::runtime_error("[FATAL] CanvasManager: CreateJoinedPads needs at least one pad.");
    CleanGlobalCollision(name);
    auto c = std::make_unique<TCanvas>(name.c_str(), (title.empty() ? name : title).c_str(), width, height);
    c->cd();
    const double plot = (1.0 - margins.left - margins.right) / nPads;
    JoinedPads joined;
    double x = 0.0;
    for (int i = 0; i < nPads; ++i) {
      const double left = i == 0 ? margins.left : 0.0;
      const double right = i == nPads - 1 ? margins.right : 0.0;
      const double w = plot + left + right;
      TPad* pad = new TPad(std::format("{}_pad{}", name, i).c_str(), "", x, 0.0, x + w, 1.0);
      SetPadMargins(pad, {.left = left / w, .right = right / w, .top = margins.top, .bottom = margins.bottom});
      pad->Draw();
      joined.pads.push_back(pad);
      x += w;
    }
    joined.canvas = RecordCanvas(std::move(c));
    return joined;
  }

  static void SetPadMargins(TPad* pad, const PadMargins& margins)
  {
    if (!pad)
      return;
    pad->SetLeftMargin(margins.left);
    pad->SetRightMargin(margins.right);
    pad->SetTopMargin(margins.top);
    pad->SetBottomMargin(margins.bottom);
  }

  static void SetLog(TPad* pad, bool logX = false, bool logY = false, bool logZ = false)
  {
    if (!pad)
      return;
    pad->SetLogx(logX ? 1 : 0);
    pad->SetLogy(logY ? 1 : 0);
    pad->SetLogz(logZ ? 1 : 0);
  }

  static void SetGrid(TPad* pad, bool gridX = true, bool gridY = true)
  {
    if (!pad)
      return;
    pad->SetGridx(gridX ? 1 : 0);
    pad->SetGridy(gridY ? 1 : 0);
  }

  // Hides X axis title and tick labels on the top pad so they do not collide with the ratio pad below
  template <typename T>
  static void FormatTopPadAxes(T* plot, double titleSize = 0.045, double labelSize = 0.040, double titleOffset = 1.25)
  {
    if (!plot)
      return;
    plot->GetXaxis()->SetLabelSize(0.0);
    plot->GetXaxis()->SetTitleSize(0.0);
    plot->GetYaxis()->SetTitleSize(titleSize);
    plot->GetYaxis()->SetLabelSize(labelSize);
    plot->GetYaxis()->SetTitleOffset(titleOffset);
  }

  // Formats ratio histogram or frame in the bottom pad with adjusted font scaling and tick divisions
  template <typename T>
  static void FormatBottomPadAxes(T* plot, const std::string& yTitle = "Ratio",
                                  double yMin = 0.5, double yMax = 1.5,
                                  double fontScale = 2.33, double baseTextSize = 0.045,
                                  int nDivisions = 505)
  {
    if (!plot)
      return;
    plot->SetMinimum(yMin);
    plot->SetMaximum(yMax);
    plot->GetYaxis()->SetTitle(yTitle.c_str());
    plot->GetYaxis()->SetNdivisions(nDivisions);

    plot->GetXaxis()->SetTitleSize(baseTextSize * fontScale);
    plot->GetXaxis()->SetLabelSize(baseTextSize * fontScale);
    plot->GetXaxis()->SetTitleOffset(0.9);

    plot->GetYaxis()->SetTitleSize(baseTextSize * fontScale);
    plot->GetYaxis()->SetLabelSize(baseTextSize * fontScale);
    plot->GetYaxis()->SetTitleOffset(1.0 / fontScale);
  }

  // Draws a horizontal line (e.g. unity line y = 1.0 or zero reference y = 0.0) on a pad
  static TLine* DrawHorizontalLine(TPad* pad, double xMin, double xMax, double yVal = 1.0,
                                   int style = kDashed, int color = kGray + 2, int width = 2)
  {
    if (!pad)
      return nullptr;
    pad->cd();
    TLine* line = new TLine(xMin, yVal, xMax, yVal);
    line->SetBit(kCanDelete);
    line->SetLineStyle(style);
    line->SetLineColor(color);
    line->SetLineWidth(width);
    line->Draw("SAME");
    return line;
  }

  // Draws a pair of horizontal boundary lines for a range [yLow, yHigh] (e.g. +/- 2 sigma bands)
  static void DrawHorizontalRange(TPad* pad, double xMin, double xMax, double yLow, double yHigh,
                                  int style = kDashed, int color = kBlack, int width = 2)
  {
    DrawHorizontalLine(pad, xMin, xMax, yLow, style, color, width);
    DrawHorizontalLine(pad, xMin, xMax, yHigh, style, color, width);
  }

  // Draws a vertical reference line on a pad with managed primitive lifetime (SetBit(kCanDelete))
  static TLine* DrawVerticalLine(TPad* pad, double xVal, double yMin, double yMax,
                                 int style = kDashed, int color = kBlack, int width = 2)
  {
    if (!pad)
      return nullptr;
    pad->cd();
    TLine* line = new TLine(xVal, yMin, xVal, yMax);
    line->SetBit(kCanDelete);
    line->SetLineStyle(style);
    line->SetLineColor(color);
    line->SetLineWidth(width);
    line->Draw("SAME");
    return line;
  }

  // Draws a pair of vertical boundary lines for a range [xLow, xHigh]
  static void DrawVerticalRange(TPad* pad, double xLow, double xHigh, double yMin, double yMax,
                                int style = kDashed, int color = kBlack, int width = 2)
  {
    DrawVerticalLine(pad, xLow, yMin, yMax, style, color, width);
    DrawVerticalLine(pad, xHigh, yMin, yMax, style, color, width);
  }

  // ---------------------------------------------------------------------------
  // Statistics Box Management (TPaveStats)
  // ---------------------------------------------------------------------------

  // Sets ROOT's global histogram statistics display (TPaveStats).
  // In CanvasManager, stats are disabled by default (optStat = 0).
  static void SetOptStat(bool enable = false, int optStat = 1111)
  {
    if (gStyle) {
      gStyle->SetOptStat(enable ? optStat : 0);
    }
  }

  // Toggles the statistics box for a specific histogram
  static void SetStats(TH1* h, bool enable = false)
  {
    if (h) {
      h->SetStats(enable);
    }
  }

  // Removes an already drawn stats box ("stats" primitive) from a pad
  static void RemoveStats(TPad* pad)
  {
    if (!pad)
      return;
    if (TObject* stats = pad->FindObject("stats")) {
      pad->GetListOfPrimitives()->Remove(stats);
      delete stats;
      pad->Modified();
    }
  }

  // ---------------------------------------------------------------------------
  // Multi-Histogram Automatic Y-Axis Range Determination
  // ---------------------------------------------------------------------------

  // Computes the global minimum and maximum across a collection of 1D histograms,
  // taking into account error bars, non-empty bins, linear vs log scale, and headroom.
  // Multi-dimensional histograms (TH2, TH3) are skipped because their Y-axis represents
  // a phase-space coordinate rather than bin content.
  static std::pair<double, double> ComputeGlobalYRange(std::span<TH1* const> hists,
                                                       const YRangeOptions& opts = YRangeOptions{})
  {
    double globalMin = std::numeric_limits<double>::infinity();
    double globalMax = -std::numeric_limits<double>::infinity();
    double posMin = std::numeric_limits<double>::infinity();
    bool foundAny = false;

    for (const auto* h : hists) {
      if (!h || h->GetDimension() != 1)
        continue;

      const int nBins = h->GetNbinsX();
      for (int bin = 1; bin <= nBins; ++bin) {
        const double c = h->GetBinContent(bin);
        const double e = opts.includeErrors ? h->GetBinError(bin) : 0.0;

        // Skip completely unpopulated bins
        if (c == 0.0 && e == 0.0)
          continue;

        const double valLow = c - e;
        const double valHigh = c + e;

        if (valLow < globalMin)
          globalMin = valLow;
        if (valHigh > globalMax)
          globalMax = valHigh;

        if (c > 0.0 && c < posMin)
          posMin = c;
        if (valLow > 0.0 && valLow < posMin)
          posMin = valLow;

        foundAny = true;
      }
    }

    if (!foundAny) {
      return opts.isLogY ? std::pair<double, double>{0.1, 1.0} : std::pair<double, double>{0.0, 1.0};
    }

    if (opts.isLogY) {
      if (posMin == std::numeric_limits<double>::infinity() || posMin <= 0.0) {
        posMin = 1e-4;
      }
      if (globalMax <= 0.0) {
        globalMax = 1.0;
      }
      // The margins as fractions of the decades the data span, as they are of the span in linear scale: a fixed factor
      // (5 above, 0.5 below, until 24 October 2026) left the peak of a pi TPC purity fit, spanning seven decades, under
      // the label. At least one decade, so that a single value or a flat set still gets room.
      const double decades = std::max(globalMax / posMin, 10.0);
      double yMin = posMin / std::pow(decades, opts.bottomMargin);
      double yMax = globalMax * std::pow(decades, opts.topMargin);
      if (yMin <= 0.0)
        yMin = 1e-4;
      if (yMax <= yMin)
        yMax = yMin * 10.0;
      return {yMin, yMax};
    }

    // Linear scale calculation
    double yMin = globalMin;
    double yMax = globalMax;

    if (yMin == yMax) {
      const double delta = (yMax != 0.0) ? std::abs(yMax) * 0.2 : 1.0;
      yMin -= delta;
      yMax += delta;
    } else {
      const double span = yMax - yMin;
      yMax += opts.topMargin * span;
      if (opts.zeroBaseline && yMin >= 0.0) {
        yMin = 0.0;
      } else {
        yMin -= opts.bottomMargin * span;
      }
    }

    return {yMin, yMax};
  }

  // Adjusts the Y-axis range for a collection of 1D histograms based on their global min and max.
  // Accepts any contiguous container (std::vector, std::array, std::span) via std::span<TH1* const>.
  static void AdjustYRange(std::span<TH1* const> hists,
                           const YRangeOptions& opts = YRangeOptions{})
  {
    auto [yMin, yMax] = ComputeGlobalYRange(hists, opts);
    for (auto* h : hists) {
      if (h && h->GetDimension() == 1) {
        h->GetYaxis()->SetRangeUser(yMin, yMax);
      }
    }
  }

  // Overload for initializer_list: CanvasManager::AdjustYRange({h1, h2, h3})
  static void AdjustYRange(std::initializer_list<TH1*> hists,
                           const YRangeOptions& opts = YRangeOptions{})
  {
    AdjustYRange(std::span<TH1* const>(hists.begin(), hists.size()), opts);
  }

  // Inspects all 1D histograms currently drawn on pad, computes their global Y-range,
  // and applies it to all of them. Automatically detects log scale from pad->GetLogy().
  static void AdjustPadYRange(TPad* pad, const YRangeOptions& opts = YRangeOptions{})
  {
    if (!pad)
      return;
    std::vector<TH1*> hists;
    TIter next(pad->GetListOfPrimitives());
    TObject* obj = nullptr;
    while ((obj = next())) {
      if (obj->InheritsFrom(TH1::Class())) {
        auto* h = static_cast<TH1*>(obj);
        if (h->GetDimension() == 1) {
          hists.push_back(h);
        }
      }
    }
    YRangeOptions effectiveOpts = opts;
    if (pad->GetLogy() != 0) {
      effectiveOpts.isLogY = true;
    }
    AdjustYRange(hists, effectiveOpts);
    pad->Modified();
    pad->Update();
  }

  // The static AdjustYRange / AdjustPadYRange above can also be called on an instance;
  // an instance overload with the same signature is not allowed (and would recurse).
  void AdjustCanvasYRange(const std::string& canvasName,
                         const YRangeOptions& opts = YRangeOptions{}) const
  {
    TCanvas* c = RequireCanvas(canvasName);
    AdjustPadYRange(c, opts);
  }

  // ---------------------------------------------------------------------------
  // 3. ALICE Visual Standards & Legends
  // ---------------------------------------------------------------------------

  // Draws standard ALICE text header:
  //   ALICE <status>
  //   <collisionSystem>
  //
  // On the pad passed, like the other Draw* helpers here, and not on gPad: which
  // pad is current after a drawing call is an accident of that call, and on a
  // ratio canvas the wrong guess puts the label on the pulls.
  // The collision system is not in the files, so it is never assumed: none unless the caller gives it.
  static void DrawAliceLabel(TPad* pad, double x = 0.18, double y = 0.84, const std::string& status = "Work in progress",
                             const std::string& collisionSystem = "", double textSize = 0.045)
  {
    if (!pad)
      return;
    pad->cd();
    TLatex latex;
    latex.SetNDC();
    latex.SetTextFont(42);
    latex.SetTextSize(textSize);

    latex.DrawLatex(x, y, AliceLabelText(status).c_str());

    if (!collisionSystem.empty()) {
      latex.DrawLatex(x, y - textSize * 1.3, collisionSystem.c_str());
    }
  }

  // The first line of the ALICE label: "ALICE" in bold and the status after it.
  static std::string AliceLabelText(const std::string& status)
  {
    return status.empty() ? "#bf{ALICE}" : std::format("#bf{{ALICE}} {}", status);
  }

  // Creates a transparent borderless legend adhering to ALICE font conventions
  static TLegend* CreateLegend(double x1 = 0.65, double y1 = 0.65, double x2 = 0.88, double y2 = 0.88,
                               int nColumns = 1, double textSize = 0.04)
  {
    TLegend* leg = new TLegend(x1, y1, x2, y2);
    leg->SetBit(kCanDelete);
    leg->SetBorderSize(0);
    leg->SetFillStyle(0);
    leg->SetTextFont(42);
    leg->SetTextSize(textSize);
    leg->SetNColumns(nColumns);
    return leg;
  }

  // The colours of the classes of a binning (one curve per multiplicity class: spectra, purities, maps) and of the
  // variants of one quantity (the |dy| limits of a trend). The listed ones are the framework's colours; past them a
  // colour is generated, spread around the hue circle, so that two classes never share one (the list used to repeat
  // from the eleventh class on). No class is the union of the classes, drawn next to them in none of their colours.
  static int ClassColor(std::optional<int> multBin) { return multBin ? PaletteColor(kClassColors, *multBin) : UnionColor(); }
  static int UnionColor() { return kBlack; }
  static int VariantColor(int index) { return PaletteColor(kVariantColors, index); }
  // The draw option of one of several curves on a canvas (the classes of a binning, the variants of a quantity): the
  // first sets the axes, the others, and the union of the classes (none), are drawn on them.
  static const char* DrawOption(std::optional<int> index) { return index == 0 ? "" : "SAME"; }

  // Draws a styled copy of 'h' on the current pad and returns it (for a legend). The style goes on the copy only: the
  // histogram itself is data, often written, and carries no presentation.
  static TH1* DrawStyledCopy(const TH1* h, const char* option, int color, int markerStyle = 20)
  {
    TH1* copy = h->DrawCopy(option);
    SetHistogramStyle(copy, color, markerStyle);
    return copy;
  }

  // The size of a marker when none is given.
  static constexpr double kMarkerSize = 1.5;

  // Applies HEP/ALICE standard visual styling to 1D histograms
  static void SetHistogramStyle(TH1* h, int color, int markerStyle = 20,
                                double markerSize = kMarkerSize, int lineWidth = 2,
                                int fillStyle = 3001)
  {
    if (!h)
      return;
    h->SetMarkerStyle(markerStyle);
    h->SetMarkerColor(color);
    h->SetMarkerSize(markerSize);
    h->SetLineColor(color);
    h->SetLineWidth(lineWidth);
    h->SetFillStyle(fillStyle);
    h->SetFillColor(color);
    h->GetYaxis()->SetTitleSize(0.045);
    h->GetYaxis()->SetTitleOffset(1.0);
    h->GetYaxis()->SetLabelSize(0.045);
  }

  // ---------------------------------------------------------------------------
  // 4. IO & Export Integration
  // ---------------------------------------------------------------------------

  // Writes a managed canvas by name to its registered path below baseDir (baseDir itself if none)
  void WriteCanvas(const std::string& name, TDirectory* baseDir) const
  {
    TCanvas* c = RequireCanvas(name);
    ApplyAutoYRange(name);
    WriteCanvas(c, baseDir, GetCanvasPath(name));
  }

  // Writes a managed canvas (to its registered path, or to baseDir), then destroys it.
  // For canvases drawn once per cell and never read back, such as the fits: kept
  // registered until a WriteAll, every one of them would stay in memory - and in
  // gROOT's global canvas list - for the whole task. WriteAll is for the other kind,
  // the summary canvases that accumulate over a loop and are complete only at the end.
  void WriteAndDestroy(const std::string& name, TDirectory* baseDir)
  {
    WriteCanvas(name, baseDir);
    DestroyCanvas(name);
  }

  // Writes all managed canvases, using each canvas's registered targetPath (or baseDir if none)
  void WriteAll(TDirectory* baseDir) const
  {
    for (const auto& name : canvasOrder) {
      if (auto it = canvases.find(name); it != canvases.end() && it->second) {
        ApplyAutoYRange(name);
        WriteCanvas(it->second.get(), baseDir, GetCanvasPath(name));
      }
    }
  }

  // Saves a single canvas to disk (e.g. .pdf, .png, .svg), creating parent directories if needed
  static void ExportCanvas(TCanvas* canvas, const std::string& filePath)
  {
    if (!canvas)
      return;
    std::filesystem::path p(filePath);
    if (p.has_parent_path())
      RootIO::CreateDirectoriesOrThrow(p.parent_path(), "CanvasManager");
    canvas->SaveAs(filePath.c_str());
  }

  void ExportCanvas(const std::string& name, const std::string& filePath) const
  {
    TCanvas* c = RequireCanvas(name);
    ApplyAutoYRange(name);
    ExportCanvas(c, filePath);
  }

  // Exports all managed canvases to individual image/PDF files in outputDir
  void ExportAll(const std::string& outputDir, const std::string& extension = "pdf") const
  {
    RootIO::CreateDirectoriesOrThrow(outputDir, "CanvasManager");
    for (const auto& [name, c] : canvases) {
      if (c) {
        ApplyAutoYRange(name);
        std::string path = (std::filesystem::path(outputDir) / std::format("{}.{}", name, extension)).string();
        c->SaveAs(path.c_str());
      }
    }
  }

  // Exports a sequence of canvases into a single multi-page PDF document
  static void ExportMultiPagePdf(const std::string& pdfPath, const std::vector<TCanvas*>& canvasList)
  {
    std::vector<TCanvas*> valid;
    for (auto* c : canvasList) {
      if (c)
        valid.push_back(c);
    }
    if (valid.empty())
      return;

    std::filesystem::path p(pdfPath);
    if (p.has_parent_path())
      RootIO::CreateDirectoriesOrThrow(p.parent_path(), "CanvasManager");

    if (valid.size() == 1) {
      valid.front()->Print(pdfPath.c_str());
      return;
    }

    // ROOT syntax for multi-page PDF generation:
    // first page with '[' begins document, last page with ']' closes it.
    valid.front()->Print(std::format("{}[", pdfPath).c_str());
    for (auto* c : valid) {
      c->Print(pdfPath.c_str());
    }
    valid.back()->Print(std::format("{}]", pdfPath).c_str());
  }

  // Exports managed canvases (either specified subset or all in insertion order) to a multi-page PDF
  void ExportMultiPagePdf(const std::string& pdfPath, const std::vector<std::string>& canvasNames = {}) const
  {
    std::vector<TCanvas*> list;
    if (canvasNames.empty()) {
      for (const auto& name : canvasOrder) {
        if (auto it = canvases.find(name); it != canvases.end() && it->second) {
          ApplyAutoYRange(name);
          list.push_back(it->second.get());
        }
      }
    } else {
      for (const auto& name : canvasNames) {
        list.push_back(RequireCanvas(name));
        ApplyAutoYRange(name);
      }
    }
    ExportMultiPagePdf(pdfPath, list);
  }

  // Scans a TFile or sub-directory and exports all stored TCanvas objects into a single multi-page PDF
  static void ExportFileCanvasesToPdf(TFile* file, const std::string& pdfPath, const std::string& subDir = "")
  {
    if (!file || file->IsZombie())
      throw std::runtime_error("[FATAL] CanvasManager: File is null or zombie");

    TDirectory* targetDir = file;
    if (!subDir.empty()) {
      targetDir = file->GetDirectory(subDir.c_str());
      if (!targetDir) {
        throw std::runtime_error(std::format("[FATAL] CanvasManager: Directory '{}' not found in file '{}'",
                                             subDir, file->GetName()));
      }
    }

    std::vector<std::unique_ptr<TCanvas>> loadedCanvases;
    std::vector<TCanvas*> canvasPtrs;

    TIter next(targetDir->GetListOfKeys());
    TKey* key = nullptr;
    while ((key = static_cast<TKey*>(next()))) {
      TClass* cl = gROOT->GetClass(key->GetClassName());
      if (cl && cl->InheritsFrom("TCanvas")) {
        if (TCanvas* c = dynamic_cast<TCanvas*>(key->ReadObj())) {
          loadedCanvases.emplace_back(c);
          canvasPtrs.push_back(c);
        }
      }
    }

    if (canvasPtrs.empty()) {
      Logger::Warn("CanvasManager: No canvases found in '{}'", targetDir->GetName());
      return;
    }

    ExportMultiPagePdf(pdfPath, canvasPtrs);
  }

 private:
  static constexpr int kClassColors[] = {634, 628, 807, 797, kOrange - 4, 815, 418, 429, 867, 856};
  static constexpr int kVariantColors[] = {kRed, kBlue, kGreen + 2};

  static int PaletteColor(std::span<const int> listed, int index)
  {
    if (index >= 0 && index < std::ssize(listed))
      return listed[index];
    float r = 0, g = 0, b = 0;
    TColor::HLS2RGB(static_cast<float>(std::fmod(137.508 * index, 360.0)), 0.45f, 0.75f, r, g, b);
    return TColor::GetColor(r, g, b);
  }

  // Writes a canvas into baseDir/pathNodes; baseDir itself for an empty path. Private: its callers hold the
  // canvas (RequireCanvas, the managed map), so it is never null here.
  static void WriteCanvas(TCanvas* canvas, TDirectory* baseDir, const std::vector<std::string>& pathNodes)
  {
    RootIO::MakePath(baseDir, pathNodes)->cd();
    canvas->Write(nullptr, TObject::kOverwrite);
  }

  std::map<std::string, std::unique_ptr<TCanvas>> canvases;
  std::vector<std::string> canvasOrder;
  std::map<std::string, std::vector<std::string>> canvasPaths;
  std::map<std::string, YRangeOptions> autoYRanges; // see SetAutoYRange

  // Idempotent: the range is computed from the bin contents, never from a previous
  // minimum or maximum, so a canvas written and then exported is adjusted to the same
  // range twice.
  void ApplyAutoYRange(const std::string& name) const
  {
    if (auto it = autoYRanges.find(name); it != autoYRanges.end())
      AdjustCanvasYRange(name, it->second);
  }

  // Protects against ROOT's global canvas list collisions (see CLAUDE.md).
  // If the canvas is already owned by this manager, it is safely destroyed and replaced.
  // If an external canvas with the same name exists in gROOT, throws an error to prevent
  // double-free corruption and memory collisions.
  void CleanGlobalCollision(const std::string& name)
  {
    auto it = canvases.find(name);
    if (it != canvases.end()) {
      it->second.reset(); // Destroys canvas and automatically unregisters from gROOT
    } else if (gROOT && gROOT->GetListOfCanvases()->FindObject(name.c_str())) {
      throw std::runtime_error(std::format(
        "[FATAL] CanvasManager: A TCanvas named '{}' already exists in gROOT but is not owned "
        "by this manager. Canvas names must be unique to prevent collisions and memory corruption.",
        name));
    }
  }

  TCanvas* RecordCanvas(std::unique_ptr<TCanvas> canvas)
  {
    if (!canvas)
      return nullptr;
    const std::string name = canvas->GetName();
    TCanvas* raw = canvas.get();
    if (std::ranges::find(canvasOrder, name) == canvasOrder.end()) {
      canvasOrder.push_back(name);
    }
    canvases[name] = std::move(canvas);
    return raw;
  }
};
