#pragma once

#include "AnalysisStructures.h"
#include "BinningUtils.h"
#include "IONames.h"
#include "Logger.h"
#include "RootIOHelpers.h"

#include "TCanvas.h"
#include "TFile.h"
#include "TH1.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <format>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

// The series a plot is made of, found by what they are and never by a name built by hand: the deterministic half of
// the plots. What a series is and where it is read are decided here; a composition only chooses series and how they
// look.
//
// A name is built forward, with the IONames builders and the multiplicity interval found in the file's own
// binning_mult stamp; a missing object stops the run with what was asked and what the file holds (NotInFiles), never a
// series skipped in silence. Each series keeps the directories it was read from (Origin), whose stamps are what two
// series are compared on. The data are kept as read, a non-finite bin included, so that it propagates through a sum or
// a ratio; only the copy that is drawn leaves it empty.
namespace PlotSeries
{

// What was asked is not in the files: a species, a |dy| limit, an interval, a scheme, a section, an object. Its own type
// so that a front end can tell it from a malformed request.
struct NotInFiles : std::runtime_error {
  using std::runtime_error::runtime_error;
};

// An interval of a binning (multiplicity, pT), by its edges as the stamps have them.
using AnalysisStructures::Range;

// What a series is, in words, for the legend. The file is the origins'.
struct Facts {
  std::optional<std::string> kind, species, dy, mult, binning;
};
using Fact = std::optional<std::string> Facts::*;
// The quantity on a series' X axis: two series on one plot, or in one ratio, must share it. A binning that differs can
// be drawn together; a quantity that differs makes the plot meaningless.
enum class OnX { PT,
                 Multiplicity };
inline std::string_view Name(OnX x) { return x == OnX::PT ? "pT" : "multiplicity"; }

// Where a series was read: what its provenance records and what its stamps are compared on.
struct Origin {
  std::shared_ptr<TFile> file; // kept open: the stamps and the provenance are read from it
  std::string fileName;
  std::string path; // of the object in the file
  // The directories whose stamps describe it, by their paths in the file and found again in it when compared: a series
  // keeps no TDirectory, which would outlive its file if it travelled without it.
  std::string scheme;                    // mult and ptPhi; empty for a foreign file
  std::vector<std::string> speciesPaths; // ptAssoc (one for a species, every species of a species ratio)
};

// How a series is drawn, when the composition says so; otherwise the palette by position. Presentation of the
// composition's, like the label, never written into the data.
struct Look {
  std::optional<int> color, marker;
  std::optional<double> markerSize;
};
struct Series {
  std::shared_ptr<TH1> hist;   // detached, as read: a non-finite bin stays non-finite
  std::vector<Origin> origins; // one when read, both operands' after Ratio or Sum
  std::string label;           // the legend's text when the composition gives one; made from the facts otherwise
  int nonFiniteBins{0};
  std::vector<std::string> notes; // what was done to it besides reading it: the operations
  Facts facts;
  Look look;
  std::optional<OnX> x; // none for a foreign object, whose axis says nothing the framework knows
};

// Which spectrum and which yield of a species: the kinds whose objects IONames names.
using IONames::SpectrumKind;
using IONames::TrendKind;

// Where in a PhiAssocSpectra file: the binning scheme and the section (Extract1D, Extract2D); empty means the only one.
struct Where {
  std::string scheme{};
  std::string section{};
};

namespace Detail
{
inline std::map<std::string, std::weak_ptr<TFile>>& OpenFiles()
{
  static std::map<std::string, std::weak_ptr<TFile>> open;
  return open;
}

// A file by what it is, not by how its path is spelled (Plots/a.root and ./Plots/a.root are one file).
inline std::string Canonical(const std::string& fileName)
{
  std::error_code ec;
  const std::filesystem::path path = std::filesystem::weakly_canonical(fileName, ec);
  if (ec)
    throw std::runtime_error(std::format("[FATAL] PlotSeries: '{}' cannot be resolved to a path: {}.", fileName, ec.message()));
  return path.string();
}

// One open file per file, shared by every series read from it.
inline std::shared_ptr<TFile> Open(const std::string& fileName)
{
  std::weak_ptr<TFile>& open = OpenFiles()[Canonical(fileName)];
  if (auto file = open.lock())
    return file;
  std::shared_ptr<TFile> file = RootIO::OpenOrThrow(fileName, "READ", "PlotSeries");
  open = file;
  return file;
}

// The only directory of 'base' that satisfies 'accept', when 'name' is empty; 'name' itself otherwise.
template <class Accept>
TDirectory* PickDir(TDirectory* base, const std::string& name, const std::string& what, const std::string& fileName, Accept accept)
{
  if (!name.empty()) {
    TDirectory* dir = base ? base->GetDirectory(name.c_str()) : nullptr;
    if (!dir)
      throw NotInFiles(std::format("[FATAL] PlotSeries: '{}' has no {} '{}'.", fileName, what, name));
    return dir;
  }
  std::vector<TDirectory*> found;
  if (base && base->GetListOfKeys())
    for (TObject* key : *base->GetListOfKeys())
      if (TDirectory* dir = base->GetDirectory(key->GetName()); dir && accept(dir))
        found.push_back(dir);
  if (found.empty())
    throw NotInFiles(std::format("[FATAL] PlotSeries: '{}' holds no {}.", fileName, what));
  // More than one is a request to complete, not a file that lacks something: name them.
  if (found.size() > 1)
    throw std::runtime_error(std::format("[FATAL] PlotSeries: '{}' holds {} {}s ({}); name the one to read.", fileName, found.size(), what,
                                         Logger::Join(found | std::views::transform([](TDirectory* d) { return d->GetName(); }))));
  return found.front();
}

inline TDirectory* Scheme(TFile* file, const std::string& scheme, const std::string& fileName)
{
  return PickDir(file, scheme, "binning scheme", fileName, RootIO::IsSchemeDir);
}

inline TDirectory* Section(TDirectory* schemeDir, const std::string& section, const std::string& fileName)
{
  return PickDir(schemeDir, section, "section", fileName, IONames::IsSectionDir);
}

inline TDirectory* Species(TDirectory* sectionDir, const std::string& species, const std::string& fileName)
{
  return PickDir(sectionDir, species, "species", fileName, IONames::IsSpeciesDir);
}

// A binning of a scheme, from its stamp: no interval can be looked up in a file without it.
inline std::vector<double> StampedBinning(TDirectory* schemeDir, const std::string& stamp, const std::string& fileName)
{
  std::vector<double> edges = RootIO::ReadBinningStamp(schemeDir, stamp, fileName);
  if (edges.empty())
    throw NotInFiles(std::format(
      "[FATAL] PlotSeries: '{}' carries no '{}' stamp, so no interval of it can be looked up: re-run the "
      "task that wrote it.",
      fileName, stamp));
  return edges;
}
inline std::vector<double> MultBinning(TDirectory* schemeDir, const std::string& fileName)
{
  return StampedBinning(schemeDir, RootIO::kStampMult, fileName);
}

// The index of 'interval' in 'edges' (BinningUtils::FindBinIndex), refused when it is not one of its bins; 'what' names
// the binning in the refusal.
inline int IntervalIndex(std::span<const double> edges, Range interval, std::string_view what, const std::string& fileName)
{
  if (const std::optional<int> bin = BinningUtils::FindBinIndex(edges, interval.min, interval.max))
    return *bin;
  throw NotInFiles(std::format("[FATAL] PlotSeries: {}-{} is not a {} interval of '{}'. Available: {}.", interval.min, interval.max, what, fileName,
                               BinningUtils::BinLabels(edges)));
}
inline int MultIndex(std::span<const double> edges, Range interval, const std::string& fileName)
{
  return IntervalIndex(edges, interval, "multiplicity", fileName);
}
// The pT binning of a particle: the phi's, or a purity key's.
inline int PtIndex(std::span<const double> edges, Range interval, std::string_view particle, const std::string& fileName)
{
  return IntervalIndex(edges, interval, std::format("{} pT", particle), fileName);
}
// The binning a multiplicity interval is a bin of, and its index there: a class of the scheme's binning 'classes', or
// the union of the classes, which the tasks that write one (DataCorrectionTask, MCCorrectionTask) name as a binning of
// one class (BinningUtils::ClassesAndUnion). With a single class the two are one, under one name.
inline std::pair<std::vector<double>, int> MultClassOrUnion(std::span<const double> classes, Range mult, const std::string& fileName)
{
  for (std::vector<double>& binning : BinningUtils::ClassesAndUnion(classes))
    if (const std::optional<int> bin = BinningUtils::FindBinIndex(binning, mult.min, mult.max))
      return {std::move(binning), *bin};
  throw NotInFiles(std::format(
    "[FATAL] PlotSeries: {}-{} is neither a multiplicity class of '{}' nor the union of its classes. "
    "Classes: {}.",
    mult.min, mult.max, fileName, BinningUtils::BinLabels(classes)));
}
// A bin that cannot be drawn or combined as a number: its content or its error is not finite.
inline bool NonFiniteBin(const TH1* h, int bin) { return !std::isfinite(h->GetBinContent(bin)) || !std::isfinite(h->GetBinError(bin)); }
inline int CountNonFinite(const TH1* h)
{
  int n = 0;
  for (int bin = 1; bin <= h->GetNbinsX(); ++bin)
    n += NonFiniteBin(h, bin);
  return n;
}

// A file opened at a binning scheme (the only one when none is named) and, for a PhiAssocSpectra file, at a section.
struct Located {
  std::shared_ptr<TFile> file;
  TDirectory* schemeDir{nullptr};
  TDirectory* sectionDir{nullptr};
};
inline Located LocateScheme(const std::string& fileName, const std::string& scheme)
{
  Located at{.file = Open(fileName)};
  at.schemeDir = Scheme(at.file.get(), scheme, fileName);
  return at;
}
inline Located LocateSection(const std::string& fileName, const Where& where)
{
  Located at = LocateScheme(fileName, where.scheme);
  at.sectionDir = Section(at.schemeDir, where.section, fileName);
  return at;
}
// The section must also hold the |dy| limit 'dy', when the limits were recorded (IONames::kDeltaYLimits); a file
// written before they were is left to the missing object.
inline Located Locate(const std::string& fileName, const Where& where, double dy)
{
  const Located at = LocateSection(fileName, where);
  const auto limits = RootIO::ReadTable(at.sectionDir, IONames::kDeltaYLimits);
  if (limits && std::ranges::none_of(*limits, [&](double limit) { return std::abs(limit - dy) <= BinningUtils::kEdgeTolerance; }))
    throw NotInFiles(std::format("[FATAL] PlotSeries: |dy| < {} is not a limit of section '{}' of '{}'. Available: {}.",
                                 dy, at.sectionDir->GetName(), fileName,
                                 Logger::Join(*limits | std::views::transform(BinningUtils::FormatDeltaY))));
  return at;
}

// The path in the file of the directory of a species of the section, which must be there: what an Origin keeps.
inline std::string SpeciesPath(const Located& at, const std::string& species, const std::string& fileName)
{
  return RootIO::ObjectPath(IONames::SectionPath(at.schemeDir->GetName(), at.sectionDir->GetName()),
                            Species(at.sectionDir, species, fileName)->GetName());
}

// The object under 'path', of class T (RootIO::TryGetUnique, which stops on another class). Absent is NotInFiles: the
// request names what the file does not have.
template <class T>
inline std::unique_ptr<T> Get(TFile* file, const std::string& fileName, const std::string& path)
{
  if (auto obj = RootIO::TryGetUnique<T>(file, path, "PlotSeries"))
    return obj;
  throw NotInFiles(std::format("[FATAL] PlotSeries: no object '{}' in '{}'.", path, fileName));
}

// The histogram at 'path', detached and as it is; its non-finite visible bins counted and warned about.
inline Series Read(const std::shared_ptr<TFile>& file, const std::string& fileName, const std::string& path,
                   const std::string& scheme, std::vector<std::string> speciesPaths)
{
  std::shared_ptr<TH1> hist = Get<TH1>(file.get(), fileName, path);

  const int nonFinite = CountNonFinite(hist.get());
  if (nonFinite)
    Logger::Warn("PlotSeries: '{}' in '{}' has {} non-finite bin(s): left empty where drawn, carried through any sum or ratio.",
                 path, fileName, nonFinite);
  return Series{.hist = std::move(hist),
                .origins = {Origin{.file = file, .fileName = fileName, .path = path, .scheme = scheme, .speciesPaths = std::move(speciesPaths)}},
                .nonFiniteBins = nonFinite};
}

inline std::string DyFact(double dy) { return std::format("|#Delta y| < {}", BinningUtils::FormatDeltaY(dy)); }
inline std::string MultFact(std::span<const double> edges, int multBin) { return std::format("{}%", BinningUtils::BinLabel(edges, multBin)); }
inline std::string BinningFact(IONames::SpectrumBinning binning)
{
  return binning == IONames::SpectrumBinning::Source ? "source binning" : "analysis binning";
}

// A file opened at a scheme, and a class of the scheme's binning or the union of its classes (MultClassOrUnion): where
// a purity or a correction map is. The class is the binning and its index, which give the tag of the object's name
// (IONames::MultTag) and the fact of its series (MultFact).
struct LocatedClass {
  Located at;
  std::vector<double> multEdges;
  int multBin{0};
};
inline LocatedClass LocateClassOrUnion(const std::string& fileName, const std::string& scheme, Range mult)
{
  Located at = LocateScheme(fileName, scheme);
  const auto [edges, multBin] = MultClassOrUnion(MultBinning(at.schemeDir, fileName), mult, fileName);
  return {.at = std::move(at), .multEdges = edges, .multBin = multBin};
}
// The path of the purity spectrum of a key in that class.
inline std::string PurityPath(const LocatedClass& where, const std::string& purityKey, IONames::SpectrumBinning binning)
{
  return RootIO::ObjectPath(IONames::SummaryPath(where.at.schemeDir->GetName(), binning),
                            IONames::Purity(purityKey, IONames::MultTag(where.multEdges, where.multBin), binning));
}

} // namespace Detail

// -----------------------------------------------------------------------------
// The series of a PhiAssocSpectra file
// -----------------------------------------------------------------------------
// The spectrum of a species in one multiplicity class, measured or extended (SpectrumKind).
inline Series Spectrum(const std::string& fileName, const std::string& species, double dy, Range mult,
                       SpectrumKind kind = SpectrumKind::Measured, const Where& where = {})
{
  const Detail::Located at = Detail::Locate(fileName, where, dy);
  const std::string speciesPath = Detail::SpeciesPath(at, species, fileName);
  const std::vector<double> edges = Detail::MultBinning(at.schemeDir, fileName);
  const int multBin = Detail::MultIndex(edges, mult, fileName);
  Series s = Detail::Read(at.file, fileName,
                          RootIO::ObjectPath(IONames::SpectraPath(at.schemeDir->GetName(), at.sectionDir->GetName(), species),
                                             IONames::Spectrum(species, dy, edges, multBin, kind)),
                          at.schemeDir->GetName(), {speciesPath});
  s.x = OnX::PT;
  s.facts = {.kind = kind == SpectrumKind::Extended ? "spectrum, extended to pT = 0" : "spectrum", .species = species, .dy = Detail::DyFact(dy), .mult = Detail::MultFact(edges, multBin)};
  return s;
}

// The yield of a species against multiplicity: measured, extrapolated to pT = 0, or the one over the other.
inline Series Trend(const std::string& fileName, const std::string& species, double dy, TrendKind kind = TrendKind::Measured,
                    const Where& where = {})
{
  const Detail::Located at = Detail::Locate(fileName, where, dy);
  const std::string speciesPath = Detail::SpeciesPath(at, species, fileName);
  Series s = Detail::Read(at.file, fileName,
                          RootIO::ObjectPath(IONames::TrendsPath(at.schemeDir->GetName(), at.sectionDir->GetName(), species),
                                             IONames::Trend(species, dy, kind)),
                          at.schemeDir->GetName(), {speciesPath});
  s.x = OnX::Multiplicity;
  s.facts = {.kind = kind == TrendKind::Measured       ? "yield, measured"
                     : kind == TrendKind::Extrapolated ? "yield, extrapolated"
                                                       : "extrapolated over measured yield",
             .species = species,
             .dy = Detail::DyFact(dy)};
  return s;
}

// The ratio of two species' yields, measured or extrapolated, as the correlation task wrote it (yield_ratios): each side
// its species, summed (Λ and anti-Λ), as the section records them (IONames::kSpeciesRatios).
inline Series SpeciesRatio(const std::string& fileName, const std::vector<std::string>& num, const std::vector<std::string>& den,
                           double dy, TrendKind kind = TrendKind::Measured, const Where& where = {})
{
  if (kind == TrendKind::ExtrapOverMeas)
    throw std::runtime_error("[FATAL] PlotSeries::SpeciesRatio: a species ratio is measured or extrapolated.");
  if (num.empty() || den.empty())
    throw std::runtime_error("[FATAL] PlotSeries::SpeciesRatio: a side of the ratio names no species.");
  const Detail::Located at = Detail::Locate(fileName, where, dy);
  const bool extrapolated = kind == TrendKind::Extrapolated;
  const std::string numName = IONames::RatioSide(num), denName = IONames::RatioSide(den);
  // Every species of both sides: their ptAssoc stamps are what the ratio was integrated over.
  std::vector<std::string> speciesPaths;
  for (const auto* side : {&num, &den})
    for (const std::string& species : *side)
      speciesPaths.push_back(Detail::SpeciesPath(at, species, fileName));
  Series s = Detail::Read(at.file, fileName,
                          RootIO::ObjectPath(IONames::RatiosPath(at.schemeDir->GetName(), at.sectionDir->GetName()),
                                             extrapolated ? IONames::ParticleRatioExtrapolated(numName, denName, dy)
                                                          : IONames::ParticleRatioMeasured(numName, denName, dy)),
                          at.schemeDir->GetName(), std::move(speciesPaths));
  s.x = OnX::Multiplicity;
  s.facts = {.kind = extrapolated ? "species ratio, extrapolated" : "species ratio, measured",
             .species = std::format("{}/{}", Logger::Join(num, "+"), Logger::Join(den, "+")),
             .dy = Detail::DyFact(dy)};
  return s;
}

// -----------------------------------------------------------------------------
// The series of a Purity file and of a Corrections file (a scheme, no section)
// -----------------------------------------------------------------------------
// The purity of one multiplicity class, or of the union of the classes (its interval, Detail::MultClassOrUnion).
inline Series Purity(const std::string& fileName, const std::string& purityKey, Range mult,
                     IONames::SpectrumBinning binning = IONames::SpectrumBinning::Analysis, const std::string& scheme = "")
{
  const Detail::LocatedClass where = Detail::LocateClassOrUnion(fileName, scheme, mult);
  Series s = Detail::Read(where.at.file, fileName, Detail::PurityPath(where, purityKey, binning), where.at.schemeDir->GetName(), {});
  s.x = OnX::PT;
  s.facts = {.kind = "purity", .species = purityKey, .mult = Detail::MultFact(where.multEdges, where.multBin), .binning = Detail::BinningFact(binning)};
  return s;
}

// A correction map of one multiplicity class, or of the union of the classes (its interval, Detail::MultClassOrUnion).
inline Series CorrectionMap(const std::string& fileName, const std::string& particle, IONames::CorrectionMap map, Range mult,
                            IONames::SpectrumBinning binning = IONames::SpectrumBinning::Analysis, const std::string& scheme = "")
{
  const Detail::LocatedClass where = Detail::LocateClassOrUnion(fileName, scheme, mult);
  Series s = Detail::Read(where.at.file, fileName,
                          RootIO::ObjectPath(IONames::CorrectionMapPath(where.at.schemeDir->GetName(), map, binning),
                                             IONames::CorrectionMapName(particle, map, IONames::MultTag(where.multEdges, where.multBin), binning)),
                          where.at.schemeDir->GetName(), {});
  s.x = OnX::PT;
  s.facts = {.kind = std::string(IONames::CorrectionMapTitle(map)), .species = particle, .mult = Detail::MultFact(where.multEdges, where.multBin), .binning = Detail::BinningFact(binning)};
  return s;
}

// The mass-fit canvas of one cell, already written by the task that fitted it: not a series, a canvas, kept with where it
// was read so that a plot of it records its input. The cell is named by its intervals (IONames::CellTag), each checked
// against the binning the task fitted, so that a wrong one is NotInFiles with those available.
struct FitCanvas {
  std::unique_ptr<TCanvas> canvas;
  // Keeps the file open, which a canvas drawn from it needs: a pad cloned from it (DrawClonePad) has its frame
  // histograms in the file's directory, and closing the file deleted them, the axes with them (measured 4 November
  // 2026: the grids drawn while the file was closed had no axes).
  Origin origin;
  std::string tag;
};

namespace Detail
{
inline FitCanvas FitAt(const Located& at, const std::string& fileName, const std::string& path, const std::string& tag)
{
  return {.canvas = Get<TCanvas>(at.file.get(), fileName, path),
          .origin = {.file = at.file, .fileName = fileName, .path = path, .scheme = at.schemeDir->GetName()},
          .tag = tag};
}
} // namespace Detail

// A fit of PhiFitTask: a multiplicity class, never the union, and a phi pT interval, both against the scheme's stamps.
// The phi's fits have the analysis binning only.
inline FitCanvas PhiFit(const std::string& fileName, Range mult, Range pt, const std::string& scheme = "")
{
  const Detail::Located at = Detail::LocateScheme(fileName, scheme);
  const std::vector<double> classes = Detail::MultBinning(at.schemeDir, fileName);
  const std::vector<double> ptEdges = Detail::StampedBinning(at.schemeDir, RootIO::kStampPtPhi, fileName);
  const std::string tag = IONames::CellTag(classes, Detail::MultIndex(classes, mult, fileName), ptEdges,
                                           Detail::PtIndex(ptEdges, pt, "phi", fileName));
  return Detail::FitAt(at, fileName, RootIO::ObjectPath(IONames::PhiFitsPath(at.schemeDir->GetName()), IONames::PhiFitCanvas(tag)), tag);
}

// A fit of DataCorrectionTask for a purity key: a multiplicity class or the union of the classes, and a pT interval of
// the key's binning. That binning is not stamped, each key having its own: it is the axis of the key's purity spectrum
// in that class, read for it.
inline FitCanvas PurityFit(const std::string& fileName, const std::string& purityKey, Range mult, Range pt,
                           IONames::SpectrumBinning binning = IONames::SpectrumBinning::Analysis, const std::string& scheme = "")
{
  const Detail::LocatedClass where = Detail::LocateClassOrUnion(fileName, scheme, mult);
  const std::vector<double> ptEdges =
    BinningUtils::AxisEdges(Detail::Get<TH1>(where.at.file.get(), fileName, Detail::PurityPath(where, purityKey, binning))->GetXaxis());
  const std::string tag = IONames::CellTag(where.multEdges, where.multBin, ptEdges,
                                           Detail::PtIndex(ptEdges, pt, purityKey, fileName));
  return Detail::FitAt(where.at, fileName,
                       RootIO::ObjectPath(IONames::PurityFitsPath(where.at.schemeDir->GetName(), purityKey, binning),
                                          IONames::PurityFitCanvas(purityKey, tag, binning)),
                       tag);
}

} // namespace PlotSeries
