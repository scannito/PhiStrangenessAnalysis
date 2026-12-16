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
#include <filesystem>
#include <format>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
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

// How present a family of series is in a file (PlotSeries::Presence), which every summary says per family.
using PlotSeries::Presence;

namespace Detail
{
// The series 'find' gives for 'value', or none when the file does not have the object: for what a task writes only
// when asked.
// - Why the function and its value, and not the series already read, TryRead(find(value)): the arguments of a call
//   are computed before the call, so find(value) would run before TryRead, outside its try, and the error would go
//   past it and stop the summary. Given the function, TryRead makes the call itself, inside the try.
// - Why ObjectNotInFile alone: the file was found at its scheme, section and class and the object is not there, which
//   for a family written on request means "not produced". A missing stamp or table, an interval the binning does not
//   have, another class under the name, binnings that disagree are a file of another kind or a broken one, and go
//   through: caught, they would look like a family that was simply not asked for, whatever order the families are
//   read in.
template <class Find, class Value>
std::optional<PlotSeries::Series> TryRead(const Find& find, const Value& value)
{
  try {
    return find(value);
  } catch (const PlotSeries::ObjectNotInFile&) {
    return std::nullopt;
  }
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
template <class Value, class Find, class ColorOf>
std::vector<PlotSeries::Series> Each(const std::vector<Value>& values, Find find, ColorOf colorOf, Presence presence)
{
  std::vector<PlotSeries::Series> series;
  for (std::size_t i = 0; i < values.size(); ++i) {
    const bool mayLack = presence == Presence::EachOptional || (presence == Presence::IfProduced && i == 0);
    std::optional<PlotSeries::Series> s = mayLack ? TryRead(find, values[i]) : find(values[i]);
    if (!s) {
      if (presence == Presence::IfProduced)
        return {}; // the first is not there: the family was not produced
      continue;
    }
    s->look.color = colorOf(static_cast<int>(i));
    series.push_back(std::move(*s));
  }
  return series;
}

// One series per multiplicity class, in the colour of the class: for what the task writes per class only (the spectra,
// whose union nobody computes).
template <class Find>
std::vector<PlotSeries::Series> ByClass(const std::string& fileName, const std::string& scheme, Find find, Presence presence)
{
  return Each(PlotSeries::Intervals(PlotSeries::MultEdges(fileName, scheme)), find, [](int i) { return CanvasManager::ClassColor(i); }, presence);
}

// One series per multiplicity class, in the colour of the class, then the union of the classes in black, as present as
// the classes are ('presence'): the binnings the task wrote (BinningUtils::ClassesAndUnion), so with a single class the
// class alone, which is the union under the same name.
template <class Find>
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
// first one sets the frame, ROOT's default option, the Y range adjusted when the manager writes the canvas. The left
// margin and the Y title offset leave room for labels of five characters: at the defaults (0.14, 1.0) the title ran
// over them on the maps close to 1, the primary fraction and the window efficiency (0.995).
inline std::vector<TH1*> DrawSummary(CanvasManager& canvases, const std::string& name, const std::string& title,
                                     const std::vector<std::string>& path, const std::vector<PlotSeries::Series>& series, bool logY = false)
{
  TCanvas* canvas = canvases.CreateCanvas(name, title, path, CanvasManager::kDefaultWidth, CanvasManager::kDefaultHeight,
                                          CanvasManager::PadMargins{.left = 0.16});
  canvas->SetLogy(logY);
  canvases.SetAutoYRange(canvas);
  canvas->cd();
  const std::vector<TH1*> drawn = PlotSeries::Draw(series, "");
  if (!drawn.empty())
    drawn.front()->GetYaxis()->SetTitleOffset(1.55);
  return drawn;
}
} // namespace Detail

// The map of one particle at one binning, as present as 'presence' asks (PlotSeries::kCorrectionMaps): one series per
// multiplicity class, then the union of the classes in black; the union alone for a map of the union alone.
inline std::vector<PlotSeries::Series> CorrectionSeries(const std::string& fileName, const std::string& scheme, const std::string& particle,
                                                        IONames::CorrectionMap map, IONames::SpectrumBinning binning,
                                                        Presence presence)
{
  auto find = [&](const AnalysisStructures::Range& mult) { return PlotSeries::CorrectionMap(fileName, particle, map, mult, binning, scheme); };
  if (PlotSeries::RowOf(map).unionOnly)
    return Detail::Each(PlotSeries::Intervals(BinningUtils::Whole(PlotSeries::MultEdges(fileName, scheme))), find, [](int) { return CanvasManager::UnionColor(); }, presence);
  return Detail::ByClassAndUnion(fileName, scheme, find, presence);
}

// MCCorrectionTask's summaries: for each particle the file records, each map and each binning it has, the classes
// overlaid on one canvas.
inline void MCCorrections(CanvasManager& canvases, const std::string& fileName, const std::string& scheme)
{
  using IONames::SpectrumBinning;
  for (const std::string& particle : PlotSeries::CorrectionParticles(fileName, scheme))
    for (const PlotSeries::CorrectionMapRow& row : PlotSeries::kCorrectionMaps) {
      auto draw = [&](SpectrumBinning binning, Presence presence, const std::string& title) {
        const std::vector<PlotSeries::Series> series = CorrectionSeries(fileName, scheme, particle, row.map, binning, presence);
        if (!series.empty())
          Detail::DrawSummary(canvases, IONames::CorrectionSummaryCanvas(particle, row.map, binning), title,
                              IONames::CorrectionSummaryPath(scheme, row.map, binning), series);
      };
      draw(SpectrumBinning::Analysis, row.analysis, std::format("{} {}", particle, row.title));
      if (row.source)
        draw(SpectrumBinning::Source, *row.source, std::format("{} {} (Source Binning)", particle, row.sourceTitle));
    }
}

// The purity of one key at one binning, as present as 'presence' asks: one series per multiplicity class, then the
// union of the classes in black.
inline std::vector<PlotSeries::Series> PuritySeries(const std::string& fileName, const std::string& scheme, const std::string& purityKey,
                                                    IONames::SpectrumBinning binning, Presence presence)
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
    auto draw = [&](SpectrumBinning binning, Presence presence, const std::string& title) {
      const std::vector<PlotSeries::Series> series = PuritySeries(fileName, scheme, key, binning, presence);
      if (!series.empty())
        Detail::DrawSummary(canvases, IONames::PuritySummaryCanvas(key, binning), title, IONames::SummaryPath(scheme, binning), series);
    };
    draw(SpectrumBinning::Analysis, Presence::Required, std::format("{} Purity{}", key, counted ? " (as counted)" : ""));
    draw(SpectrumBinning::Source, Presence::IfProduced, std::format("{} Purity (source binning)", key));
    if (counted) {
      using IONames::CorrectionMap;
      Detail::DrawSummary(canvases, IONames::CorrectionSummaryCanvas(IONames::kPionParticle, CorrectionMap::WindowEfficiency),
                          std::format("{} n#sigma Window Efficiency (data)", IONames::kPionParticle),
                          IONames::CorrectionSummaryPath(scheme, CorrectionMap::WindowEfficiency),
                          CorrectionSeries(fileName, scheme, IONames::kPionParticle, CorrectionMap::WindowEfficiency, SpectrumBinning::Analysis,
                                           Presence::Required));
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
// their legend, titled by their label (yield_ratios' "label"), which is the Y title the task gave the ratio, not
// recorded twice.
inline void Correlations(CanvasManager& canvases, const std::string& fileName, const std::string& scheme, const std::string& section)
{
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
                                                        std::format("Ratio Mult Trend {}", measured.front().hist->GetYaxis()->GetTitle()),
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
// and its provenance (PlotSeries::CreatePlotFile).
// The directory is that of one input, which its .root records: saved again from the same file, the images the previous
// save wrote (its canvases) are removed first, so that the directory holds the current summaries and only them, a
// canvas the file no longer has included; asked of another file with the same stem, it stops, rather than mix the two.
// A file there that is not a plot written here is refused (PlotSeries::RequireReplaceablePlot). Nothing else in the
// directory is touched.
inline void Save(const CanvasManager& canvases, const std::string& fileName, const PlotSeries::Where& where, const std::string& outDir,
                 const std::string& recipe)
{
  std::string name = std::format("{}_{}", std::filesystem::path(fileName).stem().string(), where.scheme);
  if (!where.section.empty())
    name += "_" + where.section;
  const std::string dir = std::format("{}/{}", outDir, name);
  const std::string rootName = std::format("{}/{}.root", dir, name);
  const std::string input = PlotSeries::Canonical(fileName);

  std::vector<std::string> previous;
  if (const std::unique_ptr<TFile> existing = PlotSeries::RequireReplaceablePlot(rootName, "PlotSummaries::Save")) {
    const std::map<std::string, std::string> facts = RootIO::ReadProvenance(existing.get(), PlotSeries::kPlotOwner);
    if (const auto from = facts.find("input"); from == facts.end() || from->second != input)
      throw std::runtime_error(std::format("[FATAL] PlotSummaries::Save: '{}' holds the summaries of '{}', not of '{}'; choose another --out.", dir,
                                           from == facts.end() ? "a file it does not record" : from->second, input));
    Detail::CanvasNames(existing.get(), previous);
  }

  RootIO::CreateDirectoriesOrThrow(dir, "PlotSummaries::Save");
  std::unique_ptr<TFile> out = PlotSeries::CreatePlotFile(rootName, recipe, "PlotSummaries::Save", {{"input", input}});
  for (const std::string& canvas : previous)
    for (const std::string& format : PlotSeries::kPlotFormats)
      std::filesystem::remove(std::format("{}/{}.{}", dir, canvas, format));
  for (const std::string& format : PlotSeries::kPlotFormats)
    canvases.ExportAll(dir, format);
  canvases.WriteAll(out.get());
  PlotSeries::CopyInputProvenance(out.get(), fileName, where, "input");
  out->Close();
}

} // namespace PlotSummaries
