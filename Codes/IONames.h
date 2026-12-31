#pragma once

#include "BinningUtils.h"

#include "TDirectory.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <vector>

// The names one task writes and another reads: the contract between writer and reader, hence I/O and
// not "output" (OutputNames until 14 November 2026). The names of the O2Physics files the framework
// reads (AnalysisResults.root: hist_name, base_path_data) are not here: they come from the
// configuration, and change with O2Physics.
//
// The names and the layout of what the correlation tasks write into PhiAssocSpectra.root, the
// names of the files that more than one place in the code spells (the trigger matrices, the
// purities, the projections, the results), and of the directories and objects in them that another
// task looks up (the corrections, the trigger matrices, the purity spectra), with the cell tags they
// are built from and the title form of a cell (CellTitle). The directories of PhiAssocSpectra.root
// are written by CorrelationTaskBase; the object names are built here and
// not where each object is written, so that a reader that looks an object up by what it is builds
// the same string, and a rename is one change. The names shared by every file the framework writes
// - the binning stamps and the provenance directory - and the object of a CCDB file are RootIO's,
// next to the functions that write them.
//
// A multiplicity class is named by its interval ("mult10-15", BinningUtils::BinLabel), never by
// its index: two productions with different binnings then miss each other's objects instead of
// matching on an index that means two intervals (CLAUDE.md, the rule the framework is built on).
namespace IONames
{

// The directories. A scheme (the binning_name) holds one section per engine, each section
// one directory per associated species and one for the cross-species ratios.
inline const std::string kExtract1D{"Extract1D"};
inline const std::string kExtract2D{"Extract2D"};
inline const std::string kSpectraDir{"Spectra"};
inline const std::string kTrendsDir{"Trends"};
inline const std::string kRatiosDir{"Ratios"};
// At the root of a section, next to the species: the relative uncertainty of the per-trigger normalisation, per
// multiplicity class (CorrelationTaskBase::GenerateSpectraAndTrends).
inline const std::string kNormalisationRelError{"h1NormalisationRelError"};
// A section of a scheme, a species in it, and where the species keeps its spectra and trends, and the section its
// cross-species ratios: the layout, spelled here only, for the correlation tasks that write it and the plots that read
// it.
inline std::vector<std::string> SectionPath(const std::string& scheme, const std::string& section) { return {scheme, section}; }
inline std::vector<std::string> SpeciesPath(const std::string& scheme, const std::string& section, const std::string& species)
{
  return {scheme, section, species};
}
inline std::vector<std::string> SpectraPath(const std::string& scheme, const std::string& section, const std::string& species)
{
  return {scheme, section, species, kSpectraDir};
}
inline std::vector<std::string> TrendsPath(const std::string& scheme, const std::string& section, const std::string& species)
{
  return {scheme, section, species, kTrendsDir};
}
inline std::vector<std::string> RatiosPath(const std::string& scheme, const std::string& section) { return {scheme, section, kRatiosDir}; }

// What a file holds, as tables (RootIO::WriteTable), so that a reader with no configuration finds it without parsing
// object names: the particles of a corrections file and the purity keys of a purity file, in the scheme directory; the
// |dy| limits a section was produced with and its species ratios, next to its species. A ratio's sides are their
// species, summed (RatioSide gives the name they make in the ratio's objects); its label is not here: it is the Y title
// of the ratio itself. Each table declares its columns with their types (a row is the value itself for one column), and
// the task to re-run when a file lacks it, for the message: the writer's kName (GetName()), spelled again here because
// IONames is below the tasks and cannot include them, so a task renamed is renamed here too.
template <class... T>
struct Table {
  using Row = std::conditional_t<sizeof...(T) == 1, std::tuple_element_t<0, std::tuple<T...>>, std::tuple<T...>>;
  std::string name;
  std::array<std::string, sizeof...(T)> columns;
  std::string writer;
};
inline const Table<std::string> kCorrectionParticles{"particles", {"particle"}, "mc_correction_task"};
inline const Table<std::string> kPurityKeys{"purity_keys", {"purity_key"}, "data_correction_task"};
inline const Table<double> kDeltaYLimits{"deltaY_limits", {"dy"}, "correlation_task or correlation_wpdg_task"};
inline const Table<std::vector<std::string>, std::vector<std::string>> kSpeciesRatios{"species_ratios", {"numerator", "denominator"}, "correlation_task or correlation_wpdg_task"};

// The files between the fit tasks and CorrelationTask: the name that follows the output prefix.
// Written once here, since the writer and the reader would otherwise each spell it, and a
// configuration key for it would be one more copy to keep equal on both sides (it was one, for
// the purities, until 21 October 2026).
inline const std::string kPhiDataFile{"PhiDataHistograms.root"}; // PhiFitTask -> CorrelationTask
inline const std::string kPurityFile{"Purity.root"};             // DataCorrectionTask -> CorrelationTask, all particles
// The directory of each that holds what the other task reads is SummaryPath, below.
// Whether the input of PhiFitTask weighted the phi online: a TParameter<bool> in its SummaryPath, absent when its input
// had no train configuration. CorrelationTask compares it with the weight of its own pairs, which must be the same for
// the per-trigger yield to be right (CorrelationTaskBase::CheckOnlineCorrections).
inline const std::string kPhiWeightedOnline{"PhiWeightedOnline"};

// What was applied to the spectra of a species: a directory in the species' ({scheme}/{section}/{species}/Applied), one
// fact per correction (RootIO::WriteFacts), written by CorrelationTaskBase from what it applied, not from what the
// configuration asked. PlotSeries::Compare compares every fact the two directories hold, by key, and warns a difference
// without stopping: a ratio of spectra with and without a correction, or with two of its methods, measures it.
// The purity: the purity key the spectra were multiplied by, or kNotApplied (the key, not which Purity.root). The
// feed-down: the two choices it was made with, or kNotApplied.
inline const std::string kAppliedDir{"Applied"};
inline const std::string kAppliedPurity{"purity"};
inline const std::string kAppliedFeedDown{"feed_down"};
inline const std::string kNotApplied{"none"};
// MCCorrectionTask -> the correlation tasks: whether the MC of a corrections file counted only the events with a phi
// (TrainConfig::PhiTriggered), a TParameter<bool> in {binningName}, next to the binning stamp; absent when its inputs had
// no train configuration. corrections_file must be of an MC without it, wtrigger_corrections_file of one with it
// (CorrelationTaskBase::MapFileOf).
inline const std::string kPhiTriggeredMC{"PhiTriggeredMC"};
// The selection the candidates of a particle were counted with online. The pion's, from MCCorrectionTask alone, as
// TrainConfig::WritePionSelection names its facts; the other species' and the phi's, the cuts of TrainConfig::OnlineCuts,
// one TNamed per cut: from MCCorrectionTask and PhiFitTask by particle, from DataCorrectionTask by purity key, of which a
// species can have more than one. The correlation tasks compare them with those of their pairs.
inline std::vector<std::string> OnlineSelectionPath(const std::string& binningName, std::string_view particle)
{
  return {binningName, "OnlineSelection", std::string(particle)};
}
// MCCorrectionTask -> Macros/uploadToCCDB.py: the same selection in the pion's CCDB file the uploader reads (h2EffMapPi.root), next
// to the map, where it refuses a pion map with the n sigma window.
inline const std::string kCcdbPionSelectionDir{"PionSelection"};
// Written by both correlation tasks, CorrelationTask and CorrelationWPDGTask: the results, and the
// projections of one associated particle, which a later run reads back (projection_cache).
inline const std::string kSpectraFile{"PhiAssocSpectra.root"};
inline std::string ProjectionFile(std::string_view particle) { return std::format("Phi{}DataHistograms.root", particle); }

// A result kept also at the binning of its source, when 'rebinning_pt' merged the analysis one (MCCorrectionTask,
// DataCorrectionTask): in a subdirectory of its own, and its canvas named with a suffix.
enum class SpectrumBinning { Analysis,
                             Source };
inline std::string_view BinningSuffix(SpectrumBinning binning) { return binning == SpectrumBinning::Source ? "_sourceBinning" : ""; }
inline std::vector<std::string> SourceBinningPath(std::vector<std::string> path)
{
  path.push_back("SourceBinning");
  return path;
}
// 'path' at a binning: itself for the analysis one, its SourceBinning subdirectory for the source one.
inline std::vector<std::string> BinningPath(std::vector<std::string> path, SpectrumBinning binning)
{
  return binning == SpectrumBinning::Source ? SourceBinningPath(std::move(path)) : path;
}
// The directory, below the binning_name, of what PhiFitTask and DataCorrectionTask write for CorrelationTask to read
// (declared with kPhiDataFile and kPurityFile above).
inline const std::string kSummaryDir{"Summary"};
inline std::vector<std::string> SummaryPath(const std::string& binningName, SpectrumBinning binning = SpectrumBinning::Analysis)
{
  return BinningPath({binningName, kSummaryDir}, binning);
}

// A section is the directory of one of the two engines (a binning scheme is RootIO::IsSchemeDir).
inline bool IsSectionDir(TDirectory* dir) { return dir && (dir->GetName() == kExtract1D || dir->GetName() == kExtract2D); }

// A species directory of a section is one that holds per-species results, which is what
// tells it from the Ratios sibling. Recognised by what it contains and not by excluding the
// names of everything it is not: that exclusion would need a new entry the first time
// another sibling appears (systematics, QA), and whoever added it would have no reason to
// look here.
inline bool IsSpeciesDir(TDirectory* dir)
{
  return dir && (dir->GetDirectory(kTrendsDir.c_str()) || dir->GetDirectory(kSpectraDir.c_str()));
}

// "1.00" -> "1_00": the delta-y limit as it appears in a name.
inline std::string DyTag(double dyLimit)
{
  // Two decimals are all a name holds: a limit they cannot say would take its neighbour's name (0.504 would write the
  // objects of 0.50), so it stops here, for every caller.
  std::string tag = BinningUtils::FormatDeltaY(dyLimit);
  if (std::abs(dyLimit - std::stod(tag)) > BinningUtils::kEdgeTolerance)
    throw std::runtime_error(std::format(
      "[FATAL] IONames: the |dy| limit {} has more than two decimals, which the object names "
      "cannot hold; use a limit like {}.",
      dyLimit, tag));
  std::replace(tag.begin(), tag.end(), '.', '_');
  return tag;
}

// ---------------------------------------------------------------------------
// Cells, by interval
// ---------------------------------------------------------------------------
// A multiplicity class, "mult10-15": in object names and as the key of an extrapConfig.json override.
inline std::string MultTag(std::span<const double> multBinning, int multBin)
{
  return std::format("mult{}", BinningUtils::BinLabel(multBinning, multBin));
}
// The union of the classes of 'multBinning', as a binning of one class (BinningUtils::Whole): what the correction maps
// integrated over multiplicity and the purity of all classes together stand for, named by its interval as a class is
// ("mult0-100", MultUnionTag), so that the union's fit cells are fitConfig.json keys and FitQuality rows like any
// class's. With a single class the union is that class, under the same name: written again, it would replace the
// class, so a task writes it only where BinningUtils::HasMultUnion says it is something else.
// The name of the union, for a reader: with a single class, the class's, which is the union.
inline std::string MultUnionTag(std::span<const double> multBinning) { return MultTag(BinningUtils::Whole(multBinning), 0); }
// A class, or the union of them all where there is none (the std::optional<int> of "a class or the union").
inline std::string MultTag(std::span<const double> multBinning, std::optional<int> multBin)
{
  return multBin ? MultTag(multBinning, *multBin) : MultUnionTag(multBinning);
}
// A pT interval, "pt1.2-1.6"; the trigger's is "ptPhi" + BinLabel, where both appear in one name.
inline std::string PtTag(std::span<const double> ptBinning, int ptBin)
{
  return std::format("pt{}", BinningUtils::BinLabel(ptBinning, ptBin));
}
// A (multiplicity, pT) cell, "mult10-15_pt1.2-1.6": the fit projections and canvases, and the key of a
// fitConfig.json override, which is therefore the suffix of the canvas of the fit it acts on.
inline std::string CellTag(std::span<const double> multBinning, int multBin, std::span<const double> ptBinning, int ptBin)
{
  return std::format("{}_{}", MultTag(multBinning, multBin), PtTag(ptBinning, ptBin));
}

// The same cell as a title, for a reader: "K0S, mult 10-15%, p_{T} 1.2-1.6 GeV/#it{c}" (TLatex). Not a name: it is
// here because it says the cell with the same intervals as CellTag.
inline std::string CellTitle(std::string_view particle, std::span<const double> multBinning, int multBin,
                             std::span<const double> ptBinning, int ptBin)
{
  return std::format("{}, mult {}%, p_{{T}} {} GeV/#it{{c}}", particle, BinningUtils::BinLabel(multBinning, multBin),
                     BinningUtils::BinLabel(ptBinning, ptBin));
}

// ---------------------------------------------------------------------------
// Builders, one per kind of object
// ---------------------------------------------------------------------------
// MCCorrectionTask -> CorrelationTask: the maps of a particle, of one class (MultTag) or integrated (MultUnionTag), at
// the analysis binning or at the source one (SpectrumBinning::Source: the suffix on the name, SourceBinning/ on the
// path). The signal loss over the event loss is drawn as a summary and read by nothing else in the chain. The window
// efficiency is the pion's alone: the fraction of the true pions inside the n sigma window, for a map counted without
// it (DESIGN_NOTES.md section 13, "The ε_win design"). So is the primary fraction: the fraction of the primary pions
// among the true ones the producer selects ("The π").
enum class CorrectionMap { Efficiency,
                           SignalLoss,
                           SignalLossOverEventLoss,
                           WindowEfficiency,
                           PrimaryFraction };
namespace Detail
{
// One row per map, the only place its names are spelled: the directory of the map, the subdirectory of its objects,
// the object's name, its summary canvas's. Each map has a directory of its own, so that its summary is that directory's
// Summary and needs no rule of its own. What a map is in words, for a plot, is the plots' (PlotSeries::kCorrectionMaps).
struct CorrectionMapNames {
  std::string_view dir, objectsDir, object, canvas;
};
inline CorrectionMapNames NamesOf(CorrectionMap map)
{
  switch (map) {
    case CorrectionMap::Efficiency:
      return {"AccEff", "MultBin", "Efficiency", "Efficiency"};
    case CorrectionMap::SignalLoss:
      return {"SigLoss", "MultBin", "SigLoss", "SignalLoss"};
    case CorrectionMap::SignalLossOverEventLoss:
      return {"SigLossOverEvLoss", "MultBin", "SigLossOverEvLoss", "SignalLossOverEventLoss"};
    case CorrectionMap::WindowEfficiency:
      return {"WinEff", "MultBin", "WindowEfficiency", "WindowEfficiency"};
    case CorrectionMap::PrimaryFraction:
      return {"PrimFrac", "MultBin", "PrimaryFraction", "PrimaryFraction"};
  }
  throw std::runtime_error(std::format("[FATAL] IONames: CorrectionMap {} has no names.", static_cast<int>(map)));
}
} // namespace Detail

inline std::string CorrectionMapName(std::string_view particle, CorrectionMap map, std::string_view multTag,
                                     SpectrumBinning binning = SpectrumBinning::Analysis)
{
  return std::format("h1{}{}_{}{}", particle, Detail::NamesOf(map).object, multTag, BinningSuffix(binning));
}
inline std::vector<std::string> CorrectionMapPath(const std::string& binningName, CorrectionMap map,
                                                  SpectrumBinning binning = SpectrumBinning::Analysis)
{
  const Detail::CorrectionMapNames names = Detail::NamesOf(map);
  return BinningPath({binningName, std::string(names.dir), std::string(names.objectsDir)}, binning);
}
// What a map was counted with, stamped in its directory: for the window efficiency and the primary fraction the pion
// selection (TrainConfig::WritePionSelection).
inline std::vector<std::string> CorrectionStampPath(const std::string& binningName, CorrectionMap map)
{
  return {binningName, std::string(Detail::NamesOf(map).dir)};
}
inline const std::string kEventLoss{"hEventLoss"};
inline std::vector<std::string> EventLossPath(const std::string& binningName) { return {binningName, "EvLoss"}; }
// MCCorrectionTask -> the correlation tasks: the feed-down of the Lambda or the anti-Lambda ('species'), one directory
// each: reconstructed Lambda per generated charged Xi, by kind of mother, and the generated Xi.
inline const std::string kFeedDownDir{"FeedDown"};
inline std::vector<std::string> FeedDownPath(const std::string& binningName, const std::string& species) { return {binningName, kFeedDownDir, species}; }
inline const std::string kFeedDownFromCharged{"h2FromChargedXi"};
inline const std::string kFeedDownFromNeutral{"h2FromNeutralXi"};
inline const std::string kFeedDownGeneratedXi{"h1GeneratedXi"};
// Where the correlation tasks write what they subtracted, next to the Spectra of the species, one set per spectrum: the
// spectrum before, what was subtracted, the part of it from the Xi outside the measured pT, the Xi it was made from
inline std::vector<std::string> FeedDownRecordsPath(const std::string& scheme, const std::string& section, const std::string& species)
{
  return {scheme, section, species, kFeedDownDir};
}
enum class FeedDownRecord { Inclusive,
                            Subtracted,
                            Outside,
                            XiYields };
inline std::string FeedDownRecordName(std::string_view spectrum, FeedDownRecord record)
{
  switch (record) {
    case FeedDownRecord::Inclusive:
      return std::format("{}_Inclusive", spectrum);
    case FeedDownRecord::Subtracted:
      return std::format("{}_FeedDown", spectrum);
    case FeedDownRecord::Outside:
      return std::format("{}_FeedDownOutside", spectrum);
    case FeedDownRecord::XiYields:
      return std::format("{}_XiYields", spectrum);
  }
  throw std::runtime_error(std::format("[FATAL] IONames: FeedDownRecord {} has no name.", static_cast<int>(record)));
}
// The species that have a feed-down, and the Xi, whose corrected spectrum it is made from
inline const std::vector<std::string> kFeedDownSpecies{"Lambda", "AntiLambda"};
inline const std::string kXiParticle{"Xi"};
// PhiFitTask -> CorrelationTask: the trigger matrices that CorrelationTask reads, of the four PhiFitTask writes.
inline const std::string kTriggerSignal{"h2TriggerSignal"};
inline const std::string kTriggerBkgRatio{"h2TriggerBkgRatio"};
// The pion's name, in the names of what one task writes for it and another looks up (the window efficiency, the
// selection stamps).
inline const std::string kPionParticle{"Pi"};
// DataCorrectionTask -> CorrelationTask, by purity_key.
// The purity of the pion as the pairs count it, from pion_window: the one key stamped with the pairs' selection
// (CorrectionStampPath), which CorrelationTask compares with theirs.
inline const std::string kCountedPionPurityKey{"pi"};
inline std::string Purity(std::string_view purityKey, std::string_view multTag, SpectrumBinning binning = SpectrumBinning::Analysis)
{
  return std::format("h1{}Purity_{}{}", purityKey, multTag, BinningSuffix(binning));
}
// Next to each purity, the edges of the mass window its bins were integrated in, one histogram per edge on the same
// axis: CorrelationTask compares them with the window the correlation device kept the species in online.
enum class WindowEdge { Low,
                        High };
inline std::string_view EdgeName(WindowEdge edge) { return edge == WindowEdge::Low ? "Low" : "High"; }

inline std::string PurityWindow(std::string_view purityKey, std::string_view multTag, WindowEdge edge,
                                SpectrumBinning binning = SpectrumBinning::Analysis)
{
  return std::format("h1{}PurityWindow{}_{}{}", purityKey, EdgeName(edge), multTag, BinningSuffix(binning));
}

// Next to each purity, on the same axis: the fraction of the fitted signal inside the integrated window, and the fitted
// peak (AnalysisStructures::SignalPeak), whose quantities are also the second axis of its CCDB map, in this order.
inline std::string PuritySignalFraction(std::string_view purityKey, std::string_view multTag, SpectrumBinning binning = SpectrumBinning::Analysis)
{
  return std::format("h1{}SignalFraction_{}{}", purityKey, multTag, BinningSuffix(binning));
}
enum class PeakQuantity { Centre,
                          Width };

inline std::string Peak(std::string_view purityKey, std::string_view multTag, PeakQuantity quantity,
                        SpectrumBinning binning = SpectrumBinning::Analysis)
{
  return std::format("h1{}Peak{}_{}{}", purityKey, quantity == PeakQuantity::Centre ? "Centre" : "Width", multTag, BinningSuffix(binning));
}

// PhiFitTask -> CorrelationTask, next to the trigger matrices: the edges of the phi mass windows each cell was integrated
// in, one matrix per window and edge, on the same axes. CorrelationTask compares them with the windows its correlation
// device split the pairs with. A cell without a sideband has the window [0, 0] (AnalysisStructures::Range{}), which no
// mass window can be; every cell is written, so it is never a bin left unfilled.
enum class PhiWindow { Signal,
                       Sideband };

inline std::string PhiMassWindow(PhiWindow window, WindowEdge edge)
{
  return std::format("h2Phi{}Window{}", window == PhiWindow::Signal ? "Signal" : "Sideband", EdgeName(edge));
}

// Which spectrum of a species: as measured, or with the extrapolated bin down to pT = 0 in front of the measured ones.
enum class SpectrumKind { Measured,
                          Extended };

inline std::string Spectrum(std::string_view particle, double dy, std::span<const double> multBinning, int multBin, SpectrumKind kind)
{
  return std::format("h1SpectrumPhi{}_dy{}_{}{}", particle, DyTag(dy), MultTag(multBinning, multBin),
                     kind == SpectrumKind::Extended ? "_extended" : "");
}

// Which yield of a species against multiplicity: measured, extrapolated to pT = 0, or the one over the other.
enum class TrendKind { Measured,
                       Extrapolated,
                       ExtrapOverMeas };

inline std::string Trend(std::string_view particle, double dy, TrendKind kind)
{
  switch (kind) {
    case TrendKind::Measured:
      return std::format("h1MultTrend_{}_dy{}", particle, DyTag(dy));
    case TrendKind::Extrapolated:
      return std::format("h1MultTrendExtrap_{}_dy{}", particle, DyTag(dy));
    case TrendKind::ExtrapOverMeas:
      return std::format("Ratio_Extrap_Meas_{}_dy{}", particle, DyTag(dy));
  }
  throw std::runtime_error(std::format("[FATAL] IONames: TrendKind {} has no name.", static_cast<int>(kind)));
}
// The name a side of a species ratio makes in the names of its objects: its species one after the other
// ("LambdaAntiLambda"). The side itself is recorded as its list of species (kSpeciesRatios).
inline std::string RatioSide(std::span<const std::string> species)
{
  std::string name;
  for (const auto& s : species)
    name += s;
  return name;
}
// The ratio of two species' yields, measured or extrapolated: the ratio of the two is not a species ratio.
inline std::string ParticleRatio(std::string_view num, std::string_view den, double dy, TrendKind kind)
{
  if (kind == TrendKind::ExtrapOverMeas)
    throw std::logic_error("[FATAL] IONames::ParticleRatio: a species ratio is measured or extrapolated.");
  return std::format("Ratio_{}_{}_{}_dy{}", num, den, kind == TrendKind::Measured ? "Meas" : "Extrap", DyTag(dy));
}

// ---------------------------------------------------------------------------
// Canvases: the summaries every task draws and the fits, by the names a reader looks them up with
// ---------------------------------------------------------------------------
// The spectra of a species and |dy|, one curve per multiplicity class, measured and extended down to pT = 0.
inline std::string SpectraCanvas(std::string_view particle, double dy) { return std::format("cSpectra_{}_dy{}", particle, DyTag(dy)); }
inline std::string SpectraExtrapCanvas(std::string_view particle, double dy) { return std::format("cSpectraExtrap_{}_dy{}", particle, DyTag(dy)); }
// The yield of a species against multiplicity, measured or extrapolated, every |dy| on one canvas; the extrapolated over
// the measured; the ratio of two species. In the species' Trends directory, the last in Ratios.
inline std::string TrendCanvas(std::string_view particle) { return std::format("cTrend_Meas_{}", particle); }
inline std::string TrendExtrapCanvas(std::string_view particle) { return std::format("cTrend_Extrap_{}", particle); }
inline std::string TrendExtrapOverMeasCanvas(std::string_view particle) { return std::format("cRatio_ExtrapVsMeas_{}", particle); }
inline std::string ParticleRatioCanvas(std::string_view num, std::string_view den) { return std::format("canvasRatio_{}_{}_MultTrend", num, den); }

// The correction maps of a particle, one curve per multiplicity class (MCCorrectionTask), in the Summary directory of
// the map.
inline std::string CorrectionSummaryCanvas(std::string_view particle, CorrectionMap map, SpectrumBinning binning = SpectrumBinning::Analysis)
{
  return std::format("c_{}_{}{}", particle, Detail::NamesOf(map).canvas, BinningSuffix(binning));
}
inline std::vector<std::string> CorrectionSummaryPath(const std::string& binningName, CorrectionMap map,
                                                      SpectrumBinning binning = SpectrumBinning::Analysis)
{
  return BinningPath({binningName, std::string(Detail::NamesOf(map).dir), kSummaryDir}, binning);
}

// The purity of a purity_key, one curve per multiplicity class and one for their union, in SummaryPath
// (DataCorrectionTask).
inline std::string PuritySummaryCanvas(std::string_view purityKey, SpectrumBinning binning)
{
  return std::format("canvas{}Purity{}", purityKey, BinningSuffix(binning));
}

// The mass fit of one cell (CellTag): the phi's in PhiFitsPath, a purity key's in PurityFitsPath.
inline std::vector<std::string> PhiFitsPath(const std::string& binningName) { return {binningName, "Fits"}; }
inline std::vector<std::string> PurityFitsPath(const std::string& binningName, const std::string& purityKey,
                                               SpectrumBinning binning = SpectrumBinning::Analysis)
{
  return BinningPath({binningName, "Fits", purityKey}, binning);
}
inline std::string PhiFitCanvas(std::string_view cell) { return std::format("cFit_Phi_{}", cell); }
inline std::string PurityFitCanvas(std::string_view purityKey, std::string_view cell, SpectrumBinning binning)
{
  return std::format("cFit_{}_{}{}", purityKey, cell, BinningSuffix(binning));
}

} // namespace IONames
