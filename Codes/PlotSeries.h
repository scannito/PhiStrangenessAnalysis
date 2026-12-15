#pragma once

#include "AnalysisStructures.h"
#include "BinningUtils.h"
#include "CanvasManager.h"
#include "HistogramUtils.h"
#include "IONames.h"
#include "Logger.h"
#include "RootIOHelpers.h"
#include "RunEnvironment.h"

#include "TCanvas.h"
#include "TF1.h"
#include "TFile.h"
#include "TH1.h"
#include "TNamed.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <format>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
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
// The narrowest of them: the file is the right one, found at its scheme, section and class, and the object asked for is
// not in it. For a family a task writes only when asked this means "not produced" (PlotSummaries), where a missing
// stamp, table or interval means a file of another kind or of another time.
struct ObjectNotInFile : NotInFiles {
  using NotInFiles::NotInFiles;
};

// An interval of a binning (multiplicity, pT), by its edges as the stamps have them.
using AnalysisStructures::Range;

// What a series is, in words, for the legend. The file is the origins'.
struct Facts {
  std::optional<std::string> kind, species, dy, mult, binning;
};
using Fact = std::optional<std::string> Facts::*;
// The facts by name, in the order a legend reads them (what it is, of what, where): AutoLabels' order.
inline constexpr std::pair<std::string_view, Fact> kFacts[] = {
  {"kind", &Facts::kind},
  {"species", &Facts::species},
  {"dy", &Facts::dy},
  {"mult", &Facts::mult},
  {"binning", &Facts::binning}};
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
// The marker shapes, each filled and open (TAttMarker: ROOT's numbering pairs them by no rule, 20/24 but 33/27); the
// first filled one is the marker of a series that is given none.
struct Shape {
  int filled, open;
};
inline constexpr Shape kShapes[] = {{20, 24}, {21, 25}, {33, 27}, {34, 28}, {29, 30}, {22, 26}, {23, 32}};
inline constexpr std::size_t kDiamondShape = 2; // kShapes[kDiamondShape]
// A diamond looks smaller than a circle or a square of the same size: drawn larger by this much, the 2.0 against 1.4 of
// the owner's ratio plots (26 October 2026).
inline constexpr double kDiamondScale = 2.0 / 1.4;
struct Series {
  std::shared_ptr<TH1> hist;      // detached, as read: a non-finite bin stays non-finite
  std::vector<Origin> origins;    // one when read, both operands' after Ratio or Sum
  std::string label;              // the legend's text when the composition gives one; made from the facts otherwise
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

// A file by what it is, not by how its path is spelled (Plots/a.root and ./Plots/a.root are one file).
inline std::string Canonical(const std::string& fileName)
{
  std::error_code ec;
  const std::filesystem::path path = std::filesystem::weakly_canonical(fileName, ec);
  if (ec)
    throw std::runtime_error(std::format("[FATAL] PlotSeries: '{}' cannot be resolved to a path: {}.", fileName, ec.message()));
  return path.string();
}

namespace Detail
{
inline std::map<std::string, std::weak_ptr<TFile>>& OpenFiles()
{
  static std::map<std::string, std::weak_ptr<TFile>> open;
  return open;
}

} // namespace Detail

// When a scheme of a file was produced, and from which commit, as its provenance records them: what a catalog lists and
// a description says of each input, so that a plot says how current its inputs are. Empty when not recorded (a file
// written before the records).
struct Produced {
  std::string at, commit;
};

namespace Detail
{
// When and from which commit what is at 'path', below 'scheme', was produced (RootIO::ProvenanceOwner).
inline Produced ProducedOf(TDirectory* file, const std::string& scheme, const std::string& path)
{
  const std::map<std::string, std::string> facts = RootIO::ReadProvenance(file, RootIO::ProvenanceOwner(file, scheme, path));
  auto fact = [&](const std::string& key) {
    const auto it = facts.find(key);
    return it == facts.end() ? std::string() : it->second;
  };
  return {.at = fact(RootIO::kProvenanceProducedAt), .commit = fact(RunEnvironment::kGitCommit)};
}
inline Produced ProducedOf(const Origin& o) { return ProducedOf(o.file.get(), o.scheme, o.path); }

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

// The directories of 'base' that satisfy 'accept': the schemes of a file, the sections of a scheme, the species of a
// section.
template <class Accept>
std::vector<TDirectory*> Dirs(TDirectory* base, Accept accept)
{
  std::vector<TDirectory*> found;
  if (base && base->GetListOfKeys())
    for (TObject* key : *base->GetListOfKeys())
      if (TDirectory* dir = base->GetDirectory(key->GetName()); dir && accept(dir))
        found.push_back(dir);
  return found;
}
inline std::vector<std::string> Names(const std::vector<TDirectory*>& dirs)
{
  std::vector<std::string> names;
  for (TDirectory* dir : dirs)
    names.emplace_back(dir->GetName());
  return names;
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
  const std::vector<TDirectory*> found = Dirs(base, accept);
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

// The object under 'path', of class T (RootIO::TryGetUnique, which stops on another class). Absent is ObjectNotInFile:
// the request names what the file does not have.
template <class T>
inline std::unique_ptr<T> Get(TFile* file, const std::string& fileName, const std::string& path)
{
  if (auto obj = RootIO::TryGetUnique<T>(file, path, "PlotSeries"))
    return obj;
  throw ObjectNotInFile(std::format("[FATAL] PlotSeries: no object '{}' in '{}'.", path, fileName));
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
                .origins = {Origin{.file = file, .fileName = fileName, .path = path, .scheme = scheme, .speciesPaths = std::move(speciesPaths)}}};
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

// The bins of a series that cannot be drawn or combined as numbers: counted from its histogram, whatever was done to it.
inline int NonFiniteBins(const Series& s) { return Detail::CountNonFinite(s.hist.get()); }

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
  if (num.empty() || den.empty())
    throw std::runtime_error("[FATAL] PlotSeries::SpeciesRatio: a side of the ratio names no species.");
  const Detail::Located at = Detail::Locate(fileName, where, dy);
  // Every species of both sides: their ptAssoc stamps are what the ratio was integrated over.
  std::vector<std::string> speciesPaths;
  for (const auto* side : {&num, &den})
    for (const std::string& species : *side)
      speciesPaths.push_back(Detail::SpeciesPath(at, species, fileName));
  Series s = Detail::Read(at.file, fileName,
                          RootIO::ObjectPath(IONames::RatiosPath(at.schemeDir->GetName(), at.sectionDir->GetName()),
                                             IONames::ParticleRatio(IONames::RatioSide(num), IONames::RatioSide(den), dy, kind)),
                          at.schemeDir->GetName(), std::move(speciesPaths));
  s.x = OnX::Multiplicity;
  s.facts = {.kind = kind == TrendKind::Extrapolated ? "species ratio, extrapolated" : "species ratio, measured",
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

// How present a family of series is in a file, as its task writes it: always (Required); every one or none, by the
// first, for what it writes only when asked (IfProduced); each one only where it could be computed (EachOptional).
enum class Presence { Required,
                      IfProduced,
                      EachOptional };

// A correction map in words, one row per map (IONames spells its names): its name in a specification, its series' fact
// in a legend, the titles of its summary canvases (the source binning's with " (Source Binning)" after it), and what
// MCCorrectionTask writes of it, which its summary requires: at the analysis binning, at the source binning (none: the
// map has none), and whether it is of the union of the classes alone. These last three restate the writer, so a change
// to what MCCorrectionTask writes is a change here:
// - efficiency and signal loss: always at the analysis binning, at the source one with 'rebinning_pt';
// - signal loss over event loss: not where the event loss is zero, in a class or in the union;
// - window efficiency and primary fraction: the pion's, when asked ('nsigma_window', 'primary_fraction'), at the
//   analysis binning alone; the primary fraction multiplicity-integrated, written once under the union's name.
// The name in a specification is its own, not derived from the words of the legend: rewording a legend must not rename
// a key that saved specifications use.
struct CorrectionMapRow {
  IONames::CorrectionMap map;
  std::string_view key, fact, title, sourceTitle;
  Presence analysis;
  std::optional<Presence> source;
  bool unionOnly{false};
};
inline constexpr CorrectionMapRow kCorrectionMaps[] = {
  {IONames::CorrectionMap::Efficiency, "efficiency", "efficiency", "Acceptance x Efficiency", "Efficiency", Presence::Required, Presence::IfProduced},
  {IONames::CorrectionMap::SignalLoss, "signal_loss", "signal loss", "Signal Loss", "Signal Loss", Presence::Required, Presence::IfProduced},
  {IONames::CorrectionMap::SignalLossOverEventLoss, "signal_loss_over_event_loss", "signal loss over event loss", "Signal Loss / Event Loss",
   "Signal Loss / Event Loss", Presence::EachOptional, Presence::EachOptional},
  {IONames::CorrectionMap::WindowEfficiency, "window_efficiency", "window efficiency", "n#sigma Window Efficiency (MC)", "", Presence::IfProduced, std::nullopt},
  {IONames::CorrectionMap::PrimaryFraction, "primary_fraction", "primary fraction", "Primary Fraction (MC)", "", Presence::IfProduced, std::nullopt, true}};
// The rows are in the order of the enum, so that RowOf can index them; RowOf is a switch, so that a map added to the enum
// without a row here is a -Wswitch warning when the code is compiled, not a map the summaries skip in silence.
static_assert([] {
  for (std::size_t i = 0; i < std::size(kCorrectionMaps); ++i)
    if (kCorrectionMaps[i].map != static_cast<IONames::CorrectionMap>(i))
      return false;
  return true;
}());
inline const CorrectionMapRow& RowOf(IONames::CorrectionMap map)
{
  using IONames::CorrectionMap;
  switch (map) {
    case CorrectionMap::Efficiency:
    case CorrectionMap::SignalLoss:
    case CorrectionMap::SignalLossOverEventLoss:
    case CorrectionMap::WindowEfficiency:
    case CorrectionMap::PrimaryFraction:
      return kCorrectionMaps[static_cast<std::size_t>(map)];
  }
  throw std::logic_error(std::format("[FATAL] PlotSeries: CorrectionMap {} has no row in kCorrectionMaps.", static_cast<int>(map)));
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
  s.facts = {.kind = std::string(RowOf(map).fact), .species = particle, .mult = Detail::MultFact(where.multEdges, where.multBin), .binning = Detail::BinningFact(binning)};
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

// -----------------------------------------------------------------------------
// What a file holds
// -----------------------------------------------------------------------------
namespace Detail
{
// A table of what a file holds (IONames::kCorrectionParticles...), its rows: absent, the file is of another kind or was
// written before the table existed.
template <class Table>
std::vector<typename Table::Row> Records(TDirectory* dir, const Table& table, const std::string& fileName)
{
  if (auto rows = RootIO::ReadTable(dir, table))
    return *rows;
  throw NotInFiles(std::format("[FATAL] PlotSeries: '{}' has no '{}' in '{}': written before {} recorded it, or by another task.",
                               fileName, table.name, dir->GetPath(), table.writer));
}
} // namespace Detail

// Which scheme and section of a file a request reads. The Where given is the request: a field left empty means
// "the only one the file has", which is how one is usually asked ({}). The Where returned is the same request with the
// actual names written in, found in the file and checked: {} gives {"MoreFullDifferential", "Extract1D"} for a spectra
// file, {"MoreFullDifferential", ""} for a file with no sections (purity, corrections, phi fits). It stops where the
// finders would: a name the file does not have, or an empty field when the file has more than one to choose from; and
// on a section asked of a file that has none. The finders resolve a request the same way but keep the names to
// themselves; this is for whoever must know them (to name what it writes, or to record what was read). One type for
// both, so that the answer can be passed on as a request.
inline Where Resolve(const std::string& fileName, const Where& where = {})
{
  const Detail::Located at = Detail::LocateScheme(fileName, where.scheme);
  if (Detail::Dirs(at.schemeDir, IONames::IsSectionDir).empty()) {
    if (!where.section.empty())
      throw NotInFiles(std::format("[FATAL] PlotSeries: scheme '{}' of '{}' has no sections; section '{}' means nothing in it.",
                                   at.schemeDir->GetName(), fileName, where.section));
    return {at.schemeDir->GetName(), ""};
  }
  return {at.schemeDir->GetName(), Detail::Section(at.schemeDir, where.section, fileName)->GetName()};
}

// The sections of a scheme of a spectra file (Extract1D, Extract2D): none in a file of another kind.
inline std::vector<std::string> Sections(const std::string& fileName, const std::string& scheme = "")
{
  return Detail::Names(Detail::Dirs(Detail::LocateScheme(fileName, scheme).schemeDir, IONames::IsSectionDir));
}
// The species of a section: its directories that hold spectra or trends.
inline std::vector<std::string> SpeciesIn(const std::string& fileName, const Where& where = {})
{
  return Detail::Names(Detail::Dirs(Detail::LocateSection(fileName, where).sectionDir, IONames::IsSpeciesDir));
}
// The |dy| limits of a section, as the correlation task recorded them.
inline std::vector<double> DeltaYLimits(const std::string& fileName, const Where& where = {})
{
  return Detail::Records(Detail::LocateSection(fileName, where).sectionDir, IONames::kDeltaYLimits, fileName);
}
// The species ratios of a section, the species of each side, as the correlation task recorded them.
using SpeciesRatioRow = std::remove_cvref_t<decltype(IONames::kSpeciesRatios)>::Row;
inline std::vector<SpeciesRatioRow> SpeciesRatios(const std::string& fileName, const Where& where = {})
{
  return Detail::Records(Detail::LocateSection(fileName, where).sectionDir, IONames::kSpeciesRatios, fileName);
}

// The particles a corrections file holds maps of, as MCCorrectionTask recorded them.
inline std::vector<std::string> CorrectionParticles(const std::string& fileName, const std::string& scheme = "")
{
  return Detail::Records(Detail::LocateScheme(fileName, scheme).schemeDir, IONames::kCorrectionParticles, fileName);
}
// The purity keys a purity file holds spectra of, as DataCorrectionTask recorded them.
inline std::vector<std::string> PurityKeys(const std::string& fileName, const std::string& scheme = "")
{
  return Detail::Records(Detail::LocateScheme(fileName, scheme).schemeDir, IONames::kPurityKeys, fileName);
}

// The multiplicity binning of a scheme, from its stamp, and its classes as intervals: what a plot of one curve per
// class iterates over.
inline std::vector<double> MultEdges(const std::string& fileName, const std::string& scheme = "")
{
  return Detail::MultBinning(Detail::LocateScheme(fileName, scheme).schemeDir, fileName);
}
inline std::vector<Range> Intervals(std::span<const double> edges)
{
  std::vector<Range> intervals;
  for (int bin : BinningUtils::BinIndices(edges))
    intervals.push_back({edges[bin], edges[bin + 1]});
  return intervals;
}
// Which task wrote a file, told by what its scheme records: the particles of a corrections file, the purity keys of a
// purity file, the sections of a spectra file, the phi pT stamp of the phi fit file (the one file without sections that
// stamps it in its scheme). Not by the directories of fits: a purity file has them too, and one without its records
// would be taken for the phi fit file.
enum class FileKind { Corrections,
                      Purity,
                      Spectra,
                      PhiFits };
inline std::string_view Name(FileKind kind)
{
  switch (kind) {
    case FileKind::Corrections:
      return "corrections";
    case FileKind::Purity:
      return "purity";
    case FileKind::Spectra:
      return "spectra";
    case FileKind::PhiFits:
      return "phi_fits";
  }
  throw std::logic_error("[FATAL] PlotSeries: a kind of file with no name.");
}
inline FileKind KindOf(const std::string& fileName, const std::string& scheme = "")
{
  const Detail::Located at = Detail::LocateScheme(fileName, scheme);
  if (RootIO::ReadTable(at.schemeDir, IONames::kCorrectionParticles))
    return FileKind::Corrections;
  if (RootIO::ReadTable(at.schemeDir, IONames::kPurityKeys))
    return FileKind::Purity;
  if (!Detail::Dirs(at.schemeDir, IONames::IsSectionDir).empty())
    return FileKind::Spectra;
  if (!RootIO::ReadBinningStamp(at.schemeDir, RootIO::kStampPtPhi, fileName).empty())
    return FileKind::PhiFits;
  // phi_fit_task: PhiFitTask's kName, which this header cannot include (the same as IONames::Table::writer).
  throw NotInFiles(std::format(
    "[FATAL] PlotSeries: scheme '{}' of '{}' records none of what tells the task that wrote it: '{}' ({}), '{}' ({}), "
    "a section (the correlation tasks), '{}' (phi_fit_task). Not a file of these tasks, or one written before they "
    "recorded what it holds: re-run the task that wrote it.",
    at.schemeDir->GetName(), fileName, IONames::kCorrectionParticles.name, IONames::kCorrectionParticles.writer, IONames::kPurityKeys.name,
    IONames::kPurityKeys.writer, RootIO::kStampPtPhi));
}

// An object of a file the framework did not write (a preliminary, a reference): by its path, and with no stamp, so that
// only its X axis can be checked against another series.
inline Series Object(const std::string& fileName, const std::string& path)
{
  Series s = Detail::Read(Detail::Open(fileName), fileName, path, "", {});
  s.facts = {.kind = path};
  return s;
}

// What a file holds, for whoever asks for a plot of it: per binning scheme, the task that wrote it, its multiplicity
// classes, and what its finders take (the particles of a corrections file, the purity keys of a purity file, the
// sections of a spectra file with their species, |dy| limits and species ratios, the pT bins of the phi fits), with
// when and by what it was made. Built by the same functions the finders resolve through, so it lists exactly what a
// request can name.
struct Catalog {
  struct Section {
    std::string name;
    std::vector<std::string> species;
    std::vector<double> deltaYLimits;
    std::vector<SpeciesRatioRow> speciesRatios;
    Produced produced; // from its provenance (RootIO::ProvenanceOwner)
  };
  struct Scheme {
    std::string name;
    FileKind kind;
    std::vector<Range> classes;
    std::optional<Range> classesUnion;   // a purity or corrections file with more than one class
    std::vector<Range> ptIntervals;      // the phi fit file: the pT bins of its fits
    std::vector<std::string> particles;  // a corrections file
    std::vector<std::string> purityKeys; // a purity file
    std::vector<Section> sections;       // a spectra file
    std::optional<Produced> produced;    // from its provenance; a spectra file's is per section
  };
  std::string fileName;
  std::vector<Scheme> schemes;
};

inline Catalog ReadCatalog(const std::string& fileName)
{
  auto file = Detail::Open(fileName);
  Catalog catalog{.fileName = fileName};
  for (TDirectory* schemeDir : Detail::Dirs(file.get(), RootIO::IsSchemeDir)) {
    const std::string name = schemeDir->GetName();
    const std::vector<double> multEdges = Detail::MultBinning(schemeDir, fileName);
    Catalog::Scheme scheme{.name = name, .kind = KindOf(fileName, name), .classes = Intervals(multEdges)};
    if (scheme.kind != FileKind::Spectra)
      scheme.produced = Detail::ProducedOf(file.get(), name, name);
    switch (scheme.kind) {
      case FileKind::Corrections:
      case FileKind::Purity:
        // The union of the classes, where the task wrote one: the binning ClassesAndUnion adds after the classes, the
        // one MultClassOrUnion accepts.
        if (const std::vector<std::vector<double>> binnings = BinningUtils::ClassesAndUnion(multEdges); binnings.size() > 1)
          scheme.classesUnion = Intervals(binnings.back()).front();
        if (scheme.kind == FileKind::Corrections)
          scheme.particles = CorrectionParticles(fileName, name);
        else
          scheme.purityKeys = PurityKeys(fileName, name);
        break;
      case FileKind::PhiFits:
        scheme.ptIntervals = Intervals(Detail::StampedBinning(schemeDir, RootIO::kStampPtPhi, fileName));
        break;
      case FileKind::Spectra:
        for (const std::string& section : Sections(fileName, name)) {
          const Where where{name, section};
          scheme.sections.push_back({.name = section, .species = SpeciesIn(fileName, where), .deltaYLimits = DeltaYLimits(fileName, where), .speciesRatios = SpeciesRatios(fileName, where), .produced = Detail::ProducedOf(file.get(), name, std::format("{}/{}", name, section))});
        }
        break;
    }
    catalog.schemes.push_back(std::move(scheme));
  }
  if (catalog.schemes.empty())
    throw NotInFiles(std::format("[FATAL] PlotSeries: '{}' holds no binning scheme the framework wrote.", fileName));
  return catalog;
}

// -----------------------------------------------------------------------------
// Comparing and combining
// -----------------------------------------------------------------------------
// What two series disagree on: the stamps that differ and those that could not be checked, and their X axes.
struct Comparison {
  std::vector<std::string> binningDiffers; // the stamps and the X axes
  std::vector<std::string> notChecked;
  // What was applied to them (IONames::kAppliedDir) differs: warned, never stopped, since a ratio of spectra with and
  // without a correction, or with two of its methods, is how the correction is measured.
  std::vector<std::string> appliedDiffers;
};

// Series on one plot, or in one ratio, share the quantity on their X axis: each that has one against the first that has
// one (a foreign object, which has none, says nothing either way).
inline void RequireOneQuantityOnX(std::span<const Series> series)
{
  const Series* first = nullptr;
  for (const Series& s : series) {
    if (!s.x)
      continue;
    if (!first)
      first = &s;
    else if (*s.x != *first->x)
      throw std::runtime_error(std::format(
        "[FATAL] PlotSeries: '{}' is against {} and '{}' against {}: one plot, or one ratio, has one "
        "quantity on X.",
        first->origins.front().path, Name(*first->x), s.origins.front().path, Name(*s.x)));
  }
}

// The stamps of the directories the two series were read from (mult and ptPhi of the scheme, ptAssoc of each species
// they share), by RootIO::CompareBinningStamps, what was applied to the spectra of each species they share
// (IONames::kAppliedDir), and their X axes. Only says: RequireCombinable stops on a binning, a plot warns, and what was
// applied is warned by both. The stamps of a combined series are compared through its first origin, whose stamps its
// operands shared (RequireCombinable); what was applied, through every origin.
inline Comparison Compare(const Series& a, const Series& b)
{
  Comparison result;
  const Origin& oa = a.origins.front();
  const Origin& ob = b.origins.front();
  auto check = [&](TDirectory* da, TDirectory* db, const std::string& stamp, const std::string& where) {
    if (!da || !db) {
      result.notChecked.push_back(std::format("{} ({}): a series of a foreign file has no stamp", stamp, where));
      return;
    }
    // One directory of one open file holds one stamp, or none: the same binning either way, nothing to compare.
    if (da == db)
      return;
    const RootIO::StampComparison c =
      RootIO::CompareBinningStamps(da, db, stamp, std::format("'{}'", oa.fileName), std::format("'{}'", ob.fileName));
    if (c.outcome == RootIO::StampComparison::Outcome::NotChecked)
      result.notChecked.push_back(std::format("{} ({}): {}", stamp, where, c.detail));
    else if (c.outcome == RootIO::StampComparison::Outcome::Differs)
      result.binningDiffers.push_back(std::format("{} ({}): {}", stamp, where, c.detail));
  };
  // Every fact of the two directories, by key. One absent from a file was not recorded when it was written (the
  // directory, from 15 December 2026): not checked, as a stamp that is missing. A line already said for another pair of
  // origins is not said again.
  auto once = [](std::vector<std::string>& lines, std::string line) {
    if (std::ranges::find(lines, line) == lines.end())
      lines.push_back(std::move(line));
  };
  auto applied = [&](const Origin& oa, const Origin& ob, TDirectory* da, TDirectory* db, const std::string& where) {
    if (da == db)
      return;
    const std::map<std::string, std::string> fa = RootIO::ReadFacts(da->GetDirectory(IONames::kAppliedDir.c_str()));
    const std::map<std::string, std::string> fb = RootIO::ReadFacts(db->GetDirectory(IONames::kAppliedDir.c_str()));
    std::set<std::string> keys;
    for (const auto& facts : {fa, fb})
      for (const auto& [key, value] : facts)
        keys.insert(key);
    if (keys.empty()) {
      once(result.notChecked, std::format("applied ({}): not recorded in '{}' nor in '{}' (written before the record)", where, oa.fileName, ob.fileName));
      return;
    }
    for (const std::string& key : keys) {
      const auto ia = fa.find(key), ib = fb.find(key);
      if (ia == fa.end() || ib == fb.end())
        once(result.notChecked, std::format("applied {} ({}): not recorded in '{}' (written before the record)", key, where,
                                            ia == fa.end() ? oa.fileName : ob.fileName));
      else if (ia->second != ib->second)
        once(result.appliedDiffers,
             std::format("applied {} ({}): '{}' in '{}', '{}' in '{}'", key, where, ia->second, oa.fileName, ib->second, ob.fileName));
    }
  };
  auto dir = [](const Origin& o, const std::string& path) { return path.empty() ? nullptr : o.file->GetDirectory(path.c_str()); };
  check(dir(oa, oa.scheme), dir(ob, ob.scheme), RootIO::kStampMult, "scheme");
  check(dir(oa, oa.scheme), dir(ob, ob.scheme), RootIO::kStampPtPhi, "scheme");
  for (const std::string& pa : oa.speciesPaths)
    for (const std::string& pb : ob.speciesPaths)
      if (TDirectory* sa = dir(oa, pa), *sb = dir(ob, pb); std::string_view(sa->GetName()) == sb->GetName())
        check(sa, sb, RootIO::kStampPtAssoc, sa->GetName());
  // What was applied, through every origin: the operands of a combined series may differ in it, which was only warned.
  for (const Origin& xa : a.origins)
    for (const Origin& xb : b.origins)
      for (const std::string& pa : xa.speciesPaths)
        for (const std::string& pb : xb.speciesPaths)
          if (TDirectory* sa = dir(xa, pa), *sb = dir(xb, pb); std::string_view(sa->GetName()) == sb->GetName())
            applied(xa, xb, sa, sb, sa->GetName());

  const std::string axes = BinningUtils::Compare(BinningUtils::AxisEdges(a.hist->GetXaxis()), BinningUtils::AxisEdges(b.hist->GetXaxis()),
                                                 oa.fileName, ob.fileName);
  if (!axes.empty())
    result.binningDiffers.push_back(std::format("X axis:\n{}", axes));
  return result;
}

// Dividing or summing two series needs them to describe the same bins: a difference stops the run; a stamp or a record
// that could not be checked, and a difference in what was applied to them (Comparison::appliedDiffers), is warned.
inline void RequireCombinable(const Series& a, const Series& b)
{
  RequireOneQuantityOnX(std::vector<Series>{a, b});
  const Comparison c = Compare(a, b);
  for (const std::string& n : c.notChecked)
    Logger::Warn("PlotSeries: '{}' and '{}', not checked: {}", a.origins.front().path, b.origins.front().path, n);
  for (const std::string& d : c.appliedDiffers)
    Logger::Warn("PlotSeries: '{}' and '{}', combined though they differ: {}", a.origins.front().path, b.origins.front().path, d);
  if (!c.binningDiffers.empty())
    throw std::runtime_error(std::format(
      "[FATAL] PlotSeries: '{}' of '{}' and '{}' of '{}' cannot be combined, their binnings differ:\n{}",
      a.origins.front().path, a.origins.front().fileName, b.origins.front().path,
      b.origins.front().fileName, Logger::Join(c.binningDiffers, "\n")));
}

namespace Detail
{
// A series computed from two: both origins and notes, the facts both share (the kind given), no label, the operation
// noted. 'hist' is detached.
inline Series Combined(const Series& a, const Series& b, std::shared_ptr<TH1> hist, const std::string& kind, const std::string& note)
{
  Series s{.hist = std::move(hist), .origins = a.origins, .notes = a.notes};
  s.origins.insert(s.origins.end(), b.origins.begin(), b.origins.end());
  s.notes.insert(s.notes.end(), b.notes.begin(), b.notes.end());
  s.notes.push_back(note);
  for (const auto& [name, fact] : kFacts)
    s.facts.*fact = a.facts.*fact == b.facts.*fact ? a.facts.*fact : std::nullopt;
  s.facts.kind = kind;
  s.x = a.x ? a.x : b.x; // RequireCombinable has refused two different ones; a foreign operand has none
  return s;
}

// "'path' (file)", how an operation names its operands in the notes.
inline std::string Operand(const Series& s) { return std::format("'{}' ({})", s.origins.front().path, s.origins.front().fileName); }
} // namespace Detail

// num / den, with the option of TH1::Divide stated by the caller, never guessed: "" for independent samples (two
// productions, two years), "B" when each numerator is a subset of the denominator (a closure).
inline Series Ratio(const Series& num, const Series& den, const std::string& divideOption, const std::string& name = "")
{
  RequireCombinable(num, den);
  const std::string ratioName = name.empty() ? std::format("{}_over_{}", num.hist->GetName(), den.hist->GetName()) : name;
  Series ratio = Detail::Combined(num, den,
                                  HistogramUtils::MakeRatioHist(num.hist.get(), den.hist.get(), ratioName, num.hist->GetTitle(), 1.0,
                                                                divideOption.c_str()),
                                  "ratio",
                                  std::format("ratio of {} to {}, Divide option \"{}\"", Detail::Operand(num), Detail::Operand(den),
                                              divideOption));
  // Named after its operands when both have a label, which would otherwise be named by its file.
  if (!num.label.empty() && !den.label.empty())
    ratio.label = std::format("{} / {}", num.label, den.label);
  return ratio;
}

inline Series Sum(const Series& a, const Series& b, const std::string& name = "")
{
  RequireCombinable(a, b);
  std::shared_ptr<TH1> sum = HistogramUtils::CloneDetached(a.hist.get(), name.empty() ? std::format("{}_plus_{}", a.hist->GetName(), b.hist->GetName()) : name);
  sum->Add(b.hist.get());
  return Detail::Combined(a, b, std::move(sum), "sum", std::format("sum of {} and {}", Detail::Operand(a), Detail::Operand(b)));
}

inline Series Scale(const Series& a, double factor)
{
  Series s = a;
  s.hist = HistogramUtils::CloneDetached(a.hist.get(), std::format("{}_x{}", a.hist->GetName(), factor));
  s.hist->Scale(factor);
  s.notes.push_back(std::format("scaled by {}", factor));
  return s;
}

// The relative uncertainty of a series around 1: each bin 1, with error/content as its error. What a systematic band
// is drawn as on a ratio pad, where the series are already divided by the content it belongs to. A bin whose content is
// 0 has no relative uncertainty: it becomes not finite, and is counted, as any other.
inline Series Relative(const Series& a)
{
  Series s = a;
  s.hist = HistogramUtils::CloneDetached(a.hist.get(), std::format("{}_relative", a.hist->GetName()));
  for (int bin = 1; bin <= s.hist->GetNbinsX(); ++bin) {
    const double content = a.hist->GetBinContent(bin);
    s.hist->SetBinContent(bin, 1.0);
    s.hist->SetBinError(bin, content != 0.0 ? a.hist->GetBinError(bin) / std::abs(content) : std::numeric_limits<double>::quiet_NaN());
  }
  s.notes.push_back("relative uncertainty, around 1");
  if (!a.label.empty())
    s.label = a.label + ", relative";
  return s;
}

// -----------------------------------------------------------------------------
// Putting series on a pad, describing them
// -----------------------------------------------------------------------------
namespace Detail
{
// Each series against the first, the reference of a plot, with its position: what Draw warns about and Describe
// reports.
inline std::vector<std::pair<std::size_t, Comparison>> ComparedToFirst(std::span<const Series> series)
{
  std::vector<std::pair<std::size_t, Comparison>> out;
  for (std::size_t i = 1; i < series.size(); ++i)
    out.emplace_back(i, Compare(series.front(), series[i]));
  return out;
}
} // namespace Detail

// Series that must not differ in what was applied to them, where a composition says so (PlotSpec's same_applied: the
// three procedures of OldComparison, where a mix would read the purity as a difference between them): each against the
// first, a difference stops, where elsewhere it is warned. A record absent from a file stays a warning (Draw).
inline void RequireSameApplied(std::span<const Series> series)
{
  std::vector<std::string> lines;
  for (const auto& [i, c] : Detail::ComparedToFirst(series))
    for (const std::string& d : c.appliedDiffers)
      lines.push_back(std::format("series 0 and {}: {}", i, d));
  if (!lines.empty())
    throw std::runtime_error(
      std::format("[FATAL] PlotSeries: these series must not differ in what was applied to them, and they do:\n{}", Logger::Join(lines, "\n")));
}

// Each series on the current pad, the first one without SAME, a styled copy with its non-finite bins left empty (the
// series keeps them); what the series drawn together disagree on is warned here, once. Returns the copies, for a
// legend.
inline std::vector<TH1*> Draw(const std::vector<Series>& series, const std::string& option = "E1")
{
  RequireOneQuantityOnX(series);
  for (const auto& [i, c] : Detail::ComparedToFirst(series)) {
    for (const std::string& d : c.binningDiffers)
      Logger::Warn("PlotSeries: drawn together, and their binnings differ, series 0 and {}: {}", i, d);
    for (const std::string& d : c.appliedDiffers)
      Logger::Warn("PlotSeries: drawn together, and what was applied to them differs, series 0 and {}: {}", i, d);
    for (const std::string& n : c.notChecked)
      Logger::Warn("PlotSeries: drawn together, not checked, series 0 and {}: {}", i, n);
  }
  // An emptied bin is left out only by the options that skip empty bins. Measured on a purity with one NaN bin (3-4 Nov
  // 2026): E, E1 and P leave it out; so does no option at all on a histogram with errors (Sumw2), which ROOT then draws
  // as E; E0 draws a marker at 0, HIST a drop to 0. Other options are refused rather than guessed, for a series that has
  // such a bin.
  std::string bare = option;
  std::erase(bare, ' ');
  std::ranges::transform(bare, bare.begin(), [](unsigned char ch) { return std::toupper(ch); });
  for (const Series& s : series) {
    const bool skipsEmpty = (bare.empty() && s.hist->GetSumw2N() > 0) || bare == "E" || bare == "E1" || bare == "P";
    if (const int nonFinite = NonFiniteBins(s); nonFinite && !skipsEmpty)
      throw std::runtime_error(std::format(
        "[FATAL] PlotSeries::Draw: '{}' has {} non-finite bin(s), which option '{}' would draw at 0; "
        "draw it with E, E1 or P.",
        s.origins.front().path, nonFinite, option));
  }
  std::vector<TH1*> drawn;
  for (std::size_t i = 0; i < series.size(); ++i) {
    std::unique_ptr<TH1> copy = HistogramUtils::CloneDetached(series[i].hist.get(), series[i].hist->GetName());
    for (int bin = 1; bin <= copy->GetNbinsX(); ++bin)
      if (Detail::NonFiniteBin(copy.get(), bin)) {
        copy->SetBinContent(bin, 0.);
        copy->SetBinError(bin, 0.);
      }
    const Look& look = series[i].look;
    TH1* d = CanvasManager::DrawStyledCopy(copy.get(), std::format("{} {}", option, CanvasManager::DrawOption(i)).c_str(),
                                           look.color.value_or(CanvasManager::ClassColor(static_cast<int>(i))),
                                           look.marker.value_or(kShapes[0].filled));
    if (look.markerSize)
      d->SetMarkerSize(*look.markerSize);
    // No statistics box: a plot never wants one, and ROOT's default would draw it when the file is opened elsewhere.
    d->SetStats(false);
    // A curve attached to the series (the fit of an extended spectrum) is drawn with it, in its colour, so that it reads
    // against its own points; its line style is the series' own (which fit it is).
    for (TObject* function : *d->GetListOfFunctions())
      if (auto* curve = dynamic_cast<TF1*>(function)) {
        curve->SetLineColor(d->GetMarkerColor());
        curve->SetLineWidth(2);
      }
    drawn.push_back(d);
  }
  return drawn;
}

// What was resolved, said before drawing: each series, where it comes from (with when and from which commit it was
// produced, RootIO::ProvenanceOwner; a foreign file has no scheme) and what was done to it, and what the series drawn
// together disagree on (DIFFERS) or could not be checked for (NOT checked).
inline std::string Describe(const std::vector<Series>& series, const std::vector<Origin>& inputs)
{
  auto where = [](const Origin& o) {
    if (o.scheme.empty())
      return std::format("{} in {}", o.path, o.fileName);
    const Produced produced = Detail::ProducedOf(o);
    return std::format("{} in {} (produced {}, commit {})", o.path, o.fileName, produced.at.empty() ? "unknown" : produced.at,
                       produced.commit.empty() ? "unknown" : produced.commit);
  };
  std::string out;
  for (std::size_t i = 0; i < inputs.size(); ++i)
    out += std::format("input {}: {}\n", i, where(inputs[i]));
  for (std::size_t i = 0; i < series.size(); ++i) {
    const Series& s = series[i];
    out += std::format("series {}: '{}'\n", i, s.label);
    for (const Origin& o : s.origins)
      out += std::format("  {}\n", where(o));
    for (const std::string& note : s.notes)
      out += std::format("  {}\n", note);
    if (const int nonFinite = NonFiniteBins(s))
      out += std::format("  {} non-finite bin(s), left empty where drawn\n", nonFinite);
  }
  for (const auto& [i, c] : Detail::ComparedToFirst(series)) {
    for (const std::string& d : c.binningDiffers)
      out += std::format("DIFFERS, series 0 and {}: {}\n", i, d);
    for (const std::string& d : c.appliedDiffers)
      out += std::format("DIFFERS, series 0 and {}: {}\n", i, d);
    for (const std::string& n : c.notChecked)
      out += std::format("NOT checked, series 0 and {}: {}\n", i, n);
  }
  return out;
}

// -----------------------------------------------------------------------------
// The legend and the output
// -----------------------------------------------------------------------------
struct LegendText {
  std::string header;              // what every series shares
  std::vector<std::string> labels; // per series, what tells it apart (or the label the composition gave it)
};

// The facts that differ between the series label them; the ones every series has, with the same value, go in the
// header, in the order a reader expects (what it is, of what, where), the file last. A fact some series lack is not
// shared. File names are cut to the part that tells them apart: the words (between '/', '_' and '.') they all start or
// end with are removed. A single series is labelled by its facts alone.
inline LegendText AutoLabels(const std::vector<Series>& series)
{
  auto words = [](const std::string& name) {
    std::vector<std::string> out{""};
    for (char ch : name) {
      if (ch == '/' || ch == '_' || ch == '.')
        out.emplace_back();
      else
        out.back() += ch;
    }
    return out;
  };
  std::vector<std::vector<std::string>> fileWords;
  for (const Series& s : series)
    fileWords.push_back(words(s.origins.front().fileName));
  std::size_t prefix = 0, suffix = 0;
  if (fileWords.size() > 1) {
    const std::size_t shortest = std::ranges::min(fileWords | std::views::transform(std::ranges::size));
    auto sameAt = [&](auto at) { return std::ranges::all_of(fileWords, [&](auto& w) { return at(w) == at(fileWords[0]); }); };
    while (prefix < shortest && sameAt([&](auto& w) { return w[prefix]; }))
      ++prefix;
    while (suffix < shortest - prefix && sameAt([&](auto& w) { return w[w.size() - 1 - suffix]; }))
      ++suffix;
  }

  constexpr std::size_t kFile = std::size(kFacts); // the file, after the facts
  std::vector<std::vector<std::optional<std::string>>> all;
  for (std::size_t i = 0; i < series.size(); ++i) {
    std::vector<std::optional<std::string>> values;
    for (const auto& [name, field] : kFacts)
      values.push_back(series[i].facts.*field);
    std::string kept;
    if (series.size() > 1) { // a file tells series apart: with one series there is nothing to tell
      for (std::size_t w = prefix; w + suffix < fileWords[i].size(); ++w)
        kept += std::format("{}{}", kept.empty() ? "" : "_", fileWords[i][w]);
    }
    values.push_back(kept.empty() ? std::nullopt : std::optional<std::string>(kept));
    all.push_back(std::move(values));
  }
  // A fact every series has, with the same value: the header's. A fact no series has is shared by none.
  auto shared = [&](std::size_t f) {
    return series.size() > 1 && all[0][f] && std::ranges::all_of(all, [&](auto& v) { return v[f] == all[0][f]; });
  };

  LegendText text;
  for (std::size_t f = 0; f < kFile; ++f)
    if (shared(f))
      text.header += std::format("{}{}", text.header.empty() ? "" : ", ", *all[0][f]);
  for (std::size_t i = 0; i < series.size(); ++i) {
    if (!series[i].label.empty()) {
      text.labels.push_back(series[i].label);
      continue;
    }
    std::string label;
    for (std::size_t f = 0; f <= kFile; ++f)
      if (!shared(f) && all[i][f])
        label += std::format("{}{}", label.empty() ? "" : ", ", *all[i][f]);
    text.labels.push_back(label);
  }
  return text;
}

// The owner of a plot's provenance in its .root.
inline const std::string kPlotOwner{"Plot"};

// The formats a plot is exported to, next to its .root.
inline const std::vector<std::string> kPlotFormats{"pdf", "png"};

// The .root of a plot about to be replaced, open for reading; null when there is none yet. Refused: an input of this
// plot (a series still read from it would see it change), and a file that exists and is not a plot written here (no
// plot provenance), which is not overwritten.
inline std::unique_ptr<TFile> RequireReplaceablePlot(const std::string& rootName, const std::string& ctx)
{
  if (const auto open = Detail::OpenFiles().find(Canonical(rootName)); open != Detail::OpenFiles().end() && !open->second.expired())
    throw std::runtime_error(std::format("[FATAL] {}: '{}' is open as an input of this plot.", ctx, rootName));
  if (!std::filesystem::exists(rootName))
    return nullptr;
  std::unique_ptr<TFile> existing(TFile::Open(rootName.c_str(), "READ"));
  if (!existing || RootIO::ReadProvenance(existing.get(), kPlotOwner).empty())
    throw std::runtime_error(std::format(
      "[FATAL] {}: '{}' exists and is not a plot written here; it is not overwritten. Choose another "
      "output.",
      ctx, rootName));
  return existing;
}

// A plot's .root, created with the plot's provenance (the recipe: the composition, the specification or the command, as
// the config_block; when; the code's commit and fingerprint; and the caller's own facts, one each), with no check: for
// a caller that has made it (RequireReplaceablePlot) and read what it needed from the previous file.
inline std::unique_ptr<TFile> CreatePlotFile(const std::string& rootName, const std::string& recipe, const std::string& ctx,
                                             const std::map<std::string, std::string>& facts = {})
{
  std::unique_ptr<TFile> out = RootIO::OpenOrThrow(rootName, "RECREATE", ctx);
  std::map<std::string, std::string> provenance = RootIO::StartProvenance(recipe);
  provenance.insert(facts.begin(), facts.end());
  RootIO::WriteProvenance(out.get(), kPlotOwner, provenance);
  return out;
}

// A plot's .root, checked (RequireReplaceablePlot) and created (CreatePlotFile).
inline std::unique_ptr<TFile> OpenPlotFile(const std::string& rootName, const std::string& recipe, const std::string& ctx,
                                           const std::map<std::string, std::string>& facts = {})
{
  RequireReplaceablePlot(rootName, ctx);
  return CreatePlotFile(rootName, recipe, ctx, facts);
}

// The provenance of what a plot read at 'where' of an input file (RootIO::ProvenanceOwner), copied into the plot's .root
// as 'record'.
inline void CopyInputProvenance(TFile* plotFile, const std::string& fileName, const Where& where, const std::string& record)
{
  const std::shared_ptr<TFile> file = Detail::Open(fileName);
  const std::string path = where.section.empty() ? where.scheme : std::format("{}/{}", where.scheme, where.section);
  RootIO::CopyProvenance(file.get(), RootIO::ProvenanceOwner(file.get(), where.scheme, path), plotFile, kPlotOwner, record, fileName);
}

// The plot kept: 'outBase' with each extension of kPlotFormats, and 'outBase'.root (OpenPlotFile) with the canvas,
// a copy of each series as it was computed (Objects/series<i>, a non-finite bin as it is), and per origin of each series
// its file, its path and its own provenance (RootIO::CopyProvenance); the same for each input that is not a series (a
// fit canvas).
inline void Save(TCanvas* canvas, const std::string& outBase, const std::vector<Series>& series, const std::vector<Origin>& inputs,
                 const std::string& recipe, const std::map<std::string, std::string>& facts = {})
{
  if (const std::filesystem::path dir = std::filesystem::path(outBase).parent_path(); !dir.empty())
    RootIO::CreateDirectoriesOrThrow(dir, "PlotSeries::Save");
  std::unique_ptr<TFile> out = OpenPlotFile(outBase + ".root", recipe, "PlotSeries::Save", facts);
  for (const std::string& format : kPlotFormats)
    canvas->SaveAs(std::format("{}.{}", outBase, format).c_str());
  out->WriteTObject(canvas, canvas->GetName(), "Overwrite");
  auto record = [&](const Origin& o, const std::string& name) {
    RootIO::WriteProvenance(out.get(), kPlotOwner, {{"file", o.fileName}, {"path", o.path}}, name);
    RootIO::CopyProvenance(o.file.get(), RootIO::ProvenanceOwner(o.file.get(), o.scheme, o.path), out.get(), kPlotOwner, std::format("{}_input", name), o.fileName);
  };
  for (std::size_t i = 0; i < inputs.size(); ++i)
    record(inputs[i], std::format("input{}", i));
  for (std::size_t i = 0; i < series.size(); ++i) {
    RootIO::MakePath(out.get(), {"Objects", std::format("series{}", i)})->WriteTObject(series[i].hist.get(), series[i].hist->GetName(), "Overwrite");
    if (!series[i].notes.empty())
      RootIO::WriteProvenance(out.get(), kPlotOwner, {{"operations", Logger::Join(series[i].notes, "\n")}}, std::format("series{}", i));
    for (std::size_t j = 0; j < series[i].origins.size(); ++j)
      record(series[i].origins[j], std::format("series{}_origin{}", i, j));
  }
  out->Close();
}

} // namespace PlotSeries
