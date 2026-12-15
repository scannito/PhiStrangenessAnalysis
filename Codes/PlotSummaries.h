#pragma once

#include "BinningUtils.h"
#include "CanvasManager.h"
#include "IONames.h"
#include "PlotSeries.h"
#include "RootIOHelpers.h"

#include "TCanvas.h"
#include "TFile.h"
#include "TKey.h"
#include "TLegend.h"

#include <algorithm>
#include <concepts>
#include <filesystem>
#include <format>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

// The summary canvases of the tasks, drawn from a file already written (DESIGN_HISTORY, "Plots: deterministic
// components, composed"): a task calls them at the end of Terminate on the file it has just closed, and the same
// functions redraw them from any file of that kind, with no task. What is drawn is found by PlotSeries, by meaning;
// what a summary looks like is fixed here, the look the tasks' canvases have always had, and a variant is a
// composition of the same series (PlotDesigns). Each draws into the CanvasManager it is given, at the canvas names and
// paths of IONames. What a file holds (its particles, purity keys, species ratios) is read from the file's own
// tables, by the task as by the command, so that both draw from one source.
//
// What must be in the file is said per family. A family the task always writes is required: a missing object stops
// the summary with what is missing (a wrong particle name, a file of another kind). A family the task writes only when
// asked (the source binning, the window efficiency, the primary fraction) is looked up once, and when it is there it is
// required whole. The signal loss over event loss alone may lack a class: MCCorrectionTask writes none where the event
// loss is zero, and says so.
namespace PlotSummaries
{

namespace Detail
{
// A function that finds the series of a value: called with 'Args' (a multiplicity class, a |dy| limit), it returns a
// PlotSeries::Series. std::invoke_result_t is the type the call returns, std::same_as asks it to be exactly a Series.
// Written as a constraint, a wrong function (one returning a TH1*, one taking another value) stops the build at the
// call, with "FindsSeries<...> evaluated to false" and the type it returns, instead of inside the body of the template.
// Used in place of 'class', the concept takes the type as its first argument and what is written after it as the rest:
// FindsSeries<Value> Find means FindsSeries<Find, Value>, a function called with a Value. A plain FindsSeries Find
// would mean a function called with no argument, which the finders of this file are not.
template <class F, class... Args>
concept FindsSeries = std::same_as<std::invoke_result_t<F, const Args&...>, PlotSeries::Series>;

// The series 'find' gives for 'args', or none when the file does not have it: for what a task writes only when asked.
// - Why the function and its arguments, and not the series already read, TryRead(find(value)): the arguments of a call
//   are computed before the call, so find(value) would run before TryRead, outside its try, and a NotInFiles would go
//   past it and stop the summary. Given the function, TryRead makes the call itself, inside the try.
// - Why NotInFiles alone: it is what PlotSeries throws when a request names what the file does not have (an object, a
//   class, a table, a stamp), which for a family written on request means "not produced". Every other error (another
//   class under the name, binnings that disagree, an ambiguous request) is a broken file, and goes through: caught, it
//   would look like a family that was simply not asked for.
// - Why the constraint is a 'requires' clause and not FindsSeries<Args...> Find, as in Each: in the short form the
//   constraint sits on Find, before Args is declared, and Args cannot move before Find, since a pack is the last
//   parameter. Both are declared first, and the constraint written after them: the same check, in its long form.
template <class Find, class... Args>
  requires FindsSeries<Find, Args...>
std::optional<PlotSeries::Series> TryRead(Find find, const Args&... args)
{
  try {
    return find(args...);
  } catch (const PlotSeries::NotInFiles&) {
    return std::nullopt;
  }
}

// Which series of a family must be in the file: every one (what the task always writes), every one or none, by the
// first (what it writes only when asked), or each one only if it is there (the signal loss over event loss, by class).
enum class Presence { Required,
                      IfProduced,
                      EachOptional };

// The summary of a correction map, one row per map: its title, as the canvases have always been titled (the source
// binning's with " (Source Binning)"), what the file must have at each binning, and whether the map is of the union of
// the classes alone. Efficiency and signal loss at the analysis binning are required, at the source one there only with
// 'rebinning_pt'; the signal loss over event loss may lack a class, or the union; the window efficiency and the primary
// fraction are the pion's, there only when asked ('nsigma_window', 'primary_fraction'), at the analysis binning alone,
// and the primary fraction is multiplicity-integrated, written once under the union's name.
struct CorrectionSummary {
  std::string_view title, sourceTitle;
  Presence analysis;
  std::optional<Presence> source; // none: the map has no source binning
  bool unionOnly{false};
};
inline CorrectionSummary SummaryOf(IONames::CorrectionMap map)
{
  using IONames::CorrectionMap;
  switch (map) {
    case CorrectionMap::Efficiency:
      return {"Acceptance x Efficiency", "Efficiency", Presence::Required, Presence::IfProduced};
    case CorrectionMap::SignalLoss:
      return {"Signal Loss", "Signal Loss", Presence::Required, Presence::IfProduced};
    case CorrectionMap::SignalLossOverEventLoss:
      return {"Signal Loss / Event Loss", "Signal Loss / Event Loss", Presence::EachOptional, Presence::EachOptional};
    case CorrectionMap::WindowEfficiency:
      return {"n#sigma Window Efficiency (MC)", "", Presence::IfProduced, std::nullopt};
    case CorrectionMap::PrimaryFraction:
      return {"Primary Fraction (MC)", "", Presence::IfProduced, std::nullopt, true};
  }
  throw std::runtime_error("[FATAL] PlotSummaries: unknown correction map.");
}

// One series per value (a multiplicity class, a |dy| limit) by 'find', in the colour 'colorOf' gives its index, as
// 'presence' asks. Each knows for which values to ask and what to do with a missing one, not which series it reads:
// 'find' (a correction map, a purity, a spectrum of a class) comes from the caller.
// - IfProduced: the first value is tried; if the file does not have it, the task did not produce the family and there
//   is no canvas (the empty list). If it does, the family was produced and every other value must be there too.
// - EachOptional: each value is tried, and a missing one is skipped.
// - Required, and IfProduced after the first: 'find' is called as it is, and a missing series stops the summary with
//   the message of PlotSeries saying what is missing.
// The colour follows the index of the value, not the place of the series in the list, so that a class keeps its colour
// when the one before it is skipped.
template <class Value, FindsSeries<Value> Find, class ColorOf>
std::vector<PlotSeries::Series> Each(const std::vector<Value>& values, Find find, ColorOf colorOf, Presence presence)
{
  std::vector<PlotSeries::Series> series;
  if (presence == Presence::IfProduced && !values.empty() && !TryRead(find, values.front()))
    return series;
  for (std::size_t i = 0; i < values.size(); ++i) {
    std::optional<PlotSeries::Series> s = presence == Presence::EachOptional ? TryRead(find, values[i]) : find(values[i]);
    if (!s)
      continue;
    s->look.color = colorOf(static_cast<int>(i));
    series.push_back(std::move(*s));
  }
  return series;
}

// One series per multiplicity class, in the colour of the class: for what the task writes per class only (the spectra,
// whose union nobody computes).
template <FindsSeries<AnalysisStructures::Range> Find>
std::vector<PlotSeries::Series> ByClass(const std::string& fileName, const std::string& scheme, Find find, Presence presence)
{
  return Each(PlotSeries::Intervals(PlotSeries::MultEdges(fileName, scheme)), find, [](int i) { return CanvasManager::ClassColor(i); }, presence);
}

// One series per multiplicity class, in the colour of the class, then the union of the classes in black, as present as
// the classes are ('presence'): the binnings the task wrote (BinningUtils::ClassesAndUnion), so with a single class the
// class alone, which is the union under the same name.
template <FindsSeries<AnalysisStructures::Range> Find>
std::vector<PlotSeries::Series> ByClassAndUnion(const std::string& fileName, const std::string& scheme, Find find, Presence presence)
{
  const std::vector<double> edges = PlotSeries::MultEdges(fileName, scheme);
  std::vector<AnalysisStructures::Range> mults;
  for (const std::vector<double>& binning : BinningUtils::ClassesAndUnion(edges))
    std::ranges::copy(PlotSeries::Intervals(binning), std::back_inserter(mults));
  const int nClasses = BinningUtils::NBins(edges);
  return Each(mults, find, [&](int i) { return i < nClasses ? CanvasManager::ClassColor(i) : CanvasManager::UnionColor(); }, presence);
}

// The series overlaid on a new summary canvas, at its name and path, in the look the summaries have always had: the
// first one sets the frame, ROOT's default option, the Y range adjusted when the manager writes the canvas.
inline std::vector<TH1*> DrawSummary(CanvasManager& canvases, const std::string& name, const std::string& title,
                                     const std::vector<std::string>& path, const std::vector<PlotSeries::Series>& series, bool logY = false)
{
  TCanvas* canvas = canvases.CreateCanvas(name, title, path);
  canvas->SetLogy(logY);
  canvases.SetAutoYRange(canvas);
  canvas->cd();
  return PlotSeries::Draw(series, "");
}
} // namespace Detail

// The map of one particle at one binning, as present as 'presence' asks (Detail::SummaryOf): one series per
// multiplicity class, then the union of the classes in black; the union alone for a map of the union alone.
inline std::vector<PlotSeries::Series> CorrectionSeries(const std::string& fileName, const std::string& scheme, const std::string& particle,
                                                        IONames::CorrectionMap map, IONames::SpectrumBinning binning,
                                                        Detail::Presence presence)
{
  auto find = [&](const AnalysisStructures::Range& mult) { return PlotSeries::CorrectionMap(fileName, particle, map, mult, binning, scheme); };
  if (Detail::SummaryOf(map).unionOnly)
    return Detail::Each(PlotSeries::Intervals(BinningUtils::Whole(PlotSeries::MultEdges(fileName, scheme))), find, [](int) { return CanvasManager::UnionColor(); }, presence);
  return Detail::ByClassAndUnion(fileName, scheme, find, presence);
}

// MCCorrectionTask's summaries: for each particle the file records, each map and each binning it has, the classes
// overlaid on one canvas.
inline void MCCorrections(CanvasManager& canvases, const std::string& fileName, const std::string& scheme)
{
  using IONames::SpectrumBinning;
  for (const std::string& particle : PlotSeries::CorrectionParticles(fileName, scheme))
    for (IONames::CorrectionMap map : IONames::kCorrectionMaps) {
      const Detail::CorrectionSummary summary = Detail::SummaryOf(map);
      auto draw = [&](SpectrumBinning binning, Detail::Presence presence, const std::string& title) {
        const std::vector<PlotSeries::Series> series = CorrectionSeries(fileName, scheme, particle, map, binning, presence);
        if (!series.empty())
          Detail::DrawSummary(canvases, IONames::CorrectionSummaryCanvas(particle, map, binning), title,
                              IONames::CorrectionSummaryPath(scheme, map, binning), series);
      };
      draw(SpectrumBinning::Analysis, summary.analysis, std::format("{} {}", particle, summary.title));
      if (summary.source)
        draw(SpectrumBinning::Source, *summary.source, std::format("{} {} (Source Binning)", particle, summary.sourceTitle));
    }
}

// The purity of one key at one binning, as present as 'presence' asks: one series per multiplicity class, then the
// union of the classes in black.
inline std::vector<PlotSeries::Series> PuritySeries(const std::string& fileName, const std::string& scheme, const std::string& purityKey,
                                                    IONames::SpectrumBinning binning, Detail::Presence presence)
{
  auto find = [&](const AnalysisStructures::Range& mult) { return PlotSeries::Purity(fileName, purityKey, mult, binning, scheme); };
  return Detail::ByClassAndUnion(fileName, scheme, find, presence);
}

// DataCorrectionTask's summaries: for each purity key the file records, its purity at the analysis binning, and at the
// source binning where the task produced it ('rebinning_pt'). The counted pion's key, which the task composes from the
// pion fits, comes with the window efficiency measured on data, written with it: present with the key, so required.
inline void DataCorrections(CanvasManager& canvases, const std::string& fileName, const std::string& scheme)
{
  using IONames::SpectrumBinning;
  for (const std::string& key : PlotSeries::PurityKeys(fileName, scheme)) {
    const bool counted = key == IONames::kCountedPionPurityKey;
    auto draw = [&](SpectrumBinning binning, Detail::Presence presence, const std::string& title) {
      const std::vector<PlotSeries::Series> series = PuritySeries(fileName, scheme, key, binning, presence);
      if (!series.empty())
        Detail::DrawSummary(canvases, IONames::PuritySummaryCanvas(key, binning), title, IONames::SummaryPath(scheme, binning), series);
    };
    draw(SpectrumBinning::Analysis, Detail::Presence::Required, std::format("{} Purity{}", key, counted ? " (as counted)" : ""));
    draw(SpectrumBinning::Source, Detail::Presence::IfProduced, std::format("{} Purity (source binning)", key));
    if (counted) {
      using IONames::CorrectionMap;
      Detail::DrawSummary(canvases, IONames::CorrectionSummaryCanvas(IONames::kPionParticle, CorrectionMap::WindowEfficiency),
                          std::format("{} n#sigma Window Efficiency (data)", IONames::kPionParticle),
                          IONames::CorrectionSummaryPath(scheme, CorrectionMap::WindowEfficiency),
                          CorrectionSeries(fileName, scheme, IONames::kPionParticle, CorrectionMap::WindowEfficiency, SpectrumBinning::Analysis,
                                           Detail::Presence::Required));
    }
  }
}

// The correlation task's summaries of one section, for each species the section holds:
// - its spectra per |dy|, the classes on a log scale; where it was extrapolated, the same extended to pT = 0, each with
//   its fitted curves, which travel with the spectrum in the file (the measured canvas starts at the first measured
//   bin, so the region the extrapolation is about, a third of the yield, is the part it cannot show);
// - its yield trends against multiplicity, the |dy| limits in the colours of the variants: measured, and where it was
//   extrapolated the extrapolated ones and the one over the other.
// Then the species ratios the section records, per |dy| the measured one open and the extrapolated one filled, with
// their legend, titled by their label (the Y title of the ratio).
inline void Correlations(CanvasManager& canvases, const std::string& fileName, const std::string& scheme, const std::string& section)
{
  using Detail::Presence;
  using IONames::SpectrumKind;
  using IONames::TrendKind;
  const PlotSeries::Where where{scheme, section};
  const std::vector<double> deltaYLimits = PlotSeries::DeltaYLimits(fileName, where);
  // One series per |dy| limit, in the colour of its variant
  auto byDeltaY = [&](auto find, Presence presence) {
    return Detail::Each(deltaYLimits, find, [](int i) { return CanvasManager::VariantColor(i); }, presence);
  };

  for (const std::string& species : PlotSeries::SpeciesIn(fileName, where)) {
    const std::vector<std::string> spectraPath = IONames::SpectraPath(scheme, section, species);
    for (double dy : deltaYLimits) {
      const std::string dyText = BinningUtils::FormatDeltaY(dy);
      auto spectra = [&](SpectrumKind kind, Presence presence) {
        return Detail::ByClass(
          fileName, scheme, [&](const AnalysisStructures::Range& mult) { return PlotSeries::Spectrum(fileName, species, dy, mult, kind, where); },
          presence);
      };
      Detail::DrawSummary(canvases, IONames::SpectraCanvas(species, dy), std::format("Spectra {} |#Delta y| < {}", species, dyText), spectraPath,
                          spectra(SpectrumKind::Measured, Presence::Required), true);
      if (const std::vector<PlotSeries::Series> extended = spectra(SpectrumKind::Extended, Presence::IfProduced); !extended.empty())
        Detail::DrawSummary(canvases, IONames::SpectraExtrapCanvas(species, dy), std::format("Spectra with extrapolation {} |#Delta y| < {}", species, dyText),
                            spectraPath, extended, true);
    }

    const std::vector<std::string> trendsPath = IONames::TrendsPath(scheme, section, species);
    auto trends = [&](TrendKind kind, Presence presence) {
      return byDeltaY([&](double dy) { return PlotSeries::Trend(fileName, species, dy, kind, where); }, presence);
    };
    Detail::DrawSummary(canvases, IONames::TrendCanvas(species), "Measured Yield Trend", trendsPath, trends(TrendKind::Measured, Presence::Required));
    if (const std::vector<PlotSeries::Series> extrapolated = trends(TrendKind::Extrapolated, Presence::IfProduced); !extrapolated.empty()) {
      Detail::DrawSummary(canvases, IONames::TrendExtrapCanvas(species), "Extrapolated Yield Trend", trendsPath, extrapolated);
      Detail::DrawSummary(canvases, IONames::TrendExtrapOverMeasCanvas(species), "Extrap / Measured Ratio", trendsPath,
                          trends(TrendKind::ExtrapOverMeas, Presence::Required));
    }
  }

  for (const auto& [num, den] : PlotSeries::SpeciesRatios(fileName, where)) {
    auto ratios = [&](TrendKind kind, Presence presence) {
      return byDeltaY([&](double dy) { return PlotSeries::SpeciesRatio(fileName, num, den, dy, kind, where); }, presence);
    };
    const std::vector<PlotSeries::Series> measured = ratios(TrendKind::Measured, Presence::Required);
    const std::vector<PlotSeries::Series> extrapolated = ratios(TrendKind::Extrapolated, Presence::IfProduced);
    // Per |dy|, the measured ratio (open) and then the extrapolated one (filled), in the order the legend lists them
    const auto [filled, open] = PlotSeries::kShapes[0];
    std::vector<PlotSeries::Series> series;
    std::vector<std::string> labels;
    for (std::size_t yIdx = 0; yIdx < deltaYLimits.size(); ++yIdx) {
      const std::string dyText = BinningUtils::FormatDeltaY(deltaYLimits[yIdx]);
      series.push_back(measured[yIdx]);
      series.back().look.marker = open;
      labels.push_back(std::format("Meas. |#Delta y| < {}", dyText));
      if (!extrapolated.empty()) {
        series.push_back(extrapolated[yIdx]);
        series.back().look.marker = filled;
        labels.push_back(std::format("Extrap. |#Delta y| < {}", dyText));
      }
    }
    const std::vector<TH1*> drawn = Detail::DrawSummary(canvases, IONames::ParticleRatioCanvas(IONames::RatioSide(num), IONames::RatioSide(den)),
                                                        std::format("Ratio Mult Trend {}", PlotSeries::SpeciesRatioLabel(fileName, num, den, where)),
                                                        IONames::RatiosPath(scheme, section), series);
    TLegend* legend = CanvasManager::CreateLegend(0.7, 0.7, 0.9, 0.9, 2);
    for (std::size_t i = 0; i < drawn.size(); ++i)
      legend->AddEntry(drawn[i], labels[i].c_str(), "p");
    legend->Draw("SAME");
  }
}

// Every summary of a file, whichever task wrote it (PlotSeries::KindOf), at 'where' (PlotSeries::Resolve: an empty
// scheme or section is the only one the file has). Returns where they were drawn from, resolved.
inline PlotSeries::Where OfFile(CanvasManager& canvases, const std::string& fileName, const PlotSeries::Where& where)
{
  const PlotSeries::Where at = PlotSeries::Resolve(fileName, where);
  const PlotSeries::FileKind kind = PlotSeries::KindOf(fileName, at.scheme);
  switch (kind) {
    case PlotSeries::FileKind::Corrections:
      MCCorrections(canvases, fileName, at.scheme);
      break;
    case PlotSeries::FileKind::Purity:
      DataCorrections(canvases, fileName, at.scheme);
      break;
    case PlotSeries::FileKind::Spectra:
      Correlations(canvases, fileName, at.scheme, at.section);
      break;
    case PlotSeries::FileKind::PhiFits:
      throw std::runtime_error(std::format(
        "[FATAL] PlotSummaries: '{}' is the phi fit file, whose task draws no summary (its fits: "
        "PlotDesigns::FitGrid).",
        fileName));
  }
  return at;
}

// The summaries of a file a task has just written and closed, drawn from it as the command draws them (OfFile) and
// written into it at their paths: the file is reopened in UPDATE, the summaries' directories being under the subtree
// the task cleared in Init. 'owner' names the caller in errors.
inline void WriteInto(const std::string& fileName, const std::string& owner, const PlotSeries::Where& where)
{
  CanvasManager summaries;
  OfFile(summaries, fileName, where);
  auto file = RootIO::OpenOrThrow(fileName, "UPDATE", owner);
  summaries.WriteAll(file.get());
  file->Close();
}

namespace Detail
{
// The names of the canvases in 'dir' and below it.
inline void CanvasNames(TDirectory* dir, std::vector<std::string>& names)
{
  for (TObject* object : *dir->GetListOfKeys()) {
    auto* key = static_cast<TKey*>(object);
    if (std::string_view(key->GetClassName()) == "TCanvas")
      names.emplace_back(key->GetName());
    else if (TDirectory* sub = dir->GetDirectory(key->GetName()))
      CanvasNames(sub, names);
  }
}
} // namespace Detail

// The summaries drawn on 'canvases' from 'fileName' (at 'where', resolved), kept with no task, in '<outDir>/<name>/',
// where <name> is the file's stem with the scheme and the section: each canvas as '<canvas name>.pdf' and '.png', and
// all of them in '<name>.root' at the paths the task gives them, with the command, the input file (its canonical path)
// and its provenance (PlotSeries::OpenPlotFile).
// The directory is that of one input, which its .root records: saved again from the same file, the images the previous
// save wrote (its canvases) are removed first, so that the directory holds the current summaries and only them, a
// canvas the file no longer has included; asked of another file with the same stem, it stops, rather than mix the two.
// A file there that is not a plot written here is refused by OpenPlotFile. Nothing else in the directory is touched.
inline void Save(const CanvasManager& canvases, const std::string& fileName, const PlotSeries::Where& where, const std::string& outDir,
                 const std::string& recipe)
{
  std::string name = std::format("{}_{}", std::filesystem::path(fileName).stem().string(), where.scheme);
  if (!where.section.empty())
    name += "_" + where.section;
  const std::string dir = std::format("{}/{}", outDir, name);
  const std::string rootName = std::format("{}/{}.root", dir, name);
  const std::string input = PlotSeries::Detail::Canonical(fileName);

  std::vector<std::string> previous;
  if (std::filesystem::exists(rootName)) {
    std::unique_ptr<TFile> existing(TFile::Open(rootName.c_str(), "READ"));
    const std::map<std::string, std::string> facts = existing ? RootIO::ReadProvenance(existing.get(), PlotSeries::kPlotOwner) : std::map<std::string, std::string>{};
    if (!facts.empty()) {
      if (const auto from = facts.find("input"); from == facts.end() || from->second != input)
        throw std::runtime_error(std::format("[FATAL] PlotSummaries::Save: '{}' holds the summaries of '{}', not of '{}'; choose another --out.", dir,
                                             from == facts.end() ? "a file it does not record" : from->second, input));
      Detail::CanvasNames(existing.get(), previous);
    }
  }

  RootIO::CreateDirectoriesOrThrow(dir, "PlotSummaries::Save");
  std::unique_ptr<TFile> out = PlotSeries::OpenPlotFile(rootName, recipe, "PlotSummaries::Save", {{"input", input}});
  for (const std::string& canvas : previous)
    for (const std::string& format : PlotSeries::kPlotFormats)
      std::filesystem::remove(std::format("{}/{}.{}", dir, canvas, format));
  for (const std::string& format : PlotSeries::kPlotFormats)
    canvases.ExportAll(dir, format);
  canvases.WriteAll(out.get());
  PlotSeries::CopyInputProvenance(out.get(), fileName, where.scheme, "input");
  out->Close();
}

} // namespace PlotSummaries
