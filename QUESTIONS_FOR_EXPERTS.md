# Questions for experts

Physics and method questions this analysis has met and could not answer by itself, collected to be put to someone
who knows. Each one says what it is about, the options with the numbers measured so far, what the answer would
change, and what the code does meanwhile (always the conservative choice, with a pointer back here). An answered
question moves to `DESIGN_HISTORY.md` with the answer and who gave it, and the code is changed to match.

---

## The uncertainty of the trigger count

**Opened 27 October 2026.** `h1NormalisationRelError` (`correlation_task`, `correlation_wpdg_task`).

**Context.** The result is a per-trigger yield, Y = P / N: the φ-associated pairs P (after the sideband subtraction
and the efficiency correction, per bin of trigger pT) divided by the number of φ triggers N. N is the sum over the
trigger-pT bins of the φ signal from an invariant-mass fit, divided by the φ efficiency. The fit gives N an error
σ_N, and the question is how much of it belongs to the error of Y.

σ_N has two parts:

1. **The Poisson fluctuation of the number of φ**, about √S on the raw signal S. If there happen to be 1% more φ,
   there are also about 1% more pairs, since each φ brings its own associated particles: P and N move together and
   Y does not. This part is already, in effect, in the statistical error of P.
2. **The uncertainty of the signal extraction**, from the background under the peak. A fit that puts S 1% too high
   does not move P the same way, so Y moves: a genuine normalisation uncertainty. It is not fully independent of P
   either: the same fit gives the background fraction used to subtract the sideband pairs.

**Numbers** (2026 HighIR production of 22 October, offline efficiency, summed over trigger pT):

| multiplicity | raw φ signal | fit error | Poisson part 1/√S |
|---|---|---|---|
| 0-1% | 3.0e6 | 0.101% | 0.057% |
| 20-30% | 1.5e7 | 0.043% | 0.026% |
| 70-100% | 1.3e7 | 0.043% | 0.028% |

The Poisson part is about a third of the variance. The normalisation uncertainty (with the event loss, negligible
here) is 0.04-0.10% per class; it matters only for the π trends, whose statistical error is of the same order
(0.05-0.11%, becoming 0.07-0.14% with it). For the K0S it is at most 0.01% (absolute, on 0.4-0.7%), for Ξ and Ω
nothing. In the ratios between species and in extrapolated/measured it cancels exactly.

**The question.** Which part of σ_N should be propagated to Y?

- **Only part 2**, √(σ_N² − S) per trigger-pT bin. Correct if part 1 is indeed contained in the error of P. It needs
  S to be a plain count: with the efficiency applied online the fitted histogram is weighted and √S is not its
  Poisson error. On the WPDG path (MC closure, a plain count of true φ, no fit) it would propagate nothing.
- **All of σ_N**, as independent of P. Simpler and larger: at 0-1% 0.101% instead of about 0.083%. On the WPDG path
  it propagates the whole Poisson error of the count, which there is entirely of part 1.
- Or something else: a treatment of the correlation between N and P (and the background fraction) proper.

**Meanwhile.** All of σ_N (`CorrelationTaskBase::CountTriggers`), written per multiplicity interval in
`h1NormalisationRelError`, next to the trends and not in their errors.

---

## The uncertainty of the background ratio, and how it goes with the trigger count

**Opened 27 October 2026.** `CorrelationCalculator` (the sideband subtraction), `h2TriggerBkgRatio`.

**Context.** The pairs of the φ signal region contain φ-background candidates. They are subtracted with the pairs of
the sidebands scaled by R = B(signal region) / B(sidebands), per (multiplicity, trigger pT) cell: Y ∝ P_SR − R·P_SB.
R comes from the same invariant-mass fit as the trigger count N (the previous question), with an error σ_R that
`PhiFitTask` computes and writes; the subtraction uses R alone, so σ_R goes nowhere.

**Numbers** (2026 HighIR, offline efficiency; `DESIGN_NOTES.md` section 5 has the method). σ_R/R is 0.06-0.72% per
cell; the background is 36-77% of the signal region. Shifting R by σ_R moves the extrapolated trends by 0.15-0.17%
at 0-1% and 0.02-0.10% in the other classes, almost the same for every species of a class, so it cancels in the
ratios between species (≤ 0.05%). It matters against the statistical error for the π trends only (0.16% against
0.09% at 0-1%), as the trigger-count error does (0.10% there).

**The questions.**
- Is σ_R a statistical uncertainty of the yield, to be propagated as one per cell (100% correlated across the Δy
  and associated-pT bins of the cell, independent between cells), or a systematic, an R ± σ_R variation?
- N and R come from one fit, where signal and background are anticorrelated. Should the two be propagated together,
  with the covariance of the fit, rather than each on its own? Taken apart, as the code does now for N
  (`h1NormalisationRelError`), their sum in quadrature is neither the upper nor the lower bound without knowing the
  sign of the correlation as it reaches Y.

**Meanwhile.** σ_R is not propagated; nothing in the output depends on the answer.

---

## The φ sideband: which count goes into the background ratio

**Opened 29 October 2026.** `DynamicRooFitter::ExtractYieldsAndPurity` (the sideband integral), `fitConfig.json`
(`phi.fit_setup.default.sideband`), `h2TriggerBkgRatio`; the correction of its binning is in `DESIGN_HISTORY.md`,
*The φ sideband counted on its window*.

### What the analysis does

Per (multiplicity, trigger pT) cell, the φ triggers are the K⁺K⁻ candidates in the signal window of the invariant
mass, [1.00, 1.05] GeV/c², and their pairs P_SR contain the pairs of the background candidates under the peak. These
are subtracted with the pairs P_SB of the candidates in a sideband window, [1.06, 1.08] GeV/c², scaled by

    R = B_SR / N_SB,        Y ∝ P_SR − R · P_SB

where B_SR is the background in the signal window and N_SB the number of candidates the sideband pairs were built
from. The two windows are applied twice, and must be the same both times:
- **online**, in the O2Physics task `phiStrangeCorrelation`, which fills P_SR and P_SB: `rangeMPhiSignal`
  {1, 1.04999995} and `rangeMPhiSideband` {1.05999994, 1.08000004} in the train configuration (the float spelling of
  1.00-1.05 and 1.06-1.08; the task's defaults are different, {1.0095, 1.029} and {1.1, 1.2});
- **here**, in the fit of the φ mass spectrum of each cell (`PhiFitTask`, `DynamicRooFitter`): `integration_range`
  [1.0, 1.05] and `sideband.range` [1.06, 1.08], with `from_fit: false`.

The fit (model `RelBWKK` + `BkgMattia`, fit range [0.995, 1.1]) gives B_SR as the integral of the background model
over [1.00, 1.05]. N_SB, with `from_fit: false`, is counted on the mass histogram (`h3PhiData`, projected on the cell).
With `from_fit: true` it would be the integral of the background model over [1.06, 1.08] instead.

Numbers of the 2026 HighIR production (22 October, offline efficiency), 10 multiplicity classes × 7 trigger-pT bins:
R = 1.28-2.19; σ_R/R = 0.06-0.72% (the fit's error); background over signal in the signal window B/S = 0.57-3.42
(B/(S+B) = 0.36-0.77). Since the subtracted term R·P_SB is 0.6-3.4 times the signal, a relative change δ of R moves
the yield by about δ·B/S: 5% on R is 3-17% on Y before the other species-independent factors.

### First: the count was not on the window (a mistake, corrected)

The mass histogram has 200 bins of 1.5 MeV/c² on [0.9, 1.2]. Their edges are 0.9 + k·0.0015: 1.059, 1.0605, ...,
1.0785, 1.08. So 1.08 is an edge, 1.06 is not: it cuts the bin [1.059, 1.0605]. The sideband was integrated with
`HistogramUtils::IntegralAndErrorPair`, which finds the bins of the ends with `FindBin(x ± 1e-5)` and takes them
whole: it counted [1.059, 1.08], 1 MeV/c² more than the window the pairs were selected in, i.e. the candidates in
[1.059, 1.06) are in N_SB and not in P_SB.

The excess, measured cell by cell as (count over [1.059, 1.08]) / (count with the cut bin taken for 1/3) − 1:

| mult \ pT(φ) | 0.4-0.8 | 0.8-1.4 | 1.4-2 | 2-2.8 | 2.8-4 | 4-6 | 6-10 |
|---|---|---|---|---|---|---|---|
| 0-1 | 4.89 | 4.91 | 4.48 | 4.78 | 4.71 | 4.63 | 4.73 |
| 1-5 | 4.88 | 4.95 | 4.46 | 4.80 | 4.76 | 4.60 | 4.72 |
| 5-10 | 4.87 | 4.95 | 4.47 | 4.84 | 4.78 | 4.60 | 4.70 |
| 10-15 | 4.85 | 4.94 | 4.49 | 4.84 | 4.72 | 4.62 | 4.65 |
| 15-20 | 4.89 | 4.95 | 4.49 | 4.83 | 4.74 | 4.66 | 4.70 |
| 20-30 | 4.89 | 4.96 | 4.48 | 4.89 | 4.85 | 4.58 | 4.71 |
| 30-40 | 4.90 | 4.97 | 4.49 | 4.87 | 4.80 | 4.68 | 4.69 |
| 40-50 | 4.90 | 4.98 | 4.48 | 4.97 | 4.82 | 4.61 | 4.65 |
| 50-70 | 4.92 | 5.00 | 4.52 | 4.91 | 4.85 | 4.62 | 4.69 |
| 70-100 | 4.95 | 5.04 | 4.56 | 4.92 | 4.90 | 4.68 | 4.72 |

(%, 2026 HighIR. The 2024 and 2026 productions have the same mass axis and the same `fitConfig.json`, so the same
cut bin; their excess was not measured.)

**Corrected** by counting the cut bin for the fraction of its width inside the window
(`HistogramUtils::IntegralAndErrorFractional`), i.e. assuming its entries spread evenly over its 1.5 MeV/c². The
slope of the spectrum across that bin, measured from its two neighbours in every cell, is −0.3% to +2.1% per bin,
which makes the even spread good to 1.5·10⁻⁴ of the sideband count. The variance of a partial bin is the fraction of
the bin's (the Poisson variance of the entries it stands for). This is the analysis's own method with the window it
always meant, and does not depend on the question below. Its effect, against the results before the correction:
R up by 4.46-5.04% in every cell, and

| | trends (|Δy| < 1, 0.5, 0.1) | in statistical errors | ratios to π (measured, extrapolated) | in statistical errors |
|---|---|---|---|---|
| π | −6.1 … −9.9% | −56 … −247 | | |
| K0S | −5.6 … −9.8% | −5.8 … −31 | K0S/π +0.07 … +0.69% | +0.12 … +1.16 |
| Ξ | −5.4 … −11.0% | −0.9 … −6.1 | Ξ/π −1.39 … +1.35% | −0.16 … +0.47 |
| Ω | −2.7 … −14.5% | −0.16 … −1.20 | Ω/π −5.14 … +4.33% | −0.26 … +0.39 |

The trends of every species fall by about the same amount, because R is the same for every species in a trigger
cell; the ratios between species keep only a residual, from how much the sideband subtraction weighs for each
species and associated pT.

### The question: the φ in the sideband

The sideband is not pure background. The tail of the φ line shape reaches [1.06, 1.08]: the fit puts there, as
n_sig × ∫_{1.06}^{1.08} f_sig, a signal S_SB that is this fraction of the candidates N_SB (%):

| mult \ pT(φ) | 0.4-0.8 | 0.8-1.4 | 1.4-2 | 2-2.8 | 2.8-4 | 4-6 | 6-10 |
|---|---|---|---|---|---|---|---|
| 0-1 | 0.36 | 1.29 | 1.74 | 3.56 | 4.33 | 3.03 | 1.81 |
| 1-5 | 0.40 | 1.43 | 1.90 | 3.87 | 4.67 | 3.16 | 1.79 |
| 5-10 | 0.44 | 1.58 | 2.06 | 4.16 | 4.92 | 3.26 | 1.80 |
| 10-15 | 0.48 | 1.70 | 2.19 | 4.38 | 5.13 | 3.33 | 1.80 |
| 15-20 | 0.51 | 1.80 | 2.30 | 4.57 | 5.28 | 3.39 | 1.83 |
| 20-30 | 0.55 | 1.95 | 2.44 | 4.80 | 5.44 | 3.45 | 1.81 |
| 30-40 | 0.61 | 2.14 | 2.62 | 5.07 | 5.64 | 3.48 | 1.79 |
| 40-50 | 0.68 | 2.34 | 2.81 | 5.34 | 5.78 | 3.52 | 1.79 |
| 50-70 | 0.78 | 2.66 | 3.05 | 5.71 | 5.96 | 3.53 | 1.78 |
| 70-100 | 1.01 | 3.35 | 3.56 | 6.26 | 6.08 | 3.41 | 1.74 |

(it grows with the signal-to-background ratio: with pT up to 2.8-4 GeV/c, and with multiplicity). The model accounts
for the histogram: the count on the window, N_SB, equals B_SB + S_SB (background and signal of the fit over [1.06,
1.08]) to −0.2 … +1.1% in all 70 cells, so the background model describes the sideband and the difference below is
the φ tail, not a mismodelling.

The two ways the code can compute R therefore differ by that tail:

    histogram (from_fit false):  R_hist = B_SR / N_SB = B_SR / (B_SB + S_SB)
    fit       (from_fit true):   R_fit  = B_SR / B_SB

R_fit / R_hist, per cell (both on the window [1.06, 1.08]):

| mult \ pT(φ) | 0.4-0.8 | 0.8-1.4 | 1.4-2 | 2-2.8 | 2.8-4 | 4-6 | 6-10 |
|---|---|---|---|---|---|---|---|
| 0-1 | 1.0025 | 1.0118 | 1.0160 | 1.0366 | 1.0526 | 1.0429 | 1.0214 |
| 1-5 | 1.0031 | 1.0134 | 1.0186 | 1.0409 | 1.0531 | 1.0411 | 1.0241 |
| 5-10 | 1.0038 | 1.0142 | 1.0208 | 1.0445 | 1.0562 | 1.0450 | 1.0275 |
| 10-15 | 1.0040 | 1.0162 | 1.0228 | 1.0471 | 1.0598 | 1.0429 | 1.0229 |
| 15-20 | 1.0048 | 1.0170 | 1.0227 | 1.0492 | 1.0640 | 1.0440 | 1.0204 |
| 20-30 | 1.0047 | 1.0184 | 1.0244 | 1.0499 | 1.0611 | 1.0443 | 1.0237 |
| 30-40 | 1.0059 | 1.0205 | 1.0260 | 1.0541 | 1.0655 | 1.0427 | 1.0235 |
| 40-50 | 1.0058 | 1.0221 | 1.0289 | 1.0566 | 1.0687 | 1.0455 | 1.0211 |
| 50-70 | 1.0074 | 1.0258 | 1.0309 | 1.0614 | 1.0706 | 1.0448 | 1.0223 |
| 70-100 | 1.0094 | 1.0329 | 1.0365 | 1.0655 | 1.0689 | 1.0454 | 1.0192 |

(+0.25 … +7.1%, against σ_R/R ≤ 0.74%; the pattern is the tail table's.) What R_fit gives instead of R_hist, both
corrected for the window:

| | trends | in statistical errors | ratios to π | in statistical errors |
|---|---|---|---|---|
| π | −2.85 … −3.50% | −20 … −75 | | |
| K0S | −2.77 … −3.14% | −2.4 … −8.7 | K0S/π +0.03 … +0.39% | +0.05 … +0.60 |
| Ξ | −2.70 … −3.43% | −0.32 … −1.72 | Ξ/π −0.44 … +0.68% | −0.04 … +0.19 |
| Ω | −1.17 … −4.46% | −0.08 … −0.35 | Ω/π −1.53 … +2.58% | −0.11 … +0.22 |

and against the results before any correction, R_fit gives trends −8.2 … −13.9% (π −9.3 … −12.5%, K0S −8.5 …
−12.3%, Ξ −8.2 … −13.9%, Ω −3.8 … −18.2%) and ratios K0S/π +0.13 … +1.06%, Ξ/π −1.82 … +1.81%, Ω/π −6.6 … +7.0%.

**Neither R is exact.** Write the sideband pairs as P_SB = B_SB·y_b + S_SB·y_φ, with y_b and y_φ the pairs per
candidate of a background candidate and of a φ (the latter is the result, per trigger, before the corrections). What
the subtraction must remove from P_SR is the background pairs of the signal window, B_SR·y_b (assuming background
candidates have the same pairs per candidate in both windows, which the sideband method assumes anyway). Then

    R_hist · P_SB = B_SR·y_b · [1 + f·(y_φ/y_b − 1)]       f = S_SB / N_SB, the tail fraction above
    R_fit  · P_SB = B_SR·y_b · [1 + (S_SB/B_SB)·(y_φ/y_b)]

- R_hist is exact if a φ and a background candidate bring the same pairs (y_φ = y_b); it removes too little if y_φ >
  y_b, too much if y_φ < y_b, by f·(y_φ/y_b − 1) of the subtracted term.
- R_fit always removes too much: the real φ correlations of the tail, scaled by R, by (S_SB/B_SB)·y_φ/y_b of the
  subtracted term. It is exact only if the tail carries no pairs.
- The exact subtraction is R_fit·(P_SB − S_SB·y_φ): it needs y_φ, the result itself, so it would be iterated
  (start from y_φ of R_hist or R_fit, compute Y, recompute the tail term; one or two steps should converge, since f
  is at most 6%).

**What we would like to know.**
1. Which R is the standard choice for a sideband subtraction with a sideband close enough to the peak to contain its
   tail: the candidate count (R_hist), the background integral (R_fit), or the iterated correction?
2. Is y_φ/y_b known or measurable here (from P_SR − R·P_SB per signal candidate against P_SB per sideband candidate),
   so that the size of the bias of each choice can be put on the result?
3. Should the sideband be moved further from the peak (e.g. [1.07, 1.09] or beyond), where the tail is smaller, at
   the cost of a background extrapolated over a longer distance? That needs a new production: the window is applied
   online.
4. Is the difference between R_hist and R_fit (the tables above) to be quoted as a systematic of the method, if the
   answer to 1 is not the iterated correction?

**Meanwhile.** The code keeps the method it had, R_hist (`from_fit: false`), now counted on the window the pairs were
selected in (the correction above). Measurements: `~/alice/claude-sandbox/sideband-check/` (the outputs of the three
versions) and `~/alice/claude-sandbox/tools/` (`sbexcess`, `sbslope`, `r3`), not in the repository.

---

## Run-condition (RCT) and other data-taking selections on the MC generated side

**Opened 21 November 2026.** O2Physics `phiStrangeCorrelator` (`EventSelectionProducer::defaultEventSelection`,
`cfgRCTLabel`, commit `973f0d902` on the branch `phistrange-ccdb-ownership`); here `EfficiencyCalculator::ComputeEventLoss`
and `CorrelationTaskBase::GenerateSpectraAndTrends`.

**Context.** The producer can now reject reconstructed collisions of data-taking intervals that the Run Condition
Table flags as bad for the chosen detectors (`RCTFlagsChecker`, label `CBT`, `CBT_hadronPID`, ...). It does so for
data and for MC reconstructed collisions; the generated MC collisions (`processMCGen`, `processMCGenWPhi`, INEL>0
only) do not see it. The same holds for the time-frame and ITS-ROF border cuts (`kNoTimeFrameBorder`,
`kNoITSROFrameBorder`) the MC reconstructed selection already applies. These selections are about the detector and
the data taking, not about the event: none of them depends on what the generator produced.

In anchored MC a generated collision has a BC, hence a run and a time, and `BcSels` carries the same RCT bits as
`EvSels`, so the selection can be applied on the generated side too. Two PWGLF tasks do it, as an option, default off:
`cascqaanalysis` and `v0qaanalysis` (`applyRCTOnGen` and `applyBcBorderCutsOnGen`, O2Physics #16463 and #16837,
"for a better efficiency interpretation"). Most tasks apply RCT on reconstructed collisions only.

**Where it enters here.** The event loss is generated collisions with a selected reconstructed collision over all
generated INEL>0 collisions (`ComputeEventLoss`), and it divides the trigger count on its own
(`effectiveTriggers /= eventLossCorr` in `GenerateSpectraAndTrends`). A selection applied to the reconstructed side
only lowers it by the fraction f of MC collisions it removes, and that fraction goes straight into the corrected
trigger count. In the per-particle signal loss over event loss it cancels, since the removal does not depend on the
event's content.

**Numbers.** None yet. f is measured by the producer itself: in an MC run with `cfgRCTLabel` set, the drop from the
bin "With at least a gen coll" to the bin "RCTFlags cut" of `hEventSelectionMC`. With MC anchored to good runs only,
f should be close to zero for the RCT. The border cuts remove collisions whatever the run; their fraction is the
drop over the bins "kNoTimeFrameBorder" and "kNoITSROFrameBorder" of the same histogram (not measured yet).

**The question.**
1. Should data-taking selections (RCT, time-frame and ITS-ROF borders) be part of the event loss, i.e. corrected for
   as an inefficiency, or applied to both the reconstructed and the generated MC collisions so that they cancel?
2. If they should cancel: is the BC of the `McCollision` (`BcSels`) the accepted way, as in `cascqaanalysis`?
3. Is it acceptable instead to leave the RCT out of the MC altogether, on the ground that anchored productions use
   good runs only?

**Meanwhile.** `cfgRCTLabel` stays empty in the MC productions used for corrections (there is then nothing to cancel)
and may be set in data. The border cuts are applied as before, reconstructed side only. O2Physics handoff, point 3.I.

---

## The Λ feed-down from Ξ decays

**What it is about.** The Λ (and anti-Λ) associated with a φ include those from Ξ decays, which are not primary. The
measurement wants the primary Λ, so the secondary ones must be removed.

**Options.**
1. A scale factor per pT bin (fraction of primaries) applied to the Λ spectrum, as for a single-particle measurement.
2. A feed-down correlation: the φ–Ξ correlation, folded with the Ξ→Λ decay kinematics, subtracted from the φ–Λ one.
   It keeps the angular structure, which a scale factor assumes to be the same for primary and secondary Λ.

**What the answer changes.** The Λ yields and the ratios Λ/π, anti-Λ/π and Λ/K0S. Whether option 1 is enough depends
on whether secondary Λ correlate with the φ like primary ones.

**The question.**
1. Is the subtraction below accepted for a φ–Λ correlation measurement, or is there a standard way in PWGLF?
2. The neutral Ξ is not measured: is the difference between the MC's Ξ0 and twice the charged one the accepted systematic?

**Meanwhile.** Implemented on 23 December 2026 as the inclusive V0 analysis does, per multiplicity class and Δy window: the
measured φ–Ξ spectrum folded in pT with the Λ per Ξ of the MC, subtracted from the φ–Λ one (`DESIGN_NOTES.md` section 13,
*The Λ feed-down*). It follows the Δy window of the Ξ, not the Δφ. Not on yet in any configuration: it waits for the MC
trains with its histograms.

---

## The kinematics of the reconstructed side of the efficiency: generated for φ, V0s and cascades, reconstructed for π

**Opened 2 December 2026.** `phiStrangeCorrelator.cxx` (the `McReco` tables), hence every efficiency map of
`mc_correction_task` and the WPDG closure.

**Context.** The efficiency is reconstructed over generated, `h4<X>MCReco` / `h4<X>MCGenAssocReco`. The denominator is
always in generated pT and y. The numerator is filled from the `McReco` tables of the producer, and there the
convention depends on the species: for the φ, the V0s (K0S, Λ, anti-Λ) and the cascades (Ξ, Ω) the table holds the
pT and y of the matched true particle (the mass is reconstructed); for the π it holds the track's reconstructed pT and
y. It has been so since the tables exist (φ 20 January 2026, K0S and π 21 February, Ξ July, Λ and Ω September). The
two are the two conventions of ALICE LF, and the LF tasks themselves do not agree on the rapidity. What each does,
read in O2Physics `master` on 2 December 2026 (line numbers of that day):

- **`PWGLF/Tasks/Nuspex/spectraTOF.cxx`**, the spectra of identified π, K and p (tracks). The numerator of the
  efficiency, the reconstructed primaries (`hpt_num_prm`, and `hpt_numtof_prm` with a TOF match, lines 2242-2247 and
  2474-2479), is filled at the reconstructed pT of the track, `track.pt()`; the denominator, the generated primaries
  (`hpt_den_prm`, lines 2547-2549), at the generated pT, `mcParticle.pt()`. The efficiency so corrects the bin
  migration too.
- **`PWGLF/Tasks/Strangeness/derivedlambdakzeroanalysis.cxx`**, K0S, Λ and anti-Λ. With `doMCAssociation` on, a
  reconstructed V0 matched to a true one is analysed at the true kinematics (lines 3031-3049): its pT is replaced by
  the transverse momentum of the sum of the daughters' true momenta (`pxPosMC() + pxNegMC()`, ...), its rapidities
  `yK0Short`, `yLambda` by those of the same true momentum. Everything after uses those: the reconstruction bitmap,
  where the rapidity cut is made (`computeReconstructionBitmap`), and the histograms filled in `analyseCandidate`. The
  selections on the V0's own quantities (radius, DCA, cosine of the pointing angle, ...) stay on the reconstructed V0.
  The generated V0s are counted at `ptMC()` and `rapidityMC()`.
- **`PWGLF/Tasks/Strangeness/derivedcascadeanalysis.cxx`**, Ξ and Ω. The reconstructed cascade passes the selection on
  its reconstructed quantities, the rapidity included (`|casc.yXi()|` or `|casc.yOmega()|` against `rapCut`, lines
  983-998) and the pT-dependent cuts at the reconstructed `casc.pt()` (pointing angle, radii, DCA of the daughters,
  the TOF requirement above `ptthrtof`); the histograms of the efficiency's numerator
  (`h{Positive,Negative}CascadePtForEfficiency`, lines 1654-1669) are filled at the true pT of the matched cascade,
  `ptmc = sqrt(pxMC² + pyMC²)` (line 1333). The mass-versus-pT histograms of the data-like analysis use the
  reconstructed pT (`recoPt`). The generated cascades are cut on their true rapidity (lines 1708-1718) and counted at
  their true pT.
- **`PWGLF/Tasks/Strangeness/cascadeAnalysisLightIonsDerivedData.cxx`**, Ξ and Ω in light-ion collisions: as
  `derivedcascadeanalysis`. The selection (`passedXiSelection`, `passedOmegaSelection`) cuts the reconstructed rapidity
  (`casc.yXi()`, line 439; `casc.yOmega()`, line 547); the numerator `h*Selected_truerec` (lines 1140-1181) is filled at
  the true pT, `ptmc` (line 1123); the generated cascades are cut on `rapidityMC` and counted at their true pT (lines
  1246-1279).
- **`PWGLF/Tasks/Strangeness/hStrangeCorrelation.cxx`**, the h-strangeness correlation, the analysis closest to this
  one. The task applies efficiency maps it reads from CCDB as a `TList` (`initEfficiencyFromCCDB`, line 936:
  `hEfficiencyTrigger`, `hEfficiencyK0Short`, `hEfficiencyXiMinus`, ..., in pT and η, or in pT, η, φ angle and
  multiplicity), per candidate at its reconstructed kinematics (`ptassoc = assoc.pt()`, `assoc.eta()`, lines 1465 and
  1531). The maps are built outside the code from histograms the task fills on MC:
  - the denominator in `processMCGenerated` (line 4407): `Generated/h<particle>` at the true `mcParticle.pt()`,
    `mcParticle.eta()` (and φ angle);
  - the numerator in the same-event processes run on MC with `doMCassociation`: the reconstructed V0s
    (`h<V0>EtaVsPtVsPhi`, line 3856) and cascades (`h<cascade>EtaVsPtVsPhi`, line 4065) matched to a true one
    (`mcTrue`), primary if asked, at their **reconstructed** `pt()`, `eta()`, `phi()`; the triggers
    (`hTriggerPrimaryEtaVsPt`, lines 3724 and 3893) at the reconstructed `track.pt()`, `track.eta()`.
  So the convention of the tracks for every species, V0s and cascades included, and in pseudorapidity η, not
  rapidity: its acceptance does not depend on pT and mass, which is why that analysis works in Δη.
  **Efficiencies in the mass regions.** The numerator of a V0 or a cascade is filled per region of its invariant mass,
  in units of the fitted width: the peak, |nσ| < `maxPeakNSigma` (5 by default), into `h<particle>EtaVsPtVsPhi`, and
  the sidebands, `minBgNSigma` < |nσ| < `maxBgNSigma` (5 to 10) on either side, into `h<particle>EtaVsPtVsPhiBg`. With
  the MC association both count true particles only: the peak's is the efficiency inside the mass window, which so
  includes the loss of the window itself, and the sidebands' counts the true signal that falls into the sidebands. The
  correlations are filled in the three regions (peak, left and right sideband, lines 1560-1562) with the same map: the
  `TList` holds one map per species (`hEfficiency<particle>`, no sideband map), so a single efficiency, whichever region
  it was built from outside the code, weights the candidates of every region. The trigger also has a resolution
  histogram, reconstructed pT against `mcOriginalPt()` (`hTriggerPtResolution`, line 3722), the only response matrix in
  any of these tasks.
- **This analysis, φ, V0s and cascades** (`PWGLF/TableProducer/Strangeness/phiStrangeCorrelator.cxx`, the `McReco`
  tables). The candidate is selected in the producer on its reconstructed quantities, the rapidity included: φ
  `|recPhi.Rapidity()|` (line 278), V0s `|v0.rapidity(v0Type)|` (line 596), cascades `|cascade.rapidity(cascadeType)|`
  (line 921), against `cfgYAcceptance` / `yAcceptance` (0.5), with the topological cuts and the daughters' PID. The
  matched candidate is then written with its reconstructed mass and the true pT, y and φ angle of the matched
  particle (lines 316, 679, 974), and `processParticleEfficiency` of the correlation task fills `h4<X>MCReco` with
  those. So the numerator is at the true pT with the cut on the reconstructed rapidity, as `derivedcascadeanalysis`.
  The true y is what lands on the y axis of `h4<X>MCReco`, which spans only |y| < 0.5: a candidate kept by the
  reconstructed cut with |y_true| > 0.5 (a K0S at y_rec 0.49, y_true 0.51) goes to the axis's overflow, and the
  framework, projecting inside the axis, leaves it out. So a candidate enters the numerator only if both rapidities
  are inside 0.5: the reconstructed one by the explicit cut in the producer, the true one by the histogram's range.
  None of the LF tasks above cuts both. How many candidates the second, implicit cut removes was not measured for
  these species (for the π, had it been written at the true y, it would have been 444 of the local sample).
- **This analysis, π** (`pionTracksMcReco`, line 1410). The track is selected on its reconstructed rapidity
  (`|track.rapidity(MassPi)|`, line 1234) and written at its reconstructed pT, y and φ angle, so the numerator and the
  rapidity cut both use the reconstructed kinematics, as `spectraTOF`.

In summary:

| | numerator pT | rapidity cut of the numerator |
|---|---|---|
| `spectraTOF` (tracks) | reconstructed | reconstructed |
| `derivedlambdakzeroanalysis` (V0s) | true | true |
| `derivedcascadeanalysis`, `cascadeAnalysisLightIonsDerivedData` (cascades) | true | reconstructed |
| `hStrangeCorrelation` (trigger, V0s, cascades), per mass region | reconstructed | reconstructed, in η |
| this analysis, φ, V0s, cascades | true | both: reconstructed (explicit, in the producer) and true (implicit, the histogram's y range) |
| this analysis, π | reconstructed | reconstructed |

In every task the selections that depend on pT act on the reconstructed quantities. The data are in reconstructed pT
and y for every species.

**What the LF derived data keep.** The MC builders of the derived data (`lambdakzeromcbuilder.cxx`,
`cascademcbuilder.cxx`, tables in `PWGLF/DataModel/LFStrangenessTables.h`) store both kinematics and leave the choice to
the analysis: the reconstructed candidate tables (`V0Cores`, `CascCores`) keep the reconstructed momenta, the associated
MC tables (`V0MCCores`, `CascMCCores`) the true momenta of the mother and of every daughter (`pxMC`, `pxPosMC`,
`pxNegMC`, `pxBachMC`, ...), with `ptMC()` and `rapidityMC()` derived from them. That is why each analysis task above
can choose differently. The generated candidates not reconstructed are stored only inside `rapidityWindow` (0.5) of
the true rapidity. Neither the builders nor the spectra tasks have a comment, an option or a histogram about the
resolution or the bin migration (the only response matrix is the trigger's in `hStrangeCorrelation`): the choice of
convention is not argued anywhere in the code.

**A way to measure it in the trains.** The `McReco` tables of this analysis keep one kinematics per species. Keeping
both, as the derived data do (two more columns), would give from one MC train the efficiency in both conventions and a
response matrix (reconstructed against true pT and y) per species, with an extra 2D histogram in the task: the number
this question needs, measured for every species rather than for the π alone on a local sample. An O2Physics change.

- **Reconstructed pT in the numerator** (the π): the map corrects efficiency and bin migration together, a bin-by-bin
  correction of data in reconstructed pT, exact if the MC spectrum shape is the data's.
- **Generated pT in the numerator** (φ, V0s, cascades): the map is the efficiency at the true pT, and the migration of
  the data across bins is not corrected. Small where the resolution is small against the bin width, which is the usual
  argument for V0s.

**Measured** (2 December 2026, local MC LHC24f4d through `O2Workflow/`, the π map with its numerator in reconstructed
and in generated kinematics, the rest identical): the efficiency changes by -1.8 % at 0.2-0.3 GeV/c, -1.3 % at
0.4-0.5, **+5.6 % at 0.5-0.6** and below 1 % from 0.6 to 3 GeV/c. The step is the TOF threshold of the pion
selection (TPC alone below 0.5 GeV/c, TPC and TOF above), which acts on the reconstructed pT: in generated pT it is
smeared, and pions selected without TOF fall into the bin above it. In generated kinematics 1051 pions of the sample
fall below 0.2 GeV/c and 444 outside |y| < 0.5. For φ, V0s and cascades the size of the migration was not measured.

**The question.** Is it right to keep two conventions in one analysis, the efficiency of the trigger and of the
strange species at the true kinematics and that of the π at the reconstructed one, or should one follow the other?
And if one: should φ, V0s and cascades move to the reconstructed kinematics (which the π measurement suggests for a
selection sharp in reconstructed pT), or is the generated one the right choice for them, as in the LF V0 analyses?

**What the answer would change.** The φ, V0 and cascade maps, the online weights read from them, and the WPDG closure,
which today sees no resolution for those species and sees it for the π.

**Meanwhile.** Both kept as they are (the π at reconstructed pT, as `spectraTOF`; the rest at generated, as
`derivedlambdakzeroanalysis`). A measurement of the φ and the K0S in reconstructed kinematics, the same local test the
other way round, would give the size of the difference for them.


---

## The fraction of primary π: measured on all pions, applied to those associated with a φ

**What it is about.** The π associated with a φ include those from weak decays (K0S, Λ, ...) and from the material,
which are not part of the measurement (`DESIGN_NOTES.md` section 13). The efficiency maps count primaries only (the
MC producer drops the secondaries before the pairs), so the π yields need the fraction of primaries $f_{prim}$ among the
pions counted. The trains record what is needed for it, from every pion the producer selects, with no φ involved:
`h2PionDCAxy` in data and the three MC templates `h2RecMCDCAxyPrimPi`, `h2RecMCDCAxySecWeakDecayPi`,
`h2RecMCDCAxySecMaterialPi` (`PionTrackProducer` in `phiStrangeCorrelator.cxx`), in pT and DCA_xy, after the DCA cut,
without a multiplicity axis in the trains so far; the next ones have it (`h3…`, O2Physics #19402, December 2026).

**Options.**
1. The inclusive fraction per pT bin, applied as a scale factor to the π yields, as for a single-particle
   measurement. It assumes that among the pions associated with a φ the share of secondaries is the one among all
   pions, and that secondary π correlate with the φ as primary ones do.
2. The fraction among the associated pions: the DCA_xy of the π of the pairs (an axis the correlation does not have
   today), or the MC fraction counted on the pairs. It keeps whatever the φ changes in the share of secondaries, for
   example more pions from strange decays in events, or regions of Δφ, with a φ.

**What the answer changes.** The π yields, and with them every ratio to the π (K0S/π, Ξ/π, Ω/π, Λ/π).

**The question.**
1. Is the inclusive fraction accepted for the associated pions of a correlation measurement, or does PWGLF expect it
   measured on the associated pions?
2. With only an inclusive fraction available, is it accepted integrated over multiplicity? The weak-decay share can
   grow with multiplicity (strangeness enhancement). The histograms of the trains so far have no multiplicity axis; with
   those of the next ones it could be measured per class.

**Meanwhile.** Option 1, integrated over multiplicity (the owner, 6 December 2026): the fraction from MC first, a
template fit of the data DCA_xy with the MC templates next. The fraction from MC is in since 8 December 2026
(`primary_fraction`, `"source": "mc"`, `"mult": "integrated"`); the data one is not, and the configuration refuses it.

---

## Muons and TOF mismatches under the π peak: background, or π?

**What it is about.** The purity of the associated π and the window efficiency $\varepsilon_{win}$ from data come from fits
of $n\sigma_{TOF}(\pi)$ for tracks inside the TPC window (`pi_tof_in_tpc`, `pi_tpc_in_tof`; `DESIGN_NOTES.md` section 13,
*The π*). The fit study of 11 December 2026 on the 2-3 December trains shows two components that the fit model does not
name (plots in `Figures/2026-12-11/pi_tof_in_tpc_fits/` and `pi_tof_muon_check/`, LowIR sum, multiplicity 0-100%):

1. **A shoulder on the left of the peak, which is muons.** At $p_T$ 0.3-0.4 GeV/c it sits at $n\sigma_{TOF} \approx -3.3$,
   width about 0.9: where a muon is expected from the time of flight (between $-3.0$ and $-4.9$ for $|\eta| < 0.8$ and a
   resolution of 80-100 ps; electrons at $-7$ to $-12$, mostly rejected by the TPC window). A refit of the data points
   with a Gaussian added for it gives $\mu/\pi$ = 2-3 % at 0.3-0.4 GeV/c, in every multiplicity class tried (0-1, 20-30,
   70-100, 0-100 %), 0.6-1.1 % of the π inside the window [-3, 3]. Above 0.4 GeV/c the muons move into the π peak (about
   $-1\sigma$ at 0.7 GeV/c, $-0.6\sigma$ at 0.9) and the fit can no longer tell them apart: freed, the muon component
   takes 3 to 15 % depending on its starting point, i.e. it trades with the π shape. The TPC does not separate them
   either ($|n\sigma_{TPC}| < 3$ keeps them). So **no fit of these data measures the muons where they are inside the
   window**, and the present purities count them as π (the purity `pi` is 0.9999 at 0.3-0.4 GeV/c, where the TOF shows
   the 2-3 %).
2. **A broad pedestal under the peak**, on both sides out to $\pm 10\sigma$, which the selected model describes with a
   wide Gaussian ($\sigma \approx 5$) whose mean sits at its lower limit (+2), and which a flat exponential describes worse
   (AIC worse by $10^3$-$10^6$). Its shape is that of TOF mismatches: tracks with a wrong TOF hit. At 0.6-1 GeV/c it is
   about 1 % of the counts inside the window and it is what makes the purity `pi` 0.986-0.992 there, where neither K nor
   p can be (they are many σ away at those momenta).

**Data against MC true primary π** (`h4PionTPCTOFnSigma` of the data against `h4RecMCPionTPCTOFnSigma` of the MC, both
LowIR sum of 2-3 December, $|n\sigma_{TPC}| < 3$, MC normalised to data in $|n\sigma_{TOF}| < 1$; plots `datamc_pt*.png`
in `Figures/2026-12-11/pi_tof_muon_check/`). The MC histogram has true primary π only (the all-candidates one is filled
in data only), so it is the shape of the π alone:
- the flat pedestal far from the peak is in the MC π as well, at the same height on the left at 0.6-0.8 GeV/c: the
  mismatches there are mostly π;
- on the right the data have a long tail that the MC π do not (data/MC 2.5-6 in [3, 6] at every $p_T$), and the MC peak
  sits about 0.3σ to the left of the data one: the tail of the TOF time response, not simulated. It is π, and it is
  most of what the fit's broad Gaussian takes as background;
- on the left, data/MC is 5.2 in [-6, -3] at 0.3-0.4 GeV/c, 1.6 at 0.4-0.5 and 1.0 ± 0.1 above: the muon shoulder,
  absent from the MC π, moving into the peak;
- inside the window, data exceed the MC π by 2.5 % at 0.3-0.5 GeV/c and by 0.6-1.4 % from 0.5 to 2 GeV/c. That is an
  upper bound on what is not a primary π there, if the MC core is right (the widths agree within 5 %), and it includes
  the π tail that MC lacks.

So the present fit removes as background about 1 % that is π (the TOF tail), at 0.6-1 GeV/c, and keeps as π the
muons, 2-3 % at 0.3-0.5 GeV/c. The two errors go in opposite directions and are not the same size at the same $p_T$.

**Options.**
1. Muons as background. Their share inside the window from MC (the MC pion producer counts only true π today, by origin,
   for $f_{prim}$; it would need the selected candidates by true species, an O2Physics change), applied as a correction
   to the π yields. A muon from the decay in flight of a π is a π decayed after the vertex, so the question is tied to how
   the efficiency counts it (whether the map's numerator has them, as reconstructed π or not at all), and to the
   secondaries of $f_{prim}$.
2. Muons left in, if the efficiency map counts them the same way in MC (a decayed π reconstructed as a muon-like track
   is then in numerator and data alike).
3. Mismatches as π: a mismatched track inside the TPC window is mostly a π with the wrong time, so it is not a
   contamination of the π sample; the purity should then not remove it, and $\varepsilon_{win}$ should count it in the
   denominator (as the MC one does since 3 December, except for the tracks beyond the $n\sigma$ axes).
4. Mismatches as background, as now: they are removed from the purity and from $\varepsilon_{win}$ alike.

**What the answer changes.** The π yields by about 1 % at 0.6-1 GeV/c from the mismatches, and by up to 2-3 % at low
$p_T$ from the muons (where they are not removed), hence every ratio to the π.

**The question.**
1. Are the muons among TPC-selected π (from π decays in flight, and the primary ones) treated as background of the π
   yield in PWGLF, and how is their share estimated where TOF cannot separate them: MC, or a fit with a fixed-position
   muon template?
2. Are TOF mismatches inside the window counted as π (signal) or removed? Is there a standard mismatch template (random
   hits) for $n\sigma_{TOF}$ fits?

**Meanwhile.** The fit model as selected on 11 December 2026 (`fitConfig_2026_<P>_02dicembre.json`): muons counted as
π, mismatches as background. Neither is corrected.

---

## The systematic uncertainty of the extrapolated yields and of their ratios

**Opened 2 January 2027.** The systematics, not implemented yet; `SpectrumExtrapolator`.

**Context.** The spectra are measured above a lowest $p_T$ and extrapolated to zero with a fit (Lévy-Tsallis, blast wave
for the π). The results are the integrated yields against multiplicity, and above all their ratios (Λ/K0S, Ξ/π, ...). The
systematics come from repeating the analysis with variations (φ sideband, mass window, candidate cuts, fit models).

**Numbers** (2026 HighIR production of 12 December, offline efficiency, $|\Delta y| < 0.5$, before the feed-down
correction): the extrapolated part of the yield, from the highest to the lowest multiplicity class.

| K0S | Λ | anti-Λ | Ξ | Ω | π |
|---|---|---|---|---|---|
| 0.1% | 29-46% | 30-47% | 24-34% | 19-41% | 25-28% |

(Ω: with large uncertainties, the ratio extrapolated/measured of the lowest class is 1.7 ± 0.8.)

**Options.**

- **A. One extrapolation.** The variations give a systematic band on the measured spectrum. The spectrum is fitted with
  stat ⊕ syst errors, and the systematic of the yield is found by moving all its points by ±1σ together and refitting
  (the method of `YieldMean`). Simple, and little sensitive to the fluctuations of the single fits. It assumes that all
  the points move together, and the band does not say what two species have in common: in a ratio the two systematics are
  added in quadrature, unless a common part is estimated in another way.
- **B. Every variation extrapolated.** Each varied spectrum is fitted and integrated like the nominal one, and the
  systematic is the spread of the yields, and of the ratios, each taken within one variation. The correlations in $p_T$,
  between species and between multiplicity classes are then followed. Example: a sideband that raises both K0S and π by
  2% gives 0 on K0S/π, and 2.8% with A. Each variation is refitted, so for a species with few counts (Ω) a part of the
  spread is statistical.

In both, the choice of the fit function and of its range is a source of its own, from other functions and ranges, and
the central value can be taken from a fit with stat ⊕ syst errors.

**The question.**

1. Is B accepted for the systematic of the extrapolated yields and of their ratios, or is A expected?
2. With B, is the central value still to be taken from a fit with stat ⊕ syst errors, although the variations are
   fitted with statistical errors only?
3. With A, how is the part common to two species, or to all multiplicity classes, estimated for the ratios?
4. With B, how is the statistical part of the spread removed for the rare species: a Barlow criterion on the measured
   yields, or on the extrapolated ones?

**Meanwhile.** Nothing is computed yet. The design takes B as the quoted uncertainty, the central value from a last fit
with stat ⊕ syst errors, and A as a check. The two are never added: they describe the same effects.
