#pragma once

#include "CanvasManager.h"
#include "Logger.h"
#include "PlotSeries.h"

#include <algorithm>
#include <cstddef>
#include <format>
#include <limits>
#include <optional>
#include <ranges>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

// The recurring designs of a plot, each one function over series PlotSeries found and checked (DESIGN_HISTORY, "Plots:
// deterministic components, composed"). A design decides the layout; what is drawn comes in as series, and how it looks
// comes in as parameters with a default, which are the only things a composition sets.
namespace PlotDesigns
{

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

} // namespace PlotDesigns
