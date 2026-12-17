#pragma once

#include "BinningUtils.h"
#include "CanvasManager.h"
#include "Logger.h"
#include "PlotSeries.h"

#include "TCanvas.h"
#include "TH1.h"
#include "TLatex.h"
#include "TLegend.h"
#include "TLegendEntry.h"
#include "TPad.h"
#include "TROOT.h"

#include <algorithm>
#include <cstddef>
#include <format>
#include <functional>
#include <iterator>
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

// A legend that says what one attribute of the look means, by one fact of the series (the colour is the |dy|, the
// marker filled or open is extrapolated or measured): one entry per value of the fact. It is derived from the series as
// drawn, so it cannot say what the plot does not show: a value drawn with two colours, or a colour standing for two
// values, stops the plot.
struct Key {
  enum class Shows { Color,
                     Fill };
  PlotSeries::Fact fact;
  Shows shows;
  Corners where;
  // The words of an entry, by the value of the fact (as the series' facts have it), and the order of the entries:
  // those named here first, in this order; the others after, as their value, in the order the series bring them. A
  // value no series has is refused.
  std::vector<std::pair<std::string, std::string>> text;
};

// One pad's worth: the series and how its axes read. Empty titles are the first series' own.
struct Panel {
  std::vector<PlotSeries::Series> series;
  std::string title; // written in the pad's top left corner
  std::string xTitle;
  std::string yTitle;
  std::optional<PlotSeries::Range> yRange; // otherwise the series' own, by the two below
  bool zeroBaseline{true};                 // the automatic range starts at 0 (linear scale, positive data)
  double headroom{0.35};                   // room above the data, as a fraction of their span, for the text
  bool logY{false};
  bool legend{true};              // the legend AutoLabels writes, one entry per series (and the band, when labelled)
  std::string legendHeader;       // the legend's header, in place of what AutoLabels finds the series share
  std::vector<Key> keys;          // legends of the look, each in its own corners
  std::vector<std::string> notes; // lines of text under the title
  // A systematic uncertainty, drawn as a band behind the series; combinable with the first series.
  std::optional<PlotSeries::Series> band;
};

// The ratio pad of CompareWithRatio and WithReference: how the series are divided (the option stated, never guessed:
// "" for independent samples, "B" when the numerator is a subset of the denominator), the pad's Y range (the ratios'
// own when absent), its title, and its horizontal grid, a dotted line at each labelled value.
struct RatioPad {
  std::string divideOption;
  std::optional<PlotSeries::Range> range;
  std::string title{"ratio"};
  bool grid{false};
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
// it stops. Given the panels of a design, the values are numbered over all of them (a view joining their series), so
// one value has one look in every pad, and a key drawn in one pad holds for the others.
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
// A Key then lists FactValues of the same series, so its entries come in the same order as the looks: with
// Key{&Facts::species, Key::Shows::Color, ...} the entries read K0S, Xi, Omega, each drawn as the first series of its
// value is. The series are read more than once (the values, the positions, the looks), hence a forward range.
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
    indices.push_back(static_cast<std::size_t>(std::distance(values.begin(), std::ranges::find(values, *(s.facts.*fact)))));
  return indices;
}

// The shape of kShapes a marker is one of (filled or open); none for a marker outside them.
inline std::optional<PlotSeries::Shape> ShapeOf(int marker)
{
  for (const PlotSeries::Shape& shape : PlotSeries::kShapes)
    if (shape.filled == marker || shape.open == marker)
      return shape;
  return std::nullopt;
}

// Whether a marker is the open one of its pair of kShapes: what ShapeBy keeps and a key of the filling says. A marker
// outside them has no pair to tell it from, and is refused (ShapeBy never asks about one, it has stopped before).
inline bool IsOpenMarker(int style)
{
  const auto shape = ShapeOf(style);
  if (!shape)
    throw std::runtime_error(std::format("[FATAL] PlotDesigns: marker {} has no filled and open pair; a key of the filling cannot use it.", style));
  return style == shape->open;
}

} // namespace Detail

// A range of series that a look can be given to, in place: a vector of them, or the series of several panels joined
// (SeriesOf, a view and not a vector). A concept: a condition on the type, checked when the code is compiled, which
// decides what ColourBy, ShapeBy and FillBy accept.
// - forward_range: it can be gone through more than once; a look reads the series twice, the values of the fact first
//   (ValueIndices), then to set the look.
// - range_reference_t<R> is Series&: what an element of it gives (what 'for (auto&& s : series)' sees) is a series
//   that can be changed, since the look is set on it in place. A const vector, which gives const Series&, is refused at
//   the call ("constraints not satisfied"), not deep in the body where the look is assigned.
template <class R>
concept SeriesRange = std::ranges::forward_range<R> && std::same_as<std::ranges::range_reference_t<R>, PlotSeries::Series&>;

// Each value of 'fact' in a colour: 'palette' in order (as many as there are values), the variants' colours
// (CanvasManager::VariantColor) without one.
inline void ColourBy(SeriesRange auto&& series, PlotSeries::Fact fact, const std::vector<int>& palette = {})
{
  const std::vector<std::size_t> indices =
    Detail::ValueIndices(series, fact, "ColourBy", palette.empty() ? std::numeric_limits<std::size_t>::max() : palette.size());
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

// Each value of 'fact' in a shape of its own (PlotSeries::kShapes), a diamond drawn larger.
inline void ShapeBy(SeriesRange auto&& series, PlotSeries::Fact fact)
{
  const std::vector<std::size_t> indices = Detail::ValueIndices(series, fact, "ShapeBy", std::size(PlotSeries::kShapes));
  std::size_t i = 0;
  for (PlotSeries::Series& s : series) {
    const std::size_t index = indices[i++];
    PlotSeries::Look& look = s.look;
    const auto shape = look.marker ? Detail::ShapeOf(*look.marker) : std::nullopt;
    if (look.marker && !shape)
      throw std::runtime_error(std::format(
        "[FATAL] PlotDesigns::ShapeBy: the series '{}' already has a marker, given by hand, that is not one of the "
        "shapes (filled or open) ShapeBy gives: leave one of the two out.",
        s.origins.front().path));
    const bool open = shape && Detail::IsOpenMarker(*look.marker); // the marker given was the open one: kept open
    look.marker = open ? PlotSeries::kShapes[index].open : PlotSeries::kShapes[index].filled;
    if (index == PlotSeries::kDiamondShape)
      look.markerSize = look.markerSize.value_or(CanvasManager::kMarkerSize) * PlotSeries::kDiamondScale;
  }
}

// Two values of 'fact', the first filled and the second open (a circle where no shape was given).
inline void FillBy(SeriesRange auto&& series, PlotSeries::Fact fact)
{
  const std::vector<std::size_t> indices = Detail::ValueIndices(series, fact, "FillBy", 2);
  std::size_t i = 0;
  for (PlotSeries::Series& s : series) {
    const std::size_t index = indices[i++];
    PlotSeries::Look& look = s.look;
    const auto shape = Detail::ShapeOf(look.marker.value_or(PlotSeries::kShapes[0].filled));
    if (!shape)
      throw std::runtime_error(std::format("[FATAL] PlotDesigns::FillBy: the series '{}' already has a marker, given by hand, with no filled and open pair.",
                                           s.origins.front().path));
    look.marker = index == 0 ? shape->filled : shape->open;
  }
}

// The same over the panels of a design: their series, one after the other, in place.
inline auto SeriesOf(std::vector<Panel>& panels) { return panels | std::views::transform(&Panel::series) | std::views::join; }
inline void ColourBy(std::vector<Panel>& panels, PlotSeries::Fact fact, const std::vector<int>& palette = {}) { ColourBy(SeriesOf(panels), fact, palette); }
inline void ShapeBy(std::vector<Panel>& panels, PlotSeries::Fact fact) { ShapeBy(SeriesOf(panels), fact); }
inline void FillBy(std::vector<Panel>& panels, PlotSeries::Fact fact) { FillBy(SeriesOf(panels), fact); }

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

inline TLatex* WriteText(double x, double y, const std::string& text, const Frame& frame, int align = 13, int extraPx = 0)
{
  TLatex latex;
  latex.SetNDC();
  latex.SetTextFont(frame.font);
  latex.SetTextSize(frame.textPx + extraPx);
  latex.SetTextAlign(align);
  return latex.DrawLatex(x, y, text.c_str());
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

// A line of text written from the pad's top left corner (the title, the notes, the ALICE label): how far right it
// reaches, and where it starts above and ends below, in the pad's NDC.
struct TextLine {
  double right, top, bottom;
};

// A legend's corners moved down, its size kept, below every line of text it would cover (a line that reaches into its
// box, across and down): the text is written where the panel says, from the top left corner and as long as it is, and
// the legend's corners are fixed in Frame or in a Key, so that only drawn together can the two be known to meet. Moved
// below one line, the box may cover the next: it is moved again until it covers none. Pushed below the pad's frame
// ('bottom'), it is drawn there all the same, and said.
inline Corners BelowText(Corners where, const std::vector<TextLine>& lines, double bottom)
{
  auto covers = [&](const TextLine& line) { return line.right > where.x1 && line.top > where.y1 && line.bottom < where.y2; };
  for (auto line = std::ranges::find_if(lines, covers); line != lines.end(); line = std::ranges::find_if(lines, covers)) {
    const double shift = where.y2 - line->bottom;
    where.y1 -= shift;
    where.y2 -= shift;
  }
  if (where.y1 < bottom)
    Logger::Warn(
      "PlotDesigns: a legend moved below the text of its panel reaches under the frame (y {:.2f}, frame from {:.2f}): "
      "give it other corners, or the panel less text.",
      where.y1, bottom);
  return where;
}

// The panel's header, when it gives one, replaces the one AutoLabels finds; its band, drawn as 'band', gets an entry
// of its own, a filled box, when it has a label.
inline void DrawLegend(TPad* pad, const Panel& panel, const std::vector<TH1*>& drawn, TH1* band, const Frame& frame, const std::vector<TextLine>& lines)
{
  const PlotSeries::LegendText text = PlotSeries::AutoLabels(panel.series);
  pad->cd();
  TLegend* legend = NewLegend(BelowText(frame.legend, lines, pad->GetBottomMargin()), frame);
  if (const std::string& header = panel.legendHeader.empty() ? text.header : panel.legendHeader; !header.empty())
    legend->SetHeader(header.c_str());
  for (std::size_t i = 0; i < drawn.size(); ++i)
    legend->AddEntry(drawn[i], text.labels[i].c_str(), "lp");
  if (band && !panel.band->label.empty())
    legend->AddEntry(band, panel.band->label.c_str(), "f");
  legend->Draw();
}

// Key's entries: the values of its fact, each with the colour or the filling of its series, checked one to one. A
// colour entry is drawn as the first series of its value is, its shape included (the shape may say the same value
// again, as in the owner's ratio plots); a filling entry as a circle, open or filled, in black, so that it is not read
// as one more colour or shape.
inline void DrawKey(TPad* pad, const std::vector<PlotSeries::Series>& series, const std::vector<TH1*>& drawn, const Key& key, const Frame& frame,
                    const std::vector<TextLine>& lines)
{
  std::vector<std::pair<std::string, std::size_t>> entries; // value, its first series
  for (const std::string& value : FactValues(series, key.fact, "DrawKey")) {
    const auto first = std::ranges::find_if(series, [&](const PlotSeries::Series& s) { return s.facts.*key.fact == value; });
    entries.emplace_back(value, static_cast<std::size_t>(std::distance(series.begin(), first)));
  }
  std::map<std::string, int> attributeOf;
  std::map<int, std::string> valueOf;
  for (std::size_t i = 0; i < series.size(); ++i) {
    const std::string& value = *(series[i].facts.*key.fact);
    const int attribute = key.shows == Key::Shows::Color ? drawn[i]->GetMarkerColor() : IsOpenMarker(drawn[i]->GetMarkerStyle());
    const auto [a, newValue] = attributeOf.emplace(value, attribute);
    const auto [v, newAttribute] = valueOf.emplace(attribute, value);
    if (a->second != attribute || v->second != value)
      throw std::runtime_error(std::format(
        "[FATAL] PlotDesigns::DrawKey: the {} does not stand for one '{}' alone (series {}, '{}'): the "
        "key would mislabel the plot.",
        key.shows == Key::Shows::Color ? "colour" : "filling of the marker", value, i, series[i].origins.front().path));
  }
  std::vector<std::pair<std::string, std::size_t>> ordered; // words, first series
  for (const auto& [value, words] : key.text) {
    const auto entry = std::ranges::find(entries, value, &std::pair<std::string, std::size_t>::first);
    if (entry == entries.end())
      throw std::runtime_error(std::format("[FATAL] PlotDesigns::DrawKey: text given for '{}', which no series has.", value));
    ordered.emplace_back(words, entry->second);
  }
  // A value without words of its own is said by what tells it apart: the leading words (", "-separated) every value
  // shares are left out ("species ratio, measured" and "species ratio, extrapolated" read "measured", "extrapolated").
  std::size_t shared = 0;
  if (entries.size() > 1) {
    const std::string& value0 = entries.front().first;
    for (std::size_t next = value0.find(", "); next != std::string::npos; next = value0.find(", ", shared)) {
      const std::string_view prefix = std::string_view(value0).substr(0, next + 2);
      if (!std::ranges::all_of(entries, [&](const auto& e) { return e.first.starts_with(prefix); }))
        break;
      shared = next + 2;
    }
  }
  for (const auto& [value, firstSeries] : entries) {
    if (std::ranges::find(key.text, value, &std::pair<std::string, std::string>::first) == key.text.end())
      ordered.emplace_back(value.substr(shared), firstSeries);
  }

  pad->cd();
  TLegend* legend = NewLegend(BelowText(key.where, lines, pad->GetBottomMargin()), frame);
  for (const auto& [words, firstSeries] : ordered) {
    if (key.shows == Key::Shows::Color) {
      legend->AddEntry(drawn[firstSeries], words.c_str(), "lp");
      continue;
    }
    TLegendEntry* entry = legend->AddEntry(static_cast<TObject*>(nullptr), words.c_str(), "p");
    const auto [filled, open] = PlotSeries::kShapes[0];
    entry->SetMarkerStyle(IsOpenMarker(drawn[firstSeries]->GetMarkerStyle()) ? open : filled);
    entry->SetMarkerSize(drawn[firstSeries]->GetMarkerSize());
    entry->SetMarkerColor(kBlack);
  }
  legend->Draw();
}

// A panel on 'pad': the series (PlotSeries::Draw: one warning for what they disagree on, non-finite bins left empty),
// the band behind them (the series drawn again over it; a band has no point to leave out, so a non-finite bin in it is
// refused), the range, the titles, then the panel's title, its notes and the ALICE label one line below the other from
// the top left corner, and the legends, moved below any of those lines they would cover (BelowText).
inline std::vector<TH1*> DrawPanel(TPad* pad, const Panel& panel, const Frame& frame, double yTitleOffset, bool alice)
{
  pad->cd();
  pad->SetLogy(panel.logY);
  pad->SetTicks(1, 1);
  std::vector<TH1*> drawn = PlotSeries::Draw(panel.series, frame.drawOption);
  if (drawn.empty())
    return drawn;
  std::vector<TH1*> ranged = drawn;
  TH1* band = nullptr;
  if (panel.band) {
    PlotSeries::RequireCombinable(*panel.band, panel.series.front());
    if (const int nonFinite = PlotSeries::NonFiniteBins(*panel.band))
      throw std::runtime_error(std::format("[FATAL] PlotDesigns: the band '{}' has {} non-finite bin(s); a band cannot leave a bin out.",
                                           panel.band->origins.front().path, nonFinite));
    band = panel.band->hist->DrawCopy("E2 SAME");
    band->SetFillColorAlpha(kGray + 1, 0.4);
    band->SetLineWidth(0);
    band->SetMarkerSize(0);
    for (TH1* d : drawn)
      d->Draw(std::format("{} SAME", frame.drawOption).c_str());
    ranged.push_back(band);
  }
  const auto [low, high] = panel.yRange ? std::pair{panel.yRange->min, panel.yRange->max}
                                        : CanvasManager::ComputeGlobalYRange(ranged, {.isLogY = panel.logY, .zeroBaseline = panel.zeroBaseline && !panel.logY, .topMargin = panel.headroom});
  drawn.front()->SetMinimum(low);
  drawn.front()->SetMaximum(high);
  FormatAxes(drawn.front(), frame, yTitleOffset);
  drawn.front()->SetTitle("");
  if (!panel.xTitle.empty())
    drawn.front()->GetXaxis()->SetTitle(panel.xTitle.c_str());
  if (!panel.yTitle.empty())
    drawn.front()->GetYaxis()->SetTitle(panel.yTitle.c_str());
  // In pixels, so that pads of different heights space the lines alike; the title a little larger than the text. The
  // width of a line is the pad's share of it: TLatex::GetXsize is in the pad's user coordinates, whatever they are when
  // it is asked (0-1 before the frame is painted, the axis' after), and so is the pad's X range (measured 15 December
  // 2026: 0.524 of an 800 px canvas either way, for a title of 24 px).
  const double x = pad->GetLeftMargin() + 0.04, line = 1.6 * frame.textPx / (pad->GetAbsHNDC() * pad->GetCanvas()->GetWh());
  double y = 1.0 - pad->GetTopMargin() - 0.03;
  std::vector<TextLine> lines;
  auto write = [&](const std::string& text, int extraPx) {
    TLatex* latex = WriteText(x, y, text, frame, 13, extraPx);
    lines.push_back({x + latex->GetXsize() / (pad->GetX2() - pad->GetX1()), y, y - line});
    y -= line;
  };
  if (!panel.title.empty())
    write(panel.title, 2);
  for (const std::string& note : panel.notes)
    write(note, 0);
  if (alice && frame.alice) {
    write(CanvasManager::AliceLabelText(frame.alice->first), 0);
    write(frame.alice->second, 0);
  }
  if (panel.legend)
    DrawLegend(pad, panel, drawn, band, frame, lines);
  for (const Key& key : panel.keys)
    DrawKey(pad, panel.series, drawn, key, frame, lines);
  pad->RedrawAxis();
  return drawn;
}

// The series of several panels, in order: what a design drew.
inline std::vector<PlotSeries::Series> AllSeries(const std::vector<Panel>& panels)
{
  std::vector<PlotSeries::Series> all;
  for (const Panel& panel : panels) {
    all.insert(all.end(), panel.series.begin(), panel.series.end());
    if (panel.band)
      all.push_back(*panel.band);
  }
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

// 3. Series against a reference, with their ratio to it below, each ratio drawn as its numerator is above: the ratio
// pad as 'ratioPad' says (its option of the division stated, never guessed), with 'ratioBand' behind the ratios when
// given (the reference's systematic, relative: WithReference).
inline Drawn CompareWithRatio(CanvasManager& canvases, const std::string& name, const Panel& panel, std::size_t reference,
                              const RatioPad& ratioPad, const Frame& frame = {}, const std::optional<PlotSeries::Series>& ratioBand = std::nullopt)
{
  if (reference >= panel.series.size())
    throw std::runtime_error(std::format("[FATAL] PlotDesigns::CompareWithRatio: reference {} of {} series.", reference, panel.series.size()));
  CanvasManager::RatioCanvas rc = canvases.CreateRatioCanvas(name, panel.title, frame.width, frame.height);
  const std::vector<TH1*> top = Detail::DrawPanel(rc.topPad, panel, frame, 1.6, true);
  // The X axis is read on the ratio pad; on the top one its labels would fall into the joint.
  top.front()->GetXaxis()->SetLabelSize(0);
  top.front()->GetXaxis()->SetTitleSize(0);

  Panel ratios{.yRange = ratioPad.range, .zeroBaseline = false, .headroom = 0.1, .legend = false, .band = ratioBand};
  for (std::size_t i = 0; i < panel.series.size(); ++i) {
    if (i != reference) {
      PlotSeries::Series r = PlotSeries::Ratio(panel.series[i], panel.series[reference], ratioPad.divideOption);
      r.look = {.color = top[i]->GetMarkerColor(), .marker = top[i]->GetMarkerStyle(), .markerSize = top[i]->GetMarkerSize()};
      ratios.series.push_back(std::move(r));
    }
  }
  const std::vector<TH1*> bottom = Detail::DrawPanel(rc.bottomPad, ratios, frame, 1.6, false);
  // The pads are joined (CreateRatioCanvas): a label on the joint is not drawn, on either side. The ranges are the
  // ones DrawPanel set; a logarithmic top pad keeps its label.
  if (!panel.logY)
    CanvasManager::HideLabelAtJoint(rc.topPad, top.front()->GetYaxis(), top.front()->GetMinimum(), top.front()->GetMaximum(), /*upper=*/false);
  if (!bottom.empty()) {
    bottom.front()->GetYaxis()->SetTitle(ratioPad.title.c_str());
    // The ratio pad is short: the default divisions crowd its labels into each other.
    bottom.front()->GetYaxis()->SetNdivisions(505);
    CanvasManager::HideLabelAtJoint(rc.bottomPad, bottom.front()->GetYaxis(), bottom.front()->GetMinimum(), bottom.front()->GetMaximum(),
                                    /*upper=*/true);
    CanvasManager::DrawHorizontalLine(rc.bottomPad, bottom.front()->GetXaxis()->GetXmin(), bottom.front()->GetXaxis()->GetXmax());
    rc.bottomPad->SetGridy(ratioPad.grid);
  }
  return {rc.canvas, Detail::AllSeries({panel, ratios})};
}

// 4. Series against an external reference (a preliminary), with its systematic uncertainty as a band, and the ratio of
// each series to it below.
inline Drawn WithReference(CanvasManager& canvases, const std::string& name, Panel panel, const PlotSeries::Series& reference,
                           const std::optional<PlotSeries::Series>& systematic, const RatioPad& ratioPad, const Frame& frame = {})
{
  // The systematic belongs to the reference: checked against it here, since the panel checks a band against its first
  // series. The reference goes after the series, so that the legend lists the new before it; it is drawn after them
  // too, over them. The ratios are each series over it, with its systematic again below them, relative, around 1.
  if (systematic)
    PlotSeries::RequireCombinable(*systematic, reference);
  panel.series.push_back(reference);
  if (!panel.series.back().look.color)
    panel.series.back().look.color = kBlack;
  panel.band = systematic;
  return CompareWithRatio(canvases, name, panel, panel.series.size() - 1, ratioPad, frame,
                          systematic ? std::optional(PlotSeries::Relative(*systematic)) : std::nullopt);
}

// 5. One panel per pad, the pads joined with one Y axis and one range for all (the procedures side by side): the given
// one, or the union of the ranges each pad takes for itself. The panels' own yRange is not read here.
inline Drawn JoinedPads(CanvasManager& canvases, const std::string& name, const std::vector<Panel>& panels,
                        std::optional<PlotSeries::Range> yRange = std::nullopt, const Frame& frame = {})
{
  for (const Panel& panel : panels) {
    if (panel.yRange)
      throw std::runtime_error("[FATAL] PlotDesigns::JoinedPads: the range is one for every pad; give it to JoinedPads, not to a panel.");
    if (panel.logY != panels.front().logY)
      throw std::runtime_error("[FATAL] PlotDesigns::JoinedPads: one Y axis for every pad, so one scale: the panels mix log and linear.");
  }
  CanvasManager::JoinedPads joined = canvases.CreateJoinedPads(name, name, static_cast<int>(panels.size()), frame.width, frame.height);
  std::vector<TH1*> frames;
  for (std::size_t i = 0; i < panels.size(); ++i) {
    std::vector<TH1*> drawn = Detail::DrawPanel(joined.pads[i], panels[i], frame, 2.3, i == 0);
    if (drawn.empty())
      continue;
    frames.push_back(drawn.front());
    // The axis is drawn once, on the first pad; the labels where two pads meet would overlap.
    if (i != 0) {
      drawn.front()->GetYaxis()->SetLabelSize(0);
      drawn.front()->GetXaxis()->ChangeLabel(1, -1, 0);
    }
    if (i + 1 != panels.size()) {
      drawn.front()->GetXaxis()->ChangeLabel(-1, -1, 0);
      drawn.front()->GetXaxis()->SetTitle("");
    }
  }
  if (!yRange && !frames.empty()) {
    yRange = {frames.front()->GetMinimum(), frames.front()->GetMaximum()};
    for (TH1* f : frames)
      yRange = {std::min(yRange->min, f->GetMinimum()), std::max(yRange->max, f->GetMaximum())};
  }
  for (TH1* f : frames) {
    f->SetMinimum(yRange->min);
    f->SetMaximum(yRange->max);
  }
  return {joined.canvas, Detail::AllSeries(panels)};
}

// 6. Mass-fit canvases already written (PlotSeries::PhiFit, PurityFit), laid out in a grid ('nCols' per row), each
// labelled by its cell tag unless a label is given. Their origins are the plot's inputs, and keep the files open, which
// the cloned pads need (PlotSeries::FitCanvas).
struct FitPad {
  PlotSeries::FitCanvas fit;
  std::string label; // the cell tag when empty
};

inline Drawn FitGrid(CanvasManager& canvases, const std::string& name, const std::vector<FitPad>& pads, int nCols, const Frame& frame = {})
{
  TCanvas* canvas = canvases.CreateGridCanvas(name, name, nCols, Detail::Rows(pads.size(), nCols), frame.width, frame.height,
                                              CanvasManager::PadMargins{.left = 0, .right = 0, .top = 0, .bottom = 0});
  Drawn drawn{.canvas = canvas};
  for (std::size_t i = 0; i < pads.size(); ++i) {
    canvas->cd(static_cast<int>(i) + 1);
    pads[i].fit.canvas->DrawClonePad();
    Detail::WriteText(0.15, 0.95, pads[i].label.empty() ? pads[i].fit.tag : pads[i].label, frame);
    drawn.inputs.push_back(pads[i].fit.origin);
  }
  return drawn;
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
    BinningUtils::RequireSameAxis(axis, series[i].hist->GetXaxis(), series.front().origins.front().path, series[i].origins.front().path,
                                  "PlotDesigns::Table");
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

// The body of a composition's main: batch mode, no window, the summary of the warnings, done or failed, and the exit
// code a caller acts on: 0 done, 1 refused or failed, 3 not in the files (PlotSeries::NotInFiles). The summary
// (Logger::PrintSummary, as the chain prints it) so that a warning of a plot is not only a line that scrolled past; on
// the standard error, with the warning lines, since the standard output may be a document (phistrangeplot list).
inline int Run(const std::function<void()>& body)
{
  gROOT->SetBatch(kTRUE);
  int code = 0;
  try {
    body();
  } catch (const PlotSeries::NotInFiles& e) {
    Logger::Error("{}", e.what());
    code = 3;
  } catch (const std::exception& e) {
    Logger::Error("{}", e.what());
    code = 1;
  }
  Logger::PrintSummary(std::cerr);
  return code;
}

} // namespace PlotDesigns
