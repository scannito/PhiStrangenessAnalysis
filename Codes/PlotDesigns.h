#pragma once

#include "BinningUtils.h"
#include "CanvasManager.h"
#include "Logger.h"
#include "PlotSeries.h"

#include "TCanvas.h"
#include "TH1.h"
#include "TLatex.h"
#include "TLegend.h"
#include "TPad.h"

#include <algorithm>
#include <cstddef>
#include <format>
#include <limits>
#include <map>
#include <optional>
#include <ranges>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// The recurring designs of a plot, each one function over series PlotSeries found and checked (DESIGN_HISTORY, "Plots:
// deterministic components, composed"). A design decides the layout; what is drawn comes in as series, and how it looks
// comes in as parameters with a default, which are the only things a composition sets. Each returns what it drew, the
// series it computed included, for Save and Table.
namespace PlotDesigns
{

// A box in the pad's NDC, and its columns: a legend's place.
struct Corners {
  double x1, y1, x2, y2;
  int columns{1};
};

// What every design draws the same way: the text in pixels (fonts of precision 3, so that it keeps its size across
// pads of different widths), the draw option, the legend, the ALICE label when one is asked for.
struct Frame {
  int width{800};
  int height{600};
  int font{43};
  int textPx{22};
  std::string drawOption{"E1"};
  Corners legend{0.55, 0.62, 0.92, 0.90}; // on every panel that has one
  // The status and the system together, or no label: the collision system is not in the files.
  std::optional<std::pair<std::string, std::string>> alice;
};

// One pad's worth: the series and how its axes read. Empty titles are the first series' own.
struct Panel {
  std::vector<PlotSeries::Series> series;
  std::string title; // written in the pad's top left corner
  std::string xTitle;
  std::string yTitle;
  std::optional<std::pair<double, double>> yRange; // otherwise the series' own, by the two below
  bool zeroBaseline{true};                         // the automatic range starts at 0 (linear scale, positive data)
  double headroom{0.35};                           // room above the data, as a fraction of their span, for the text
  bool logY{false};
  bool legend{true};              // the legend AutoLabels writes, one entry per series
  std::string legendHeader;       // the legend's header, in place of what AutoLabels finds the series share
  std::vector<std::string> notes; // lines of text under the title
};

// The values of 'fact' among the series, distinct, in the order the series bring them: what a look by fact numbers
// and a key lists. A series without the fact stops ('what' names the caller): its look, or its entry, would say
// nothing.
inline std::vector<std::string> FactValues(const std::ranges::input_range auto& series, PlotSeries::Fact fact, std::string_view what)
{
  std::vector<std::string> values;
  for (const PlotSeries::Series& s : series) {
    const std::optional<std::string>& value = s.facts.*fact;
    if (!value)
      throw std::runtime_error(std::format("[FATAL] PlotDesigns::{}: '{}' has no value for the fact it is taken from.", what, s.origins.front().path));
    if (std::ranges::find(values, *value) == values.end())
      values.push_back(*value);
  }
  return values;
}

// Looks from facts: series that share the value of a fact share the attribute (ColourBy, ShapeBy, FillBy), what a Key
// then explains, so that the legend and the look agree by construction. Each keeps what the others set (the shape its
// filling, the filling its shape), so the order does not matter; a look a series was given by hand is not overwritten,
// it stops. They take any range of series, so that the series of several panels can be one (a view joining them).
//
// How it works. FactValues lists the distinct values of a fact, in the order the series bring them; ValueIndices gives
// each series the position of its value in that list, and stops when there are more values than the look can say (2
// for FillBy, filled and open; the 7 shapes of kShapes for ShapeBy; for ColourBy the colours of the palette given, no
// limit without one). The position picks the attribute, so series with the same value get the same one. With four
// spectra:
//
//   std::vector<Series> s{Spectrum(file, "K0S", 0.5, {20, 30}),     // s[0]
//                         Spectrum(file, "Xi", 0.5, {20, 30}),      // s[1]
//                         Spectrum(file, "K0S", 0.5, {30, 40}),     // s[2]
//                         Spectrum(file, "Omega", 0.5, {30, 40})};  // s[3]
//
//   FactValues(s, &Facts::species, ...)       {"K0S", "Xi", "Omega"}   (K0S once, where it first appears)
//   ValueIndices(s, &Facts::species, ...)     {0, 1, 0, 2}
//   ColourBy(s, &Facts::species)              s[0] and s[2] VariantColor(0), s[1] VariantColor(1), s[3] VariantColor(2)
//
//   FactValues(s, &Facts::mult, ...)          {"20-30%", "30-40%"}
//   ValueIndices(s, &Facts::mult, ...)        {0, 0, 1, 1}
//   ShapeBy(s, &Facts::mult)                  s[0], s[1] circles; s[2], s[3] squares (colours kept)
//
//   FillBy(s, &Facts::species)                stops: 3 values (K0S, Xi, Omega), 2 at most
//   ColourBy(s, &Facts::binning)              stops: a spectrum has no binning fact, a look by it would say nothing
//
// The series are read more than once (the values, the positions, the looks), hence a forward range.
namespace Detail
{
// The index of each series' value of 'fact', in the order of the series, checked against how many values the look can
// say.
inline std::vector<std::size_t> ValueIndices(const std::ranges::forward_range auto& series, PlotSeries::Fact fact, std::string_view what,
                                             std::size_t maxValues)
{
  const std::vector<std::string> values = FactValues(series, fact, what);
  if (values.size() > maxValues)
    throw std::runtime_error(std::format("[FATAL] PlotDesigns::{}: {} values ({}), {} at most.", what, values.size(), Logger::Join(values, ", "), maxValues));
  std::vector<std::size_t> indices;
  for (const PlotSeries::Series& s : series)
    indices.push_back(static_cast<std::size_t>(std::ranges::find(values, *(s.facts.*fact)) - values.begin()));
  return indices;
}

using PlotSeries::kDiamondScale;
using PlotSeries::kDiamondShape;
using PlotSeries::kShapes;

// The shape of kShapes a marker is one of (filled or open); none for a marker outside them.
inline std::optional<PlotSeries::Shape> ShapeOf(int marker)
{
  for (const PlotSeries::Shape& shape : kShapes)
    if (shape.filled == marker || shape.open == marker)
      return shape;
  return std::nullopt;
}

inline void ColourBy(std::ranges::forward_range auto&& series, PlotSeries::Fact fact, const std::vector<int>& palette)
{
  const std::vector<std::size_t> indices =
    ValueIndices(series, fact, "ColourBy", palette.empty() ? std::numeric_limits<std::size_t>::max() : palette.size());
  std::size_t i = 0;
  for (PlotSeries::Series& s : series) {
    const std::size_t index = indices[i++];
    if (s.look.color)
      throw std::runtime_error(std::format(
        "[FATAL] PlotDesigns::ColourBy: the series '{}' already has a colour, given by hand, and ColourBy gives every "
        "series the colour of its value of the fact: leave one of the two out.",
        s.origins.front().path));
    s.look.color = palette.empty() ? CanvasManager::VariantColor(static_cast<int>(index)) : palette[index];
  }
}

inline void ShapeBy(std::ranges::forward_range auto&& series, PlotSeries::Fact fact)
{
  const std::vector<std::size_t> indices = ValueIndices(series, fact, "ShapeBy", std::size(kShapes));
  std::size_t i = 0;
  for (PlotSeries::Series& s : series) {
    const std::size_t index = indices[i++];
    PlotSeries::Look& look = s.look;
    const auto shape = look.marker ? ShapeOf(*look.marker) : std::nullopt;
    if (look.marker && !shape)
      throw std::runtime_error(std::format(
        "[FATAL] PlotDesigns::ShapeBy: the series '{}' already has a marker, given by hand, that is not one of the "
        "shapes (filled or open) ShapeBy gives: leave one of the two out.",
        s.origins.front().path));
    const bool open = shape && *look.marker == shape->open; // the marker given was the open one: kept open
    look.marker = open ? kShapes[index].open : kShapes[index].filled;
    if (index == kDiamondShape)
      look.markerSize = look.markerSize.value_or(CanvasManager::kMarkerSize) * kDiamondScale;
  }
}

inline void FillBy(std::ranges::forward_range auto&& series, PlotSeries::Fact fact)
{
  const std::vector<std::size_t> indices = ValueIndices(series, fact, "FillBy", 2);
  std::size_t i = 0;
  for (PlotSeries::Series& s : series) {
    const std::size_t index = indices[i++];
    PlotSeries::Look& look = s.look;
    const auto shape = ShapeOf(look.marker.value_or(kShapes[0].filled));
    if (!shape)
      throw std::runtime_error(std::format("[FATAL] PlotDesigns::FillBy: the series '{}' already has a marker, given by hand, with no filled and open pair.",
                                           s.origins.front().path));
    look.marker = index == 0 ? shape->filled : shape->open;
  }
}
} // namespace Detail

// Each value of 'fact' in a colour: 'palette' in order (as many as there are values), the variants' colours
// (CanvasManager::VariantColor) without one.
inline void ColourBy(std::vector<PlotSeries::Series>& series, PlotSeries::Fact fact, const std::vector<int>& palette = {})
{
  Detail::ColourBy(series, fact, palette);
}
// Each value of 'fact' in a shape of its own (PlotSeries::kShapes), a diamond drawn larger.
inline void ShapeBy(std::vector<PlotSeries::Series>& series, PlotSeries::Fact fact) { Detail::ShapeBy(series, fact); }
// Two values of 'fact', the first filled and the second open (a circle where no shape was given).
inline void FillBy(std::vector<PlotSeries::Series>& series, PlotSeries::Fact fact) { Detail::FillBy(series, fact); }

// What a design drew: the canvas and every series on it, those it computed included, and where what it drew that is not
// a series was read.
struct Drawn {
  TCanvas* canvas{nullptr};
  std::vector<PlotSeries::Series> series;
  std::vector<PlotSeries::Origin> inputs{};
};

namespace Detail
{
inline void FormatAxes(TH1* h, const Frame& frame, double yTitleOffset)
{
  for (TAxis* axis : {h->GetXaxis(), h->GetYaxis()}) {
    axis->SetLabelFont(frame.font);
    axis->SetLabelSize(frame.textPx);
    axis->SetTitleFont(frame.font);
    axis->SetTitleSize(frame.textPx + 2);
  }
  h->GetXaxis()->SetTitleOffset(1.2);
  h->GetYaxis()->SetTitleOffset(yTitleOffset);
}

inline void WriteText(double x, double y, const std::string& text, const Frame& frame, int align = 13, int extraPx = 0)
{
  TLatex latex;
  latex.SetNDC();
  latex.SetTextFont(frame.font);
  latex.SetTextSize(frame.textPx + extraPx);
  latex.SetTextAlign(align);
  latex.DrawLatex(x, y, text.c_str());
}

inline TLegend* NewLegend(const Corners& where, const Frame& frame)
{
  TLegend* legend = CanvasManager::CreateLegend(where.x1, where.y1, where.x2, where.y2, where.columns);
  legend->SetTextFont(frame.font);
  legend->SetTextSize(frame.textPx);
  return legend;
}

// Rows of a grid holding 'nPads' pads, 'nCols' per row.
inline int Rows(std::size_t nPads, int nCols)
{
  if (nCols <= 0)
    throw std::runtime_error(std::format("[FATAL] PlotDesigns: a grid of {} column(s).", nCols));
  return (static_cast<int>(nPads) + nCols - 1) / nCols;
}

// The panel's header, when it gives one, replaces the one AutoLabels finds.
inline void DrawLegend(TPad* pad, const Panel& panel, const std::vector<TH1*>& drawn, const Frame& frame)
{
  const PlotSeries::LegendText text = PlotSeries::AutoLabels(panel.series);
  pad->cd();
  TLegend* legend = NewLegend(frame.legend, frame);
  if (const std::string& header = panel.legendHeader.empty() ? text.header : panel.legendHeader; !header.empty())
    legend->SetHeader(header.c_str());
  for (std::size_t i = 0; i < drawn.size(); ++i)
    legend->AddEntry(drawn[i], text.labels[i].c_str(), "lp");
  legend->Draw();
}

// A panel on 'pad': the series (PlotSeries::Draw: one warning for what they disagree on, non-finite bins left empty),
// the range, the titles, the legend, then the panel's title, its notes and the ALICE label one line below the other
// from the top left corner.
inline std::vector<TH1*> DrawPanel(TPad* pad, const Panel& panel, const Frame& frame, double yTitleOffset, bool alice)
{
  pad->cd();
  pad->SetLogy(panel.logY);
  pad->SetTicks(1, 1);
  std::vector<TH1*> drawn = PlotSeries::Draw(panel.series, frame.drawOption);
  if (drawn.empty())
    return drawn;
  const auto [low, high] = panel.yRange ? *panel.yRange
                                        : CanvasManager::ComputeGlobalYRange(drawn, {.isLogY = panel.logY, .zeroBaseline = panel.zeroBaseline && !panel.logY, .topMargin = panel.headroom});
  drawn.front()->SetMinimum(low);
  drawn.front()->SetMaximum(high);
  FormatAxes(drawn.front(), frame, yTitleOffset);
  drawn.front()->SetTitle("");
  if (!panel.xTitle.empty())
    drawn.front()->GetXaxis()->SetTitle(panel.xTitle.c_str());
  if (!panel.yTitle.empty())
    drawn.front()->GetYaxis()->SetTitle(panel.yTitle.c_str());
  if (panel.legend)
    DrawLegend(pad, panel, drawn, frame);
  // In pixels, so that pads of different heights space the lines alike; the title a little larger than the text.
  const double x = pad->GetLeftMargin() + 0.04, line = 1.6 * frame.textPx / (pad->GetAbsHNDC() * pad->GetCanvas()->GetWh());
  double y = 1.0 - pad->GetTopMargin() - 0.03;
  if (!panel.title.empty()) {
    WriteText(x, y, panel.title, frame, 13, 2);
    y -= line;
  }
  for (const std::string& note : panel.notes) {
    WriteText(x, y, note, frame);
    y -= line;
  }
  if (alice && frame.alice) {
    WriteText(x, y, CanvasManager::AliceLabelText(frame.alice->first), frame);
    WriteText(x, y - line, frame.alice->second, frame);
  }
  pad->RedrawAxis();
  return drawn;
}

// The series of several panels, in order: what a design drew.
inline std::vector<PlotSeries::Series> AllSeries(const std::vector<Panel>& panels)
{
  std::vector<PlotSeries::Series> all;
  for (const Panel& panel : panels)
    all.insert(all.end(), panel.series.begin(), panel.series.end());
  return all;
}
} // namespace Detail

// -----------------------------------------------------------------------------
// The designs
// -----------------------------------------------------------------------------
// 1. Every series of one panel on one pad.
inline Drawn Overlay(CanvasManager& canvases, const std::string& name, const Panel& panel, const Frame& frame = {})
{
  TCanvas* canvas = canvases.CreateCanvas(name, panel.title, frame.width, frame.height,
                                          CanvasManager::PadMargins{.left = 0.15, .right = 0.04, .top = 0.06, .bottom = 0.13});
  Detail::DrawPanel(canvas, panel, frame, 1.6, true);
  return {canvas, Detail::AllSeries({panel})};
}

// 2. Panels in a grid, row by row ('nCols' per row): the overlay of the classes of several particles and files.
inline Drawn Grid(CanvasManager& canvases, const std::string& name, const std::vector<Panel>& panels, int nCols, const Frame& frame = {})
{
  TCanvas* canvas = canvases.CreateGridCanvas(name, name, nCols, Detail::Rows(panels.size(), nCols), frame.width, frame.height,
                                              CanvasManager::PadMargins{.left = 0.15, .right = 0.03, .top = 0.06, .bottom = 0.13});
  for (std::size_t i = 0; i < panels.size(); ++i)
    Detail::DrawPanel(static_cast<TPad*>(canvas->GetPad(static_cast<int>(i) + 1)), panels[i], frame, 2.0, i == 0);
  return {canvas, Detail::AllSeries(panels)};
}

namespace Detail
{
// A legend's text as plain text: ROOT's #Delta, the only TLatex the facts write (PlotSeries::DyFact), as the letter.
inline std::string PlainText(std::string text)
{
  for (std::size_t at; (at = text.find("#Delta ")) != std::string::npos;)
    text.replace(at, std::string("#Delta ").size(), "Δ");
  return text;
}

// The columns a text takes: its code points, not its bytes (a Δ is two bytes of UTF-8 and one column).
inline std::size_t Columns(std::string_view text)
{
  return static_cast<std::size_t>(std::ranges::count_if(text, [](char ch) { return (static_cast<unsigned char>(ch) & 0xC0) != 0x80; }));
}
} // namespace Detail

// The series printed bin by bin: the values a plot draws, for a reader who wants the numbers. One column per series
// against one X axis, so the series must share it. The columns are aligned: the interval to the left, the numbers to
// the right.
inline std::string Table(const std::vector<PlotSeries::Series>& series)
{
  if (series.empty())
    return "";
  const TAxis* axis = series.front().hist->GetXaxis();
  for (std::size_t i = 1; i < series.size(); ++i)
    BinningUtils::RequireSameAxis(axis, series[i].hist->GetXaxis(), series.front().origins.front().path, series[i].origins.front().path);
  const PlotSeries::LegendText text = PlotSeries::AutoLabels(series);
  // Each number aligned on its own: the values to the right, then " +- ", the errors to the left.
  auto number = [](double x) { return std::format("{:g}", x); };
  std::vector<std::size_t> valueWidth(series.size(), 0), errorWidth(series.size(), 0);
  for (std::size_t i = 0; i < series.size(); ++i) {
    for (int bin = 1; bin <= axis->GetNbins(); ++bin) {
      valueWidth[i] = std::max(valueWidth[i], number(series[i].hist->GetBinContent(bin)).size());
      errorWidth[i] = std::max(errorWidth[i], number(series[i].hist->GetBinError(bin)).size());
    }
  }
  std::vector<std::vector<std::string>> rows{{"bin", "interval"}};
  for (const std::string& label : text.labels)
    rows.front().push_back(Detail::PlainText(label));
  for (int bin = 1; bin <= axis->GetNbins(); ++bin) {
    std::vector<std::string>& row = rows.emplace_back();
    row.push_back(std::to_string(bin));
    row.push_back(std::format("{}-{}", BinningUtils::FormatEdge(axis->GetBinLowEdge(bin)), BinningUtils::FormatEdge(axis->GetBinUpEdge(bin))));
    for (std::size_t i = 0; i < series.size(); ++i) {
      // Six significant digits: a table to read. The series themselves, at full precision, are in the plot's .root.
      const std::string value = number(series[i].hist->GetBinContent(bin)), error = number(series[i].hist->GetBinError(bin));
      row.push_back(std::format("{}{} +- {}{}", std::string(valueWidth[i] - value.size(), ' '), value, error, std::string(errorWidth[i] - error.size(), ' ')));
    }
  }
  std::vector<std::size_t> widths(rows.front().size(), 0);
  for (const std::vector<std::string>& row : rows) {
    for (std::size_t c = 0; c < row.size(); ++c)
      widths[c] = std::max(widths[c], Detail::Columns(row[c]));
  }
  std::string out = text.header.empty() ? "" : std::format("{}\n", Detail::PlainText(text.header));
  for (const std::vector<std::string>& row : rows) {
    std::string line = std::format("{:>{}}  {:<{}}", row[0], widths[0], row[1], widths[1]); // ASCII: the bin and its interval
    for (std::size_t c = 2; c < row.size(); ++c)
      line += std::format("  |  {}{}", std::string(widths[c] - Detail::Columns(row[c]), ' '), row[c]);
    out += std::format("{}\n", line.substr(0, line.find_last_not_of(' ') + 1));
  }
  return out;
}

// What a design drew, described and kept: PlotSeries::Describe and Save with the series and the inputs it returned.
inline std::string Describe(const Drawn& drawn) { return PlotSeries::Describe(drawn.series, drawn.inputs); }
inline void Save(const Drawn& drawn, const std::string& outBase, const std::string& recipe, const std::map<std::string, std::string>& facts = {})
{
  PlotSeries::Save(drawn.canvas, outBase, drawn.series, drawn.inputs, recipe, facts);
}

} // namespace PlotDesigns
