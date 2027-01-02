#pragma once

#include "AnalysisConstants.h"
#include "BinningUtils.h"
#include "IONames.h"

#include "TH1.h"
#include "TH2.h"
#include "TH3.h"
#include "THnSparse.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <format>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace AnalysisStructures
{

// Per multiplicity class, or integrated over the classes: of an efficiency map (acceptance_efficiency.mult) or of the
// mixed event (associated_particles[].me_mult).
enum class MultDependence { Binned,
                            Integrated };

struct AssocParticleConfig {
  std::string name;            // e.g., "K0S", "Pi"
  std::string dirName;         // e.g., "phiK0S", "phiPi"
  std::vector<double> binning; // Resolved from the input containers, not here: at
                               // construction time no file is open yet
  double mass;                 // Follows from the name, so it is not a parameter -
                               // a caller cannot pair "K0S" with the wrong mass
  // me_mult: each class divided by its own mixed event (Binned) or by the one of the union of the classes
  // (Integrated). Per species: the shape of the mixed event depends on multiplicity by 2-5 % for the pi and K0S, and
  // the per-class one is too sparse for the Xi and Omega (DESIGN_NOTES.md section 6). No default: it changes a number.
  MultDependence meMult;
  // The purity_key of the species in the purity file (IONames::Purity), read when the purity is applied. A default
  // like dirName (the owner's choice, 11 December 2026, against declaring it in every entry): the pion as the pairs
  // count it for the pion, the key data_correction_task writes from pion_window; the species in lower case for the
  // others, the key its configurations give them ("k0s", "lambda"). Overridden where a block applies another purity of
  // the species (the pion fitted in the TPC alone, "pi_tpc", in the bases before _epswin).
  std::string purityKey;

  // The overrides are optionals rather than strings so that the struct owns both
  // the rule and the decision whether to apply it: the caller hands over what the
  // configuration said, including the fact that it said nothing.
  AssocParticleConfig(std::string name_, MultDependence meMult_, std::optional<std::string> dirNameOverride = std::nullopt,
                      std::optional<std::string> purityKeyOverride = std::nullopt)
    : name(std::move(name_)),
      dirName(dirNameOverride.value_or(DefaultDirName(name))),
      mass(AnalysisConstants::GetMass(name)),
      meMult(meMult_),
      purityKey(purityKeyOverride.value_or(DefaultPurityKey(name))) {}

  // The multiplicity class of the mixed event that divides class multBin: the same one, or none, the union (me_mult)
  std::optional<int> MEMultBin(int multBin) const
  {
    return meMult == MultDependence::Binned ? std::optional<int>(multBin) : std::nullopt;
  }

  // How the O2 task names its pair directories: "phiK0S", "phiLambda", "phiAntiLambda".
  // Unlike the mass this is only a default: a production may name a species' directory
  // otherwise, the histogram name still carrying the species.
  static std::string DefaultDirName(const std::string& particle) { return std::format("phi{}", particle); }
  static std::string DefaultPurityKey(std::string particle)
  {
    if (particle == IONames::kPionParticle)
      return IONames::kCountedPionPurityKey;
    std::ranges::transform(particle, particle.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return particle;
  }
};

// The Lambda from Xi decays, subtracted from the spectrum of the Lambda (DESIGN_NOTES.md section 13, "The Λ feed-down").
// Two choices, each measured by the difference between its two values: the Lambda from the neutral Xi, which is not
// measured, as the MC makes them or as many as those from the charged one; how the Xi of a wide pT bin are spread inside
// it, as the function fitted to their spectrum or as in the MC.
enum class NeutralXi { MC,
                       TwiceCharged };
enum class XiShape { Fit,
                     MC };
// What mc_correction_task writes for the feed-down of one species, as FeedDown::Compute reads it
struct FeedDownMaps {
  std::unique_ptr<TH2> matrix;      // (Lambda pT, Xi pT): reconstructed Lambda per generated charged Xi, neutral mothers in
  std::unique_ptr<TH1> generatedXi; // The generated charged Xi, in the matrix's Xi binning
  std::unique_ptr<TH1> efficiency;  // Of the Lambda, integrated over multiplicity, as the matrix is
  XiShape xiShape;                  // How the Xi of a wide bin are spread, as asked
};

// The maps applied to one particle, one vector per correction and one element per multiplicity class, null when not applied;
// already with the multiplicity dependence the configuration chose for the particle.
// Each on its own: the efficiency and the signal loss are multiplied where the counts are divided by them
// (CorrelationTaskBase::Correction), and the feed-down needs the signal loss alone.
// A shared_ptr not for shared ownership (the owner is this struct) but to hold one object in several places: with
// 'mult' integrated every class has the map of the union, read once, where a unique_ptr would need a copy per class.
// Per class, each pointer is the only one to its map. const: nobody changes them.
//
// TH1 and not TH1F: MCCorrectionTask writes TH1D, and asking for TH1F made LoadCorrections stop
// on every Corrections file it produces. The values are read with GetBinContent, so the
// class only decides the precision they are stored with.
struct LoadedCorrections {
  std::string name;
  std::vector<std::shared_ptr<const TH1>> h1Efficiency;
  std::vector<std::shared_ptr<const TH1>> h1SignalLoss;
  std::optional<FeedDownMaps> feedDown; // The Lambda's and the anti-Lambda's, with 'feed_down'
  // The window efficiency the spectrum is divided by (the pion's, with 'window_efficiency'), with its error, where of the
  // two above the bin contents alone are read
  std::vector<std::shared_ptr<const TH1>> h1WindowEfficiency;
  // The primary fraction the spectrum is multiplied by (the pion's, with 'primary_fraction'):
  // today one map, of pT alone, the same in every class ('mult' integrated, the only form the producer's histograms
  // allow), shared as the window efficiency's is; per class for when 'binned' exists (a fit of the DCA templates in data
  // per class).
  std::vector<std::shared_ptr<const TH1>> h1PrimaryFraction;
};

// ---------------------------------------------------------------------------
// The "corrections" block of a correlation task. See DESIGN_NOTES.md section 13.
// ---------------------------------------------------------------------------
// Per particle and not per correction, because the physics is: the multiplicity
// dependence of the efficiency differs between species (the K0S depends on the
// multiplicity class, the others do not show it), and some corrections exist only for
// some species. An optional is a variant of "absent" and the correction, so a
// correction that is not applied has no settings to disagree with - which is what the
// independent flags it replaces could not guarantee.

struct EfficiencyCorrection {
  MultDependence mult; // No default: it changes a number, so the JSON says it
};

// Always per multiplicity class, so there is nothing to choose.
struct SignalLossCorrection {};

// Where a correction of the pion is measured: in the MC, by mc_correction_task, in the corrections file; in the data, by
// data_correction_task, in the purity file.
enum class CorrectionSource { MC,
                              Data };

// The efficiency of the pion's n sigma window (DESIGN_NOTES.md section 13, "The ε_win design"): the spectrum is divided
// by it, cell by cell. From the MC, ε_win^MC; from the data, ε_win from fits of the data (pion_window).
struct WindowEfficiencyCorrection {
  MultDependence mult; // No default: it changes a number, so the JSON says it
  CorrectionSource source;
};

// The fraction of the primary pions among those the pairs count (DESIGN_NOTES.md section 13, "The π"): the spectrum is
// multiplied by it, cell by cell, as by a purity. From the MC only, multiplicity-integrated, so far: the producer's
// histograms have a multiplicity axis only since O2Physics #19402, and mc_correction_task sums over it; the template fit
// of the data is to come.
struct PrimaryFractionCorrection {
  MultDependence mult;
  CorrectionSource source;
};

// The feed-down of one species, as asked (NeutralXi, XiShape)
struct FeedDownCorrection {
  NeutralXi neutralXi; // No defaults: they change a number, so the JSON says them
  XiShape xiShape;
};

struct ParticleCorrections {
  std::optional<EfficiencyCorrection> efficiency;
  std::optional<SignalLossCorrection> signalLoss;
  std::optional<WindowEfficiencyCorrection> windowEfficiency; // the pion only
  std::optional<PrimaryFractionCorrection> primaryFraction;   // the pion only
  std::optional<FeedDownCorrection> feedDown;                 // the Lambda and the anti-Lambda only
};

// What a bin at or below zero, or not a number, in a map that is applied does ('on_invalid_correction_bin'). Warn: the
// map is applied as it is, as before 27 October 2026, and every such map is a counted warning naming its bins; Stop:
// the run stops at loading.
enum class InvalidBinPolicy { Warn,
                              Stop };

struct CorrectionsConfig {
  std::optional<std::string> file;                        // corrections_file: mc_correction_task's on the MC without trigger
  std::optional<std::string> wtriggerFile;                // wtrigger_corrections_file: on the WTrigger MC, for signal and event loss
  std::map<std::string, ParticleCorrections> perParticle; // "Phi" or an associated species; absent = not corrected here
  bool eventLoss{false};                                  // Per event, not per particle
  InvalidBinPolicy onInvalidBin;                          // Set by InitCorrections from the required key

  // The pion's corrections, which alone has a window efficiency and a primary fraction; none when it is not corrected
  const ParticleCorrections* Pion() const
  {
    const auto pi = perParticle.find(IONames::kPionParticle);
    return pi == perParticle.end() ? nullptr : &pi->second;
  }
  bool AppliesWindowEfficiency() const { return Pion() && Pion()->windowEfficiency; }
  bool AppliesPrimaryFraction() const { return Pion() && Pion()->primaryFraction; }
  // The feed-down of 'particle', null when it has none
  const FeedDownCorrection* FeedDownOf(const std::string& particle) const
  {
    const auto entry = perParticle.find(particle);
    return entry == perParticle.end() || !entry->second.feedDown ? nullptr : &*entry->second.feedDown;
  }
  bool AppliesFeedDownToAny() const
  {
    return std::ranges::any_of(perParticle, [](const auto& entry) { return entry.second.feedDown.has_value(); });
  }

  // The particles whose efficiency is applied here, compared with those of the train (CheckOnlineCorrections).
  std::set<std::string> ParticlesWithEfficiency() const
  {
    std::set<std::string> particles;
    for (const auto& [particle, corrections] : perParticle) {
      if (corrections.efficiency)
        particles.insert(particle);
    }
    return particles;
  }
};

// A purity that data_correction_task fits, per multiplicity class and pT bin, from the distribution of its observable (a mass, an n
// sigma): the source histogram, its binnings and the CCDB map it fills.
struct PurityFit {
  std::string particle;                                 // e.g. "K0S", "Pi"
  std::string purityKey;                                // e.g. "k0s", "pi_tpc"
  std::unique_ptr<TH3> h3Source;                        // The 3D source histogram in RAM: read, or built in Init
  std::vector<double> sourceBinning;                    // The pT axis of h3Source
  std::optional<std::vector<double>> rebinningPt;       // Set only when the configuration asks for a coarser
                                                        // binning. Same spelling as LoadedMC: "was a merge
                                                        // requested" must be one question with one answer,
                                                        // not something each task deduces from the binnings
                                                        // it happens to be holding
  std::vector<BinningUtils::BinRange> mappedSourceBins; // Source bins covered by each analysis bin.
                                                        // Derived, but stored: deriving it is a search, not
                                                        // a branch, and MapToSourceBins throws when an
                                                        // analysis edge is not an edge of the source - a
                                                        // diagnostic that belongs to construction, before
                                                        // any fit has run
  std::unique_ptr<TH2F> h2PurityCCDB;                   // (multiplicity, pT) purity at the source binning,
                                                        // written as the "ccdb_object" of its own file
                                                        // (RootIO::WriteCcdbFile) so O2 can
                                                        // apply it candidate by candidate

  // mappedSourceBins is NOT a parameter: it follows from the binnings and from the
  // name, so the caller cannot get it wrong or forget it, and the object is never
  // half-built. Note that member initialisers run in declaration order, which is why
  // it is declared after what it reads.
  PurityFit(std::string particle_, std::string purityKey_, std::unique_ptr<TH3> h3Source_, std::vector<double> sourceBinning_,
            std::optional<std::vector<double>> rebinningPt_, std::unique_ptr<TH2F> h2PurityCCDB_)
    : particle(std::move(particle_)),
      purityKey(std::move(purityKey_)),
      h3Source(std::move(h3Source_)),
      sourceBinning(std::move(sourceBinning_)),
      rebinningPt(std::move(rebinningPt_)),
      mappedSourceBins(BinningUtils::MapToSourceBins(sourceBinning, AnalysisBinning())),
      h2PurityCCDB(std::move(h2PurityCCDB_))
  {
  }

  // The binning the analysis works at: the merged one when one was asked for, the
  // source one otherwise. Derived rather than stored, so it cannot fall out of
  // agreement with rebinningPt.
  const std::vector<double>& AnalysisBinning() const { return rebinningPt ? *rebinningPt : sourceBinning; }
};

template <size_t size>
struct ParticleConfig {
  std::string name;                     // e.g., "Phi", "K0S", "Pi"
  std::array<std::string, size> titles; // Es. {Gen, GenAssoc, Reco} o {Efficiency, SignalLoss}
};

struct LoadedAssocData {
  std::string name;
  std::unique_ptr<THnSparseF> h5DataSignal;
  std::unique_ptr<THnSparseF> h5DataSideband;
  std::unique_ptr<THnSparseF> h5DataMESignal;
  std::unique_ptr<THnSparseF> h5DataMESideband;
};

// An interval of values on an axis, [min, max]: a fit range, a domain, a window, a bin. Named fields and not a std::pair:
// these are stored and read far from where they were filled, where .first and .second would not say which end.
// Not BinningUtils::BinRange, which counts bins.
struct Range {
  double min{0.0};
  double max{0.0};
  // Exact, for TrainConfig::SameOnAllDevices: the windows of the devices are read from the same kind of text by the same
  // function, so two that are one window are equal bit for bit. Windows from different sources go through SameWindow.
  bool operator==(const Range&) const = default;
};

// The pion's n sigma window and pion-track-producer's TOF rule, as a train's options make them (PionSelection,
// DESIGN_NOTES.md section 13, "The π"). Here and not in TrainConfig because what mc_correction_task loads carries them.
//
// |nσ_TPC| < tpcMax, and |nσ_TOF| < tofMax where the TOF enters the PID.
struct PionNSigmaWindow {
  double tpcMax;
  double tofMax;
  bool operator==(const PionNSigmaWindow&) const = default;
};
// Where a track with a TOF signal uses it in the PID (the window, the K/p rejection). Told by the name of the producer's
// option, which O2Physics renamed when the meaning changed (O2Physics 977ad4acc). The values are stamped as integers
// (TrainConfig::WritePionSelection), so they are fixed.
enum class TOFInPID {
  WhereverPresent = 0, // tofPIDThreshold, the old rule: at any pT
  FromMinPt = 1        // minPtTOFInPID, the new rule: from minPtTOF up, never below
};

// The rule a stamped integer stands for; another value stops the run, naming 'what'. Next to the enum, so that a third
// rule is added in one place.
inline TOFInPID ToTOFInPID(int value, std::string_view what)
{
  // The cast checks nothing: any int becomes a TOFInPID. The switch is the check, one label per known rule, all
  // returning the value as it is; with a rule added to the enum and not here, -Wswitch says so.
  const auto rule = static_cast<TOFInPID>(value);
  switch (rule) {
    case TOFInPID::WhereverPresent:
    case TOFInPID::FromMinPt:
      return rule;
  }
  throw std::runtime_error(std::format("[FATAL] {} is {}, which is no rule of the pion producer (TOFInPID).", what, value));
}

// What pion-track-producer does with the TOF: two facts on one threshold, independent of each other. tofRequired says
// which tracks are kept (from minPtTOF up, those without TOF are rejected); tofInPID says where the TOF of a track that
// has it is used.
struct PionTOFRule {
  bool tofRequired; // cfgIsTOFChecked
  // The producer's threshold. Compared even where it acts on nothing (the old rule with the TOF not required, in no
  // train so far): a stop that was not needed, never a number let through.
  double minPtTOF;
  TOFInPID tofInPID;
  bool operator==(const PionTOFRule&) const = default;

  // Whether the pions with a TOF signal in the pT interval [ptLow, ptHigh] use it in the PID: the producer's column
  // UseTOFInPID, which the window (InNSigmaRegion) and the K/p rejection read, asked of an interval because the
  // histograms have bins and not tracks. The one statement of that rule here, for data and MC alike. A threshold
  // inside the interval stops the run: its pions follow two rules, and a count over it mixes them.
  bool UsesTOFInPID(double ptLow, double ptHigh, std::string_view errCtx) const
  {
    // The old rule (tofPIDThreshold, the productions before O2Physics 977ad4acc): the TOF is used by every track that
    // has a signal, at any pT, so whatever the interval.
    if (tofInPID == TOFInPID::WhereverPresent) {
      return true;
    }
    // The new rule (minPtTOFInPID): from the threshold up only. The tolerance is for the comparison of two decimals,
    // the axis edge and the option, that may differ in the last binary digit: without it a bin starting at the
    // threshold could read as straddling it.
    if (ptLow >= minPtTOF - BinningUtils::kEdgeTolerance) {
      return true; // the whole interval at or above the threshold
    }
    if (ptHigh <= minPtTOF + BinningUtils::kEdgeTolerance) {
      return false; // the whole interval below it: the window is in nσ_TPC alone
    }
    throw std::runtime_error(std::format(
      "[FATAL] {}: the producer's TOF threshold ({} GeV/c, minPtTOFInPID) falls inside the "
      "pT interval [{}, {}]: its pions follow two PID rules. Use a binning with an edge at the threshold.",
      errCtx, minPtTOF, ptLow, ptHigh));
  }
};

// The track cuts of the pion producer (selectPionTrack in phiStrangeSelectionModule.h): what decides which tracks are pions
// to be counted, before any PID. Each changes the efficiency, and the cuts that tell primaries from secondaries change
// the fraction of the primary ones:
//  - the DCA cut, which removes the secondaries: |DCA_xy| < p0 + p1 / pT^p2 (cMaxDCArToPVPion), |DCA_z| below the same
//    form (cMaxDCAzToPVPion, with cfgIsDCAzParameterized) or a constant c (cMaxDCAzToPVcut). A form with p1 = 0 is held
//    as {p0, 0, 0}, the same as a constant c = p0 (equal when the record writes the two alike: a float option has
//    digits a typed value may not, 0.10000000149 against 0.1, and they compare unequal, a stop, not a number let
//    through);
//  - the clusters, minITSnCls and minTPCnClsFound: a secondary born outside the inner ITS layers has fewer there;
//  - the rapidity, cfgYAcceptance: the material a pion crosses grows with its angle;
//  - the pT threshold, cMinPionPtcut: inside a pT bin it removes part of its pions. On a bin edge it changes nothing,
//    and a different one is then a stop that was not needed, never a number let through;
//  - the pseudorapidity, etaMax (since O2Physics #19402), held as the train has it and compared by what it does
//    (EffectiveMaxEta).
// Not held: isGlobalTrackWoDCA, whose options are those of the track-selection service (DESIGN_NOTES.md section 13).
// The TOF requirement, which keeps the tracks matched in the TOF, is the producer's TOF rule.
struct PionTrackCuts {
  std::array<double, 3> maxDCAxy; // p0, p1, p2
  std::array<double, 3> maxDCAz;
  int minITSnCls;
  int minTPCnClsFound;
  double maxRapidity;
  std::optional<double> minPt;  // absent only in a stamp written before 23 December 2026
  std::optional<double> maxEta; // absent for a train before O2Physics #19402, which had no such option

  // maxEta where it removes pions the rapidity cut keeps, none otherwise. sinh(eta) = sinh(y) m_T / pT, so those have
  // the largest |eta| at the lowest pT: 0.6 at |y| < 0.5 and pT > 0.2 GeV/c, where a cut at 0.8 equals no option.
  std::optional<double> EffectiveMaxEta() const
  {
    if (!maxEta)
      return std::nullopt;
    const double mass = AnalysisConstants::GetMass(IONames::kPionParticle);
    const double reach = std::asinh(std::sinh(maxRapidity) * std::hypot(minPt.value(), mass) / minPt.value());
    return *maxEta < reach ? maxEta : std::nullopt;
  }

  // The same pions kept. The values exactly, as PionTOFRule's: each is read from the DPL text of a record by the same
  // function, or written from one and read back unchanged. The binding names every field, so that a new one does not
  // build until it is compared here.
  bool operator==(const PionTrackCuts& other) const
  {
    const auto& [dcaXY, dcaZ, itsNCls, tpcNCls, rapidity, pt, eta] = *this;
    return dcaXY == other.maxDCAxy && dcaZ == other.maxDCAz && itsNCls == other.minITSnCls && tpcNCls == other.minTPCnClsFound &&
           rapidity == other.maxRapidity && pt == other.minPt && EffectiveMaxEta() == other.EffectiveMaxEta();
  }
};

// The other species the pion producer rejects (pidHypothesesRejection in phiStrangeSelectionModule.h), with the pions among
// them: a track in the n sigma window of the K or of the p, and one in the TPC range of the electron that is within
// hadrons.tpcMax of no hadron.
struct PionRejection {
  PionNSigmaWindow hadrons;                              // around the K and p hypotheses: pidTPCMaxHadrons, pidTOFMaxHadrons
  std::optional<Range> electronTPC;                      // pidRangeTPCEl, with applyElRejection on
  bool operator==(const PionRejection&) const = default; // exact, as PionTrackCuts'
};

// What the pion producer does to the pions it passes on: its TOF rule, track cuts and rejection. The producer is
// pion-track-producer, or phiStrangeCorrelation itself where it selects them (TrainConfig::PairsPionProducer). The
// window efficiency and the primary fraction (mc_correction_task, from the producer's histograms) are counted with it
// and without the window of the correlation task, or with one that is not that MC's, so it is compared apart from the
// window.
struct PionProducerSelection {
  PionTOFRule tof;
  // Absent only in a stamp written before 10 December 2026, which did not hold them: compared where both sides have
  // them, and a warning otherwise (CorrelationTaskBase::RequirePairsSelection), so that the files already produced stay
  // readable. A record always has them.
  std::optional<PionTrackCuts> cuts;
  std::optional<PionRejection> rejection; // the same, for a stamp written before 23 December 2026
  bool operator==(const PionProducerSelection&) const = default;
};

// The selection of the associated pion, as the options of a train make it (DESIGN_NOTES.md section 13, "The π"): the
// n sigma window phiStrangeCorrelation counts it in, and what the producer whose tracks it reads does to them. The
// facts, not their options: the producer's own pidTPCMax and pidTOFMax, until O2Physics #19402, were arrays no selection
// read, not the window, and the rule is told by the name of the threshold's option (O2Physics renamed it when its
// meaning changed).
// What is counted holds the selection of the device that counted it, so it is stamped next to it
// (TrainConfig::WritePionSelection) and the correlation tasks compare it with that of their pairs.
struct PionSelection {
  std::optional<PionNSigmaWindow> window; // absent when selectPionInSigRegion is off: every pion the producer passed is counted
  PionProducerSelection producer;
  // Exact, as Range's: every value is read from the DPL text of a record by the same function, or written from one
  // as a double and read back unchanged.
  bool operator==(const PionSelection&) const = default;
};

// The pions of pion-track-producer as it fills them for the window efficiency (DESIGN_NOTES.md section 13, "The ε_win
// design"), the true primary ones in MC (mc_correction_task) or every one in data (data_correction_task): with a TOF
// signal in (multiplicity, pT, nσ_TPC, nσ_TOF), without one in (multiplicity, pT, nσ_TPC); with the window they are
// counted in and the producer's TOF rule.
struct PionWindowInputs {
  // The axes of h4WithTOF, in the order the producer books them (histos.add of h4RecMCPionTPCTOFnSigma in
  // phiStrangeSelectionModule.h); h3NoTOF has the first three as x, y, z. Nothing in the file names them (the axes are
  // axis0..axis3, xaxis..zaxis; the titles are drawing text), so the constructor checks the count and that the two agree.
  // Unscoped: the values are indices, for GetAxis and the bin coordinates of the sparse. The count stays out of it, so
  // that it is no value of Axis.
  enum Axis : int {
    kAxisMult = 0,
    kAxisPt = 1,
    kAxisNSigmaTPC = 2,
    kAxisNSigmaTOF = 3
  };
  static constexpr int kDimensions = 4;
  static constexpr std::array<std::string_view, kDimensions> kAxisNames{"multiplicity", "pT", "nσ_TPC", "nσ_TOF"};

  PionWindowInputs(std::unique_ptr<THnSparseF> withTOF, std::unique_ptr<TH3F> noTOF, PionNSigmaWindow window_,
                   PionTOFRule rule_, std::string_view errCtx)
    : h4WithTOF(std::move(withTOF)), h3NoTOF(std::move(noTOF)), window(window_), rule(rule_)
  {
    // Counted together, so binned alike.
    if (h4WithTOF->GetNdimensions() != kDimensions)
      throw std::runtime_error(std::format(
        "[FATAL] {}: '{}' has {} axes, {} expected ({}, {}, {}, {}): the producer's "
        "histogram has changed.",
        errCtx, h4WithTOF->GetName(), h4WithTOF->GetNdimensions(), kDimensions,
        kAxisNames[0], kAxisNames[1], kAxisNames[2], kAxisNames[3]));
    const std::array<const TAxis*, 3> noTOFAxes{h3NoTOF->GetXaxis(), h3NoTOF->GetYaxis(), h3NoTOF->GetZaxis()};
    for (Axis axis : {kAxisMult, kAxisPt, kAxisNSigmaTPC})
      BinningUtils::RequireSameAxis(h4WithTOF->GetAxis(axis), noTOFAxes[axis], std::format("producer pions with TOF: {}", kAxisNames[axis]),
                                    std::format("without TOF: {}", kAxisNames[axis]), errCtx);
  }

  std::unique_ptr<THnSparseF> h4WithTOF;
  std::unique_ptr<TH3F> h3NoTOF;
  PionNSigmaWindow window;
  PionTOFRule rule;

  // The bins of the producer's axis that the interval [low, high] covers, nothing rebinned. The axis may be finer than
  // the interval, never coarser: an end that is not one of its edges stops the run, the message saying 'what' it is.
  BinningUtils::BinRange Bins(Axis axis, double low, double high, std::string_view errCtx, std::string_view what) const
  {
    return BinningUtils::MapToSourceBins(BinningUtils::AxisEdges(h4WithTOF->GetAxis(axis)), std::array{low, high},
                                         std::format("{}: {} on the producer's {} axis", errCtx, what, kAxisNames[axis]))
      .front();
  }
  // The window on an nσ axis is |nσ| < WindowMax: tpcMax or tofMax.
  double WindowMax(Axis axis) const { return axis == kAxisNSigmaTOF ? window.tofMax : window.tpcMax; }
  // The bins of an nσ axis inside the window. 'errCtx' says where the window comes from (a configuration key, a train
  // record).
  BinningUtils::BinRange WindowBins(Axis axis, std::string_view errCtx) const
  {
    const double max = WindowMax(axis);
    return Bins(axis, -max, max, errCtx, std::format("the window |nσ| < {}", max));
  }
  // The bins of an nσ axis that the denominator of a window efficiency counts: the axis's range, its under- and overflow
  // out (|nσ| beyond the axis), in data, where a fit sees only the range, as in MC (the owner, 3 December 2026).
  BinningUtils::BinRange DenominatorBins(Axis axis) const { return BinningUtils::AxisBins(h4WithTOF->GetAxis(axis)); }
};

// The pT spectra of the reconstructed true pions of the pion producer by origin, integrated over multiplicity and DCA_xy,
// for the fraction of the primary ones (DESIGN_NOTES.md section 13, "The π"): after its whole selection, the n sigma
// window of the pairs excepted.
struct PrimaryFractionInputs {
  PrimaryFractionInputs(std::unique_ptr<TH1> primary_, std::unique_ptr<TH1> weakDecay_, std::unique_ptr<TH1> material_,
                        std::string_view errCtx)
    : primary(std::move(primary_)), weakDecay(std::move(weakDecay_)), material(std::move(material_))
  {
    // Added bin by bin
    for (const TH1* h : {weakDecay.get(), material.get()})
      BinningUtils::RequireSameAxis(primary->GetXaxis(), h->GetXaxis(), std::format("{} pT", primary->GetName()), std::format("{} pT", h->GetName()),
                                    errCtx);
  }

  std::unique_ptr<TH1> primary, weakDecay, material;
};

// The histograms of the Lambda feed-down of one species (O2Physics phiStrangeSelectionModule.h, fillFeedDownXi)
struct FeedDownInputs {
  std::unique_ptr<TH2> fromCharged, fromNeutral; // (pT of the reconstructed Lambda, pT of its mother Xi)
  std::unique_ptr<TH1> generatedXi;              // Xi- + anti-Xi+, as the data count them, of the reconstructed events, |y| < 0.5
};

// Structure to hold the loaded MC data in RAM
struct LoadedMC {
  std::string name;
  std::unique_ptr<TH3F> h3MCGen;
  std::unique_ptr<THnSparseF> h4MCGenAssocReco;
  std::unique_ptr<THnSparseF> h4MCReco;
  std::optional<std::vector<double>> rebinningPt;
  std::optional<PionWindowInputs> window;               // the pion's, with 'nsigma_window'
  std::optional<PrimaryFractionInputs> primaryFraction; // the pion's, with 'primary_fraction'
  std::optional<FeedDownInputs> feedDown;               // the Lambda's and the anti-Lambda's, with 'feed_down'
};

// ============================================================================
// MATHEMATICAL PARAMETER
// ============================================================================
// Unifies FitParam and ExtrapParam into a single, clean structure
struct MathParam {
  double val{0.0};
  double min{0.0};
  double max{0.0};
  bool isConstant{false};
};

// ============================================================================
// FIT CONFIGURATION STRUCTURES
// ============================================================================
struct ObservableConfig {
  std::string name;
  std::string title;
  // Initialised so that a default-constructed FitConfig holds no indeterminate value.
  // No sensible default exists for the range, and FitConfigManager requires both keys.
  double min{0.0};
  double max{0.0};
};

struct ModelConfig {
  std::string sigModel;
  std::string bkgModel;
  std::map<std::string, MathParam> params; // Uses the unified MathParam
};

// The same edge of a window (GeV, or n sigma) by two ways: typed in the text of a record or of a configuration, a float in
// O2Physics (0.475 is 0.47499999404 there, 6e-9 away), averaged over the jobs in a profile (6e-7 for 100 000 jobs, measured
// 30 December 2026). Wider than BinningUtils::kEdgeTolerance, which is for axis edges; the narrowest mass bin is 3.5e-4.
inline constexpr double kWindowTolerance = 1e-6;

// Two windows from different sources, the same within kWindowTolerance. Not ==, which the sources above would not pass
inline bool SameWindow(const Range& a, const Range& b)
{
  return std::abs(a.min - b.min) <= kWindowTolerance && std::abs(a.max - b.max) <= kWindowTolerance;
}

// A window for the messages, "[0.475, 0.515]": digits enough to tell two that SameWindow tells
inline std::string DescribeRange(const Range& range)
{
  return std::format("[{:.10g}, {:.10g}]", range.min, range.max);
}

// A window a fit is integrated in: an interval, inside the range of the fit. RooFit integrates beyond it with no word, the
// pdfs still normalised inside it: an exponential on [0, 10] integrated over [-10, 20] gave 4.1 (ROOT 6.40, 30 December
// 2026), a background the fit never saw.
inline void RequireInFitRange(const Range& window, const ObservableConfig& obs, std::string_view errCtx)
{
  if (!(obs.min <= window.min && window.min < window.max && window.max <= obs.max))
    throw std::runtime_error(std::format("[FATAL] {}: the signal window {} is not an interval inside the range of the fit, 'observable' [{}, {}].",
                                         errCtx, DescribeRange(window), obs.min, obs.max));
}

// The sideband a phi fit integrated, none when it has none: its sideband pairs are then not subtracted at all.
inline std::string DescribeFitSideband(const std::optional<Range>& sideband)
{
  return sideband ? DescribeRange(*sideband) : "none (the sideband pairs are not subtracted)";
}

// The fitted signal peak: the middle of the shortest interval that holds 68.27% of the signal pdf, and its effective
// width, half that interval. For a Gaussian they are its mean and its sigma; for any other peak the width counts the
// tails too, which the sigma of a Crystal Ball, its core's, does not (DynamicRooFitter::Peak).
struct SignalPeak {
  double centre{0.0};
  double width{0.0};
};

struct SidebandConfig {
  Range range;
  bool fromFit{true};
};

struct IntegrationConfig {
  // Where the signal is integrated: 'integration_range' of fitConfig.json, absent for a purity, whose window is
  // the train's and is put here before the fit (DataCorrectionTask::AddPurityFit)
  std::optional<Range> signalWindow{std::nullopt};
  std::optional<SidebandConfig> sideband{std::nullopt};
};

struct FitConfig {
  ObservableConfig obs;
  ModelConfig model;
  IntegrationConfig integration;
  // The fit_setup.bins key that was applied over "default", empty for none: said by the manager that applied it, so
  // that a record of the fit names what was really used instead of rebuilding the key from indices.
  std::string binOverride;
};

// The raw facts of one fit (DynamicRooFitter::Diagnostics): from the RooFitResult of the winning start, and from
// DoFit the likelihood without offset and which start won. No verdict: what counts as a bad fit is
// FitQualityRecorder's, in one place.
struct FitDiagnostics {
  int status{-1};
  int covQual{-1};
  double edm{0.0};
  double minNll{0.0};
  int numInvalidNLL{0};
  int numFloating{0}; // the parameters the fit floated: the k of an information criterion (AIC = 2k + 2 minNll)
  double counts{0.0}; // what the likelihood saw: the sum of the binned data over the observable range
  // Floating parameters at a limit of their range, one list per end: within 1e-5 of the range (RooFitKnowledge,
  // note 09), a yield at its lower end below one count (DynamicRooFitter::DiagnosticsOf says why).
  std::vector<std::string> atLowerLimit;
  std::vector<std::string> atUpperLimit;
  std::vector<std::string> upperIsShape; // parameters whose model calls their upper limit a shape (see the DSCB's)
  std::vector<std::string> lowerIsShape; // the same at the lower limit (the Bernstein coefficients at 0)
  std::string start;                     // the DoFit start that won: "config", "yields" or "staged"
  double nllConfig{0.0};                 // the NLL the "config" start reached (minNll is the winner's): never below it
};

// ============================================================================
// EXTRAPOLATION CONFIGURATION STRUCTURE
// ============================================================================
// One fit of a spectrum: what extrapConfig.json says per fit, the main one and "high".
struct ExtrapFit {
  std::string model;
  Range fitRange;
  std::map<std::string, MathParam> params; // Uses the unified MathParam
  // Where in extrapConfig.json the parameters came from, said by the manager that merged them, for the messages: a
  // high fit is replaced whole and the main one merged over the default, so the place to fix differs.
  std::string source;
};

// The main fit, and what belongs to the species rather than to a fit.
struct ExtrapConfig : ExtrapFit {
  Range domainRange{0.0, 15.0};
  double mass{0.0}; // Injected dynamically at runtime by the Task

  // When set, the part above the last measured point comes from this fit instead of the
  // main one, which then serves the part below the first point only. The two sides are
  // constrained by different data - the first bins and the last - and one function fitted
  // to both has to compromise between them; for the pi spectra it describes neither end
  // (DESIGN_NOTES.md section 6).
  std::optional<ExtrapFit> high;

  // The high fit as a configuration the model factory can build: this one with the fit
  // replaced, so that whatever belongs to the species comes along, including what is added
  // to it later. Only for a configuration that has a high fit.
  ExtrapConfig HighConfig() const
  {
    ExtrapConfig c = *this;
    static_cast<ExtrapFit&>(c) = *high;
    c.high.reset();
    return c;
  }
};

// The quality of one fit, so that the main and the high fit report it the same way.
struct FitQuality {
  double chi2{0.0};
  int ndf{0};

  // No threshold and no warning attached: what counts as an acceptable chi2 is a
  // physics judgement, and inventing a cut here would only hide it. It is printed
  // on every extrapolation instead.
  double ReducedChi2() const { return ndf > 0 ? chi2 / ndf : 0.0; }
};

struct ExtrapolationResult {
  double yield{0.0};
  double yieldStatErr{0.0};
  double meanPt{0.0};
  double meanPtStatErr{0.0};
  // Split by side. They are separate measurements of separate things: the low part
  // is what the fit says lies below the first measured point, the high part what lies
  // above the last, and the two are constrained by different data - the first bins for
  // one, the last for the other. Summed, a large low part hides a runaway high tail
  // and the other way round.
  //
  // The low part is also the one directly checkable: it is the same number as the
  // integral of the fitted function below the first measured point, computed by a
  // completely different route.
  double extrapolatedYieldLow{0.0};
  double extrapolatedYieldHigh{0.0};

  // Derived, so it cannot contradict the number it comes from.
  double ExtrapolatedYield() const { return extrapolatedYieldLow + extrapolatedYieldHigh; }
  double ExtrapolatedFraction() const { return yield > 0. ? ExtrapolatedYield() / yield : 0.0; }

  // Fit quality. Here because a converged fit is not a good fit, and roughly a
  // third of the yield is an integral of this function outside the measured range:
  // the yield alone gives no way to tell a description from an extrapolation of
  // nonsense. YieldMean printed it and SpectrumExtrapolator did not, so retiring
  // that path would have quietly removed the only warning there was.
  FitQuality fit;
  std::optional<FitQuality> highFit; // Only with a high fit (ExtrapConfig::high)

  // Systematic uncertainty from propagating the spectrum's own systematic band
  // through the extrapolation - NOT a systematic on the choice of extrapolation
  // model, which is a separate contribution and is not computed anywhere yet.
  //
  // Asymmetric because the two sides come from different variations and there is
  // no reason for them to be equal. Zero unless 'hasSystematics' is set: the
  // extrapolator only computes them when it is given a systematic spectrum, and a
  // systematic of exactly zero would otherwise be indistinguishable from one that
  // was never computed.
  double yieldSysHigh{0.0};
  double yieldSysLow{0.0};
  double meanPtSysHigh{0.0};
  double meanPtSysLow{0.0};
  bool hasSystematics{false};
};

// A ratio of yields: the species of each side summed (Λ and anti-Λ), the result multiplied by 'factor' (2 for one K0S
// against π+ + π-).
struct YieldRatioConfig {
  std::vector<std::string> num;
  std::vector<std::string> den;
  double factor{1.0};
  std::string label;
  // Resolved at Init, once the block's species and the extrapolated ones are known: where the species of each side are
  // in the associated particles, and whether every species of the ratio is extrapolated, the one case an extrapolated
  // ratio is made in.
  std::vector<size_t> numIdx;
  std::vector<size_t> denIdx;
  bool extrapolated{false};

  // The name of a side in the output (IONames::RatioSide).
  std::string NumName() const { return IONames::RatioSide(num); }
  std::string DenName() const { return IONames::RatioSide(den); }
};

} // namespace AnalysisStructures
