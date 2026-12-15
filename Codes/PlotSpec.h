#pragma once

#include "IONames.h"
#include "JsonConfigHelpers.h"
#include "PlotDesigns.h"
#include "PlotSeries.h"

#include <algorithm>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// A plot as data: one design of PlotDesigns and the series it draws, named the way a C++ composition names them
// (PlotSeries' finders), with the cosmetics of Panel and Frame. A specification can only name what the components find
// and check, and every check is theirs: it is translated into the same calls a composition makes. The schema is the one
// description of what a specification may say; it is built from the tables below, which the reader dispatches through,
// and every key is named once (the constants below), for the schema, the reader and the catalog of the files alike, so
// that none of them can speak of a key the others do not know.
namespace PlotSpec
{

namespace Detail
{
// The keys of a specification, and of the catalog that tells what the files hold, named once.
inline constexpr const char* kDesign = "design";
inline constexpr const char* kSeries = "series";
inline constexpr const char* kOf = "of";
inline constexpr const char* kFile = "file";
inline constexpr const char* kScheme = "scheme";
inline constexpr const char* kSection = "section";
inline constexpr const char* kLabel = "label";
inline constexpr const char* kColor = "color";
inline constexpr const char* kMarker = "marker";
inline constexpr const char* kMarkerSize = "marker_size";
inline constexpr const char* kSpecies = "species";
inline constexpr const char* kDy = "dy";
inline constexpr const char* kMult = "mult";
inline constexpr const char* kMultUnion = "mult_union";
inline constexpr const char* kExtended = "extended";
inline constexpr const char* kTrend = "trend";
inline constexpr const char* kNumerator = "numerator";
inline constexpr const char* kDenominator = "denominator";
inline constexpr const char* kPurityKey = "purity_key";
inline constexpr const char* kParticle = "particle";
inline constexpr const char* kMap = "map";
inline constexpr const char* kBinning = "binning";
inline constexpr const char* kTitle = "title";
inline constexpr const char* kXTitle = "x_title";
inline constexpr const char* kYTitle = "y_title";
inline constexpr const char* kYRange = "y_range";
inline constexpr const char* kLogY = "log_y";
inline constexpr const char* kZeroBaseline = "zero_baseline";
inline constexpr const char* kHeadroom = "headroom";
inline constexpr const char* kLegend = "legend";
inline constexpr const char* kLegendBox = "legend_box";
inline constexpr const char* kLegendColumns = "legend_columns";
inline constexpr const char* kLegendHeader = "legend_header";
inline constexpr const char* kWidth = "width";
inline constexpr const char* kHeight = "height";
inline constexpr const char* kTextPx = "text_px";
inline constexpr const char* kDrawOption = "draw_option";
inline constexpr const char* kReference = "reference";
inline constexpr const char* kDivideOption = "divide_option";
inline constexpr const char* kRatioRange = "ratio_range";
inline constexpr const char* kRatioTitle = "ratio_title";
inline constexpr const char* kRatioGrid = "ratio_grid";
inline constexpr const char* kPanels = "panels";
inline constexpr const char* kNCols = "n_cols";
inline constexpr const char* kColorBy = "color_by";
inline constexpr const char* kShapeBy = "shape_by";
inline constexpr const char* kFillBy = "fill_by";
inline constexpr const char* kColors = "colors";
inline constexpr const char* kKeys = "keys";
inline constexpr const char* kNotes = "notes";
inline constexpr const char* kFact = "fact";
inline constexpr const char* kShows = "shows";
inline constexpr const char* kBox = "box";
inline constexpr const char* kColumns = "columns";
inline constexpr const char* kLabels = "labels";
inline constexpr const char* kReferenceObject = "reference_object";
inline constexpr const char* kSystematic = "systematic";
inline constexpr const char* kPath = "path";
inline constexpr const char* kCells = "cells";
inline constexpr const char* kPt = "pt";
// The catalog's own: what holds the keys above.
inline constexpr const char* kSchemes = "schemes";
inline constexpr const char* kKind = "kind";
inline constexpr const char* kSeriesForms = "series_forms";
inline constexpr const char* kSections = "sections";
inline constexpr const char* kSpeciesRatios = "species_ratios";
inline constexpr const char* kProducedAt = "produced_at";
inline constexpr const char* kGitCommit = "git_commit";
// The value of dy or mult that asks for every one the file records: a set of series in one entry.
inline constexpr const char* kAll = "all";

// The names a specification may use for each closed list, once: the schema lists them, the reader resolves through
// them (Resolve), so a name one accepts is a name the other knows.
inline constexpr std::pair<std::string_view, PlotSeries::TrendKind> kTrendKinds[] = {
  {"measured", PlotSeries::TrendKind::Measured},
  {"extrapolated", PlotSeries::TrendKind::Extrapolated},
  {"extrap_over_meas", PlotSeries::TrendKind::ExtrapOverMeas}};
inline constexpr std::pair<std::string_view, IONames::SpectrumBinning> kBinnings[] = {
  {"analysis", IONames::SpectrumBinning::Analysis},
  {"source", IONames::SpectrumBinning::Source}};
inline constexpr const char* kDefaultBinning = "analysis";
inline constexpr std::string_view kDrawOptions[] = {"E1", "E", "P"};
inline constexpr std::string_view kDivideOptions[] = {"", "B"};
inline constexpr std::pair<std::string_view, PlotDesigns::Key::Shows> kShowsNames[] = {
  {"color", PlotDesigns::Key::Shows::Color},
  {"fill", PlotDesigns::Key::Shows::Fill}};

// A correction map is named by its title in words (IONames::CorrectionMapTitle) with '_' for the spaces: "efficiency",
// "signal_loss", "window_efficiency", ... Derived from IONames, so that a new map is nameable without a line here.
inline const std::vector<std::pair<std::string, IONames::CorrectionMap>>& Maps()
{
  static const std::vector<std::pair<std::string, IONames::CorrectionMap>> table = [] {
    std::vector<std::pair<std::string, IONames::CorrectionMap>> entries;
    for (IONames::CorrectionMap map : IONames::kCorrectionMaps) {
      std::string name(IONames::CorrectionMapTitle(map));
      std::ranges::replace(name, ' ', '_');
      entries.emplace_back(std::move(name), map);
    }
    return entries;
  }();
  return table;
}

// A fact is named as PlotSeries names it (kFacts), or by the key of a series that gives it alone (the trend or the map
// tell the kind; the purity key or the particle tell the species): what a person, or a model, writing a series calls
// it. Not the numerator: a species ratio's species is the pair.
inline const std::vector<std::pair<std::string_view, PlotSeries::Fact>>& FactNames()
{
  static const std::vector<std::pair<std::string_view, PlotSeries::Fact>> names = [] {
    std::vector<std::pair<std::string_view, PlotSeries::Fact>> entries(std::begin(PlotSeries::kFacts), std::end(PlotSeries::kFacts));
    entries.insert(entries.end(), {{kTrend, &PlotSeries::Facts::kind},
                                   {kMap, &PlotSeries::Facts::kind},
                                   {kPurityKey, &PlotSeries::Facts::species},
                                   {kParticle, &PlotSeries::Facts::species}});
    return entries;
  }();
  return names;
}

inline const std::string kCtx = "PlotSpec";

// The value of 'name' in one of the tables above, read under 'key': JsonConfig::ResolveEnum, whose message lists what
// the table has.
auto Resolve(const auto& table, std::string_view name, const char* key) { return JsonConfig::ResolveEnum(name, table, key, kCtx); }
} // namespace Detail

} // namespace PlotSpec
