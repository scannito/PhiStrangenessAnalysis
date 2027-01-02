# Design notes — open items

Three parts, kept in one file so that what is open is in one place:

- **Part I. Decided but not done**, or *found but not fixed*: written after the refactoring session of 31 July 2026,
  extended on 3 August, reorganised on 13 October, brought up to date with the code on 2 December. Items are ordered by
  how much they matter, not by how much work they are.
- **Part II. Opinions (Claude), not decisions**: a second voice on the design, written on 15 and 20 October 2026, with
  where each opinion stands (II.6).
- **Part III. Fit and RooFit: what is left after the research** of `RooFitKnowledge/`, item by item, with the note that
  holds the evidence.

What has been resolved moves to `DESIGN_HISTORY.md`, together with the reasoning that led to it. Read it before
reopening a closed question: several of the fixes recorded there look wrong out of context. Until 2 December 2026
Parts II and III were the files `DESIGN_NOTES-CLAUDE.md` and `RooFitKnowledge/ROADMAP.md`, the names the history uses.

---

# Part I. Decided but not done

## 1. Split CorrelationTaskBase in two

`CorrelationTaskBase` currently does five jobs: loads corrections and purities,
extracts correlations from the THnSparse, normalises and builds the spectra,
extrapolates, and computes trends and cross-species ratios.

The first three need the heavy containers. The last two need **only the spectra**,
which are already written to `PhiAssocSpectra.root`. That file boundary is the
natural seam, and it is the same pattern already used between `PhiFitTask` and
`CorrelationTask`.

**Task A — containers to spectra.** Corrections, purities, extraction,
normalisation, writing the spectra.

**Task B — spectra to results.** Extrapolation, measured and extrapolated
multiplicity trends, extrap/measured ratios, cross-species ratios.

### Why it is worth doing

- **Systematics force the split anyway.** A systematic uncertainty on a spectrum
  is the spread over N varied runs of Task A, so it does not exist until all of
  them have finished. Extrapolation consumes that spread - `SpectrumExtrapolator`
  now takes it through `SetSystematicSpectrum` - which makes extrapolation a step
  that runs *after* the whole set, not inside the task that produces one member of
  it. As long as the two live in one task, the extrapolation can only ever see
  statistical errors, whatever machinery is bolted onto it.

- **Mixed provenance.** Task B can take `K0S` from a correlation task run without
  PDG matching and `Xi` from one run with it. Today a ratio between two species
  is only computable if both were produced by the same task, hence by the same
  method — which is exactly the constraint we want to lift (see "Per-particle
  choice of PDG matching").
- **Re-running the cheap half.** Extrapolations and ratios can be redone without
  repeating the extraction. The projection caches exist to work around this; a
  dedicated task makes it structural.
- **Dependencies.** Task A would lose `ExtrapolationModelFactory`,
  `SpectrumExtrapolator` and `ExtrapConfigManager` - the whole spectral-model
  machinery, which today is included by every path that goes through the
  correlation task, i.e. by the whole data analysis. Task A also loses
  `AnalysisConstants`: the particle mass in `AssocParticleConfig` is used *only*
  by `ExtrapolateSpectrum`, so that struct reduces to name, dirName and binning.

The division is honest: A knows about detector effects and corrections, B knows
about particle masses and spectral models.

### Prerequisite (done)

`PhiAssocSpectra.root` had to carry two things before task B could read it, and now does: the **multiplicity binning
stamp** (written with the ptPhi one at the scheme level, `CorrelationTaskBase::Terminate`), because task B would loop
over the multiplicity classes of spectra produced elsewhere; and the **relative normalisation uncertainty per
multiplicity class**, `h1NormalisationRelError` (`IONames::kNormalisationRelError`), kept out of the bin errors
because it is 100% correlated across the bins of a spectrum, and needed by whoever builds the trends.

### The canvases the tasks draw (inventory of 2 November 2026, on main 639e75b)

Counted in the code and in the outputs of one chain in the sandbox (2026 high-IR data, the MC that feeds it, the
2026 WPDG closure). A *summary* is drawn from objects the task also writes; a *diagnostic* needs state that exists
only during the run.

| Task | Canvases | In one run | Kind | Derivable from the files |
|---|---|---|---|---|
| `PhiFitTask` | `cFit_Phi_<cell>`: mass fit, model, pulls | 70 | diagnostic | no: the RooFit model and the fitted parameters are not saved (`FitQuality` records the fit's status, not its parameters) |
| `DataCorrectionTask` | `cFit_<key>_<cell>[_sourceBinning]` | 2020 | diagnostic | no, as above |
| | `canvas<key>Purity[_sourceBinning]`, purity per multiplicity class | 10 | summary | yes |
| `MCCorrectionTask` | `c_<particle>_{Efficiency,SignalLoss}[_sourceBinning]` | ~20 | summary | yes |
| | `c_<particle>_SignalLossOverEventLoss[...]` | ~10 | summary | yes: the ratio is written since 10 November (`SigLossOverEvLoss/MultBin` since 2 December) |
| | `c_Pi_WindowEfficiency`, with `nsigma_window` (since 1 December) | 1 | summary | yes |
| `CorrelationTask`, `CorrelationWPDGTask` | `cSpectra_<p>_dy<dy>` | 12 | summary | yes |
| | `cSpectraExtrap_<p>_dy<dy>`, spectra down to pT = 0 with the fitted model | 12 | summary | yes: the `_extended` spectrum is written with its `TF1` attached |
| | `cTrend_Meas/Extrap_<p>`, `cRatio_...` (extrapolated over measured) | 12 | summary | yes |
| | `canvasRatio_<num>_<den>_MultTrend`, species ratios | 3 | summary | yes |

The debug canvas of `ExtrapolateSpectrum` is commented out (a parked switch, CLAUDE.md) and not counted.

What they weigh, on disk: `Purity.root` 15.0 MB of canvases against 0.2 MB of everything else; the phi fit file
0.5 MB against 0.01; `PhiAssocSpectra.root` 1.0 MB against 1.1; `Corrections.root` 0.1 MB against 0.2.

- **Every summary is derivable from what the files hold**, about 90 canvases per chain in nine families. They can
  leave the tasks with no new data written.
- **The diagnostics are the mass fits**, 2090 canvases and 99% of `Purity.root`. They can leave the tasks only once
  a fit leaves a record of its parameters (Part II, II.2.4), a separate piece of work.
- **The summaries couple each task internally**: a canvas is created in one place (`Init`, `SetupTrendHistograms`)
  and found again by name to be drawn on (`RequireCanvas`, `GetCanvas`), in six families of `CorrelationTaskBase`,
  three of `MCCorrectionTask` and one of `DataCorrectionTask`. Task B of this section would hold most of them.

### Plots: deterministic components, composed (decided 3 November 2026)

The need, as the owner put it: plots that change from one request to the next, asked for in words, without writing
code. Until now each request was a new macro written by Claude (45 in `~/alice/claude-sandbox/plots`, outside the
repository): about six recurring designs (purity overlays per class in a particle x file grid, grids of fit canvases,
comparisons across files with a ratio pad, joined pads with a shared axis, an external reference with a systematic
band, tables of numbers), each written again in 100-150 lines. None of them read a stamp, used `IONames` or
checked an axis before dividing; missing objects were skipped and non-finite bins drawn as 0. They drove decisions
(the fitConfig choice, the comparison with the preliminary) without a review. A check of 3 November found their
numbers right where it looked (the sideband windows of `k0ssideband.C` and `xisideband.C` fall on bin edges), but
only because of how the axes happen to be made.

**The rule.** Deterministic components in the repository decide what is read, what may be compared and how anything
is computed; a plot asked for in words is only a composition of them, with its cosmetics (legend position, ranges,
order, fonts) as free parameters. Nothing the components do not provide is improvised in a macro: a request that needs
a new operation, kind of series or layout adds it as a component first, reviewed and checked like any code. A study
that computes a new quantity (sideband purities, the propagation of the map errors, the sigma_R shifts) is analysis
code in the repository, writing a file with provenance, and the plot draws that file.

**The components** (both review agents, two rounds):
- the names a plot looks up, all from `IONames`: those of the fit canvases (`cFit_Phi_`, `cFit_<key>_` and their
  `Fits/<key>` directory), of the purity and efficiency summaries, of the trend and ratio canvases, of `Summary`;
- a series found by meaning: (file, scheme, section, kind, species, |Δy|, interval) to the histogram and its stamps,
  names built forward with the builders, never parsed back;
- one comparability check: the same X axis (`RequireSameAxis`) and the mult, ptPhi and
  ptAssoc stamps, a missing stamp a `Logger::Warn`;
- the operations on series, a closed list: ratio (with the `Divide` option required), sum,
  scale, each through the comparability check;
- layouts in `CanvasManager`, which has the ratio and grid canvases already: joined pads with a shared axis, legends
  that can span pads;
- style in one place, used by the summaries and by every composition;
- non-finite bins counted and reported through `Logger::Warn`, never drawn as 0;
- a description of what was resolved (files, objects, binnings, warnings) before drawing;
- the canvas saved in a `.root` file next to the image, so that a legend or a label can be moved by hand in ROOT's
  editor without a new request.
Compositions are compiled (CMake or ACLiC `.C+`): the interpreted mode does not start in this environment, and a
`throw` from a check may not reach a `catch` under Cling (CLAUDE.md, Cling constraints).

**The standard summaries** are drawn by the task that wrote the objects, at the end of `Terminate`, by functions of
the same components reading the directory just written: the plots stay in the data file, cannot be older than the
data, and a TBrowser reader sees no change; redrawing an old file in a new style is the same call. A plot task in the
chain, with a file of its own, was considered and set aside: a second file, a block in every chain, and plots that
outlive their data when a producer is rerun alone.

**Before the summaries move** (done on 3 November, in main since 10 November): `MCCorrectionTask` writes the signal loss over the event
loss as a histogram (`SigLossOverEvLoss/MultBin`, computed by `EfficiencyCalculator::DivideByEventLoss`; it existed only in a
canvas); the style left the written objects: it goes on the drawn copy, `CanvasManager::DrawStyledCopy`, and
`EfficiencyCalculator` lost its `color` parameter. Not yet: the colours still live in `AnalysisSettings` and are chosen
by `multBin % 10`, so two classes share one beyond ten; they move with the style component. The curves attached to the
extended spectra keep their style (solid and dashed tell the main fit from the high one) until the function that draws
that family decides it. The summaries then move one family at a time,
each step checked for identical data and, since `CompareRootFiles` skips canvases, for identical histograms inside
the old and the new canvases.

**What stays as it is:** the mass-fit canvases (`PhiFitTask`, `DataCorrectionTask`), drawn from the model as it was
fitted. They can leave only once a fit leaves a record from which its model is rebuilt by the same function that built
it (Part II, II.2.4); rebuilding it from `fitConfig.json` could draw a curve other than the one fitted, with no error.
If the 15 MB of `Purity.root` matter before then, a key switches them off.

**`phiplot`** (branch `plot-on-demand`, deleted on 4 November without being merged) was not taken further: its
catalog parsed names back (written when they carried an index). The thin specification over the components that this
section left possible was built after all, on `plots` (`phistrangeplot`), once the owner asked to request plots in
words without writing code.

**Where it stands (2 December 2026).** The plan was carried out on the branch `plots` (phases A to G: the components,
the summaries drawn from the files, `phistrangeplot` with its specification and its front end; `PLOTS.md` on that
branch explains each). It comes to main one piece at a time, plotting last, and the branch is then rewritten as a few
commits by function rather than rebased: the small `IONames` fixes and the retirement of `comparison_task` are in
(518570a, 22c1b35); then the presentation in `CanvasManager` (the palettes, which also ends the `multBin % 10`
colours), the records of what a file holds and the spectra stamps per section, the components with the summaries,
and last `phistrangeplot`.

---

## 2. Per-particle choice of PDG matching

`CorrelationWPDGTask` differs from `CorrelationTask` along two independent axes:

- the **trigger**: `h3PhiMCGen` vs `h3PhiData` — a task-level choice, since there
  is one φ;
- the **associated container**: `ClosureMCGen` vs `DataSignal` — this could
  become a key in each entry of `associated_particles`.

Generalising only the second covers the mixed case (PDG matching for species
where the conditions for doing without it are not met, no matching for the
others) without touching the structure. Do it *after* splitting
`CorrelationTaskBase`, not before: it adds
responsibility to a class that already has too much.

---

## 3. DynamicRooFitter: what it does not do yet

`DynamicRooFitter` is the only fitter, used by both `PhiFitTask` and `DataCorrectionTask`;
how the TF1-based `FitPhiSignalAndBkg` came to be retired is in `DESIGN_HISTORY.md`.
What follows is what the engine still lacks.

### Small things found while measuring it (14 October 2026)

The decision to build one fitter per configuration, and the numbers behind it, are in
`DESIGN_HISTORY.md` (*The fitter is built once per configuration*). Two things came out of
that review and are not done (a third, `RooFit::NumCPU(4)`, which did nothing, was removed;
a comment in `DoFit` says why and points at the measurement):

- **The constructor sets process-wide RooFit state** (`RooMsgService::instance()
  .setGlobalKillBelow(RooFit::WARNING)`, on every construction).
  Anything that builds a fitter silences RooFit's INFO messages for the whole program. It
  belongs in the two entry points, with the other process-wide state. A fix, with RooFit's messages routed through
  `Logger`, is parked on the branch `wip/roofit-messages`, under the owner's review.
- **`DoFit()` must be called before anything reads the result**, enforced by a throw in the one accessor every
  reader goes through ("call DoFit() first"). It works; the order is a coupling the interface does not express.
  Not worth restructuring on its own, since the object has to stay alive for `DrawFit`
  anyway.

### The signal window in units of the peak's width (30 December 2026)

**The width.** $\sigma_{eff}$ is half the shortest interval that holds 68.27% of the fitted signal pdf, over the
observable's range (`DynamicRooFitter::Peak`): the sigma for a Gaussian, and for any other peak a width that counts the
tails. The `sigma_sig` of a DSCB is its core's, and of a DSCB+Gaussian that of one component. The window is
centre ± n·$\sigma_{eff}$, the centre being the middle of that interval and not `mean_sig_0`, which in a DSCB+Gaussian is
up to 1.7 MeV from the peak and jumps between neighbouring cells. "n widths" is not a Gaussian probability: the fraction inside
is computed from the fit and written next to the purity (`h1<key>SignalFraction_<class>`, its error at fixed window), and applied to nothing: the
efficiency stays the one without a mass window (the owner, 30 December 2026), the window being meant to hold about
all the signal.

**n.** 5 is the nominal and 4 the variation (the owner, 30 December 2026). Measured on pp 2026 LowIRae, 0-100%, over the pT
bins: ±5 widths hold 98.3-99.8% of the fitted signal, ±4 97.7-99.3%, the fixed windows of today 98.2-100%.

**What exists.** `data_correction_task` writes, next to every purity, the centre and the width of its fits, and for each
species cut in mass online `h2PeakMap<key>.root`, for the CCDB: pT (the analysis binning, which is the pairs') ×
{centre, width}, from the fits integrated over multiplicity.

**The framework does not choose the window** (the owner, 30 December 2026). Fixed or n widths is a choice of the wagon; the
purity of a species is always integrated in the window its train applied, and `integration_range` is refused in its
section of the fit configuration (left to the φ alone); the correlation compares the two per pT bin. The π too, in nσ:
`pidTPCMax` or `pidTOFMax`, after the detector in the name of the histogram fitted. Before, the window was
written in the fit configuration and compared with the train's, and `n_width_integration` integrated each cell in the widths
of its own fit, a window no pairs were counted in. The price: a purity needs an input with its train configuration and
the window on.

**Where it reads it.** The new O2Physics task always writes the edges it applied, with the fixed window too, and
`TrainConfig::OnlineMassWindow` reads them from there, per pT, stopping when they are not there; the fixed
`rangeM<species>Signal` of the options serves only the trains before it. The two are told apart by the option `nMassWidths`
being there, its value never read: a train with it still records the fixed range, perhaps unused, and taken for the window of
the pairs it would pass every check. What O2Physics must write, whenever `select<species>InSigRegion` is on, per species and
next to its pairs, in the species' pT binning:
`<device>/phiStrangenessCorrelation/phi<species>/p<species>MassWindowLow` and `...High`, `TProfile`s filled once per job:
a merge adds the bins of a histogram and averages those of a profile.

**What is missing**, in this order:
1. O2Physics: `nMassWidths` (0: the fixed window of today) and `ccdbMassPeakPath`, the map; the two profiles, always. The efficiency
   MC keeps the window off, with a check.
2. The maps in the CCDB: `uploadToCCDB.py` uploads them as `HYConfigs/CCDB/h2PeakMapsUpload.yaml` declares, refusing a map
   on which the task stops, as every job of its run range would: a pT bin without a peak, or pT edges other than the wagon's,
   declared there (`pt_edges`). A bin without a peak is a cell without data, left at 0 by `data_correction_task`: until 31
   December 2026 it held the peak of a fit to nothing (Ω with 0.8-1.2 emptied: centre 1.6725, width 2.6 MeV/$c^2$). The
   efficiency maps are uploaded with their empty bins instead, the task dropping and counting the candidates in them. The
   maps of the Ξ and the Ω end at 6.5 with the trains of 2 December 2026, at 6.4 in the task: they wait for new trains.
3. n = 5 and n = 4 as subwagons that both read the producers' tables: they share one mass spectrum, and
   `data_correction_task` stops because their windows differ. It needs a way to say which device a purity is for, or the
   subwagons that select their own candidates (`...InTask`), which have a spectrum each.

### One range for everything: the observable's range is also the fit range and the plot range

Today `observable.min`/`max` in `fitConfig.json` builds the `RooRealVar` (`DynamicRooFitter.h:62`), and that
single range is used for everything: the `RooDataHist` imports only the bins inside it, the likelihood runs over
it, the window and sideband fractions are normalised to it (`NormSet(*obs)`), and `DrawFit` builds its frame and
pull axis on it. There is no way to show more of the spectrum than is fitted, or to fit less than is shown.

That couples two decisions of different weight. The fit range changes the numbers; the plotted range should not.
The Xi section shows the cost: commit 3e2878a (27 August) narrowed the Xi range from [1.2, 1.4] to [1.29, 1.36],
and the Xi purity dropped by a median 0.074 (`RooFitKnowledge/09-fit-quality-and-yields.md`, section 9.1). Whether
that was a fit decision or a display one, the configuration cannot say. Note also that RooFit silently widens the
range to the histogram's bin edges, so the Xi fit actually runs on [1.289, 1.361] (`RooFitKnowledge/05-...`, 5.6).

Two ways to separate them, in increasing order of risk:

- **A plot range used only by the drawing.** Keep the observable's range as the fit range and add an optional
  `plot_range` that only `DrawFit` reads: draw the data histogram over the wider range and the curves over the
  fit range (mark where the fit stops). No number changes, so the key can stay optional (the rule in `CLAUDE.md`,
  *Configuration*, asks to declare only keys that change a number). This is a drawing change only.
- **A fit range narrower than the observable** (`obs->setRange("fit", a, b)` and `fitTo(..., Range("fit"))`). It
  changes the physics and RooFit has measured traps here (`RooFitKnowledge/05-datasets-plotting-gof.md`, sections
  1-2; `04-...`):
  - in an extended fit restricted to a range, `nsig` and `nbkg` refer to the WHOLE observable range,
    extrapolated (toy: ns + nb = 8430 for 5867 events in the fit range). The window yield `nsig * fraction` with
    the fraction normalised to the whole range should stay consistent, but this was not tested on the project's
    models;
  - the plot normalises a fitted curve to the fit range automatically, and a component drawn with
    `RelativeExpected`, as `DrawFit` does, comes out inflated by 1/(range fraction) (toy: 4351 for ns = 3026), so
    `DrawFit` would need changing too;
  - `IntegrateBins`, toys and `RooMCStudy` need `obs->setBins` equal to the histogram's bins inside the range
    (`RooFitKnowledge/04-...`, `07-...`), and bins are selected by their centre.

The first is cheap and probably what is wanted most of the time; the second needs a validation on real cells before
it is used. Not started; which of the two (or both) is the owner's choice.

### Future direction: arbitrary N-component decomposition in DynamicRooFitter

Currently, `DynamicRooFitter` supports composite models within `sig_model` or `bkg_model` via `+`
(relative fractions `frac_sig_0`, etc.) and `*` (`RooProdPdf`). However, at the top level the
architecture enforces a strict two-component macro-decomposition:
$$\text{Model} = N_{\text{sig}} \cdot \text{sigPdf} + N_{\text{bkg}} \cdot \text{bkgPdf}$$

**Current limitations:**
- **Yield extraction**: `ExtractYieldsAndPurity` only returns aggregate integrals for `sigPdf`
  and `bkgPdf`. Yields and propagated covariance uncertainties of individual sub-components
  (e.g., secondary signal peaks, resonance impurities, or reflection backgrounds like $K^{*0}$
  or $\rho$) cannot be extracted independently.
- **Diagnostics and plotting**: `DrawFit` only draws `Sig_Plot` (red) and `Bkg_Plot`
  (green); sub-components are not individually plotted with distinct styles/colors or separate
  legend entries.

**Planned extension:**
- Generalize `DynamicRooFitter` to accept an arbitrary list or map of $N$ top-level components
  (each declaring its role: primary signal, secondary signal, combinatorial background, resonant
  contamination), each with its own independent extended yield variable $N_i$.
- Extend `ExtractYieldsAndPurity` and `FitResults` to return per-component yields and propagated
  covariances.
- Extend `DrawFit` to plot each component individually with configurable visual styles and
  legend entries.

### Future direction: RooWorkspace persistence (Decoupling Fit from Extraction & Systematics)

Currently, `PhiFitTask` and `DataCorrectionTask` execute the MINUIT fitting (`DoFit()`) and the yield/purity
extraction (`ExtractYieldsAndPurity()`) in a single pass in memory. If an analyst wants to vary the
integration window ($N\sigma$ vs fixed range, sideband boundaries) or perform systematic variation
studies on the signal extraction, the entire compute-intensive fitting loop over hundreds of $(p_T, \text{mult})$
bins must be re-executed from scratch.

**Proposed architecture (inspired by `IntroRooFit.C`):**
- **Fit phase (`SaveFitToWorkspace`)**:
  `DynamicRooFitter` fits each bin once and imports the fitted composite model (`model`), the binned
  data (`RooDataHist`), the observable (`obs`), and the covariance result (`RooFitResult`) into a
  `RooWorkspace` within the task's output ROOT file.
- **Extraction & Systematics phase (`LoadFromWorkspace`)**:
  Downstream tasks can re-instantiate `DynamicRooFitter(ws, cfg, ...)` directly from the stored
  workspace. They can evaluate multiple integration ranges, sideband subtractions, and yield integrals
  instantaneously using the preserved covariance matrices without ever invoking MINUIT again.
- **Portability & Inspection**:
  The full analytical models and data distributions are preserved in the ROOT file, allowing
  physicists to inspect fit quality interactively in ROOT or generate updated ALICE-styled diagnostic
  canvases without rerunning the full data chain.

### Future direction: Fit quality monitoring, convergence diagnostics, and evaluation error handling

Currently, `DynamicRooFitter::DoFit()` returns `fitResult->status()`, but downstream tasks (`PhiFitTask`,
`DataCorrectionTask`) do not systematically track convergence codes, covariance matrix quality, or parameter
boundary behavior across batch fits.

A baseline from the measurement in `DESIGN_HISTORY.md` (*The fitter is built once per
configuration*), 14 October 2026, with the real mass histograms of
`AnalysisResults_136_2026_PtMod_23luglio.root` and the real `fitConfig.json`: of the cells
fitted, `status` is 0 for 28 of 340 (`k0s`), 126 of 260 (`xi`) and 16 of 360 (`pi_tpc`);
it is **3** for 310, 134 and 338 of them, and 304, 303 or 1 for a handful (3 in total per
cell would mean, in MINUIT's codes, an estimated distance to the minimum above the
tolerance). Nothing reads these values today. **Caution before drawing a conclusion:**
those fits are per *source* bin, not the merged analysis bins `DataCorrectionTask` fits, and the
per-bin overrides in `fitConfig.json` are keyed by the analysis index, so some cells used a
different override than the real run would; and it was not checked whether status 3 means a
bad fit here or the usual outcome of this setup. The number says only that the status
cannot be left unread: if it is the usual outcome, the audit described below has to be
tuned so that it does not flag 90% of the fits.

**Recorded since 21 October 2026.** Every fit of `PhiFitTask` and `DataCorrectionTask` now leaves a row in
`{binning_name}/FitQuality` (README, *Fit quality*): the raw status, covQual, edm, minNll, invalid evaluations and
parameters at a limit, and one warning per section and binning with what is flagged. Nothing reads it yet to decide
anything; what follows is still open, and the first run says how much there is. Purity 2024, analysis binning:
flagged 31 of 100 k0s fits (20 with invalid NLL evaluations; note 09 traced those to the Chebychev2 background), 54 of 70 xi (all
`sigma_sig` at its lower limit: 188 of 260 at the source binning, as note 09 found), 83 of 100 pi_tpc (67 with
covQual < 3), 70 of 100 pi_tof (58 with `slope_bkg` at a limit); 2026 alike, plus 3 empty pi_tof cells. φ fits:
56-60 of 70 per file, `c1_bkg`/`c2_bkg` at a limit in 25-47 of them and covQual < 3 in 26-38. Not every flag is a bad fit
(a limit can be a physical bound): that is the judgement the record exists to make possible.

**1. Convergence and covariance matrix diagnostics:**
- In RooFit/MINUIT, a converged fit with full covariance error propagation satisfies `status == 0`
  and `covQual == 3` (accurate covariance matrix).
- Lower values of `covQual` (e.g. `1`: forced positive-definite, `2`: full but made positive-definite,
  `0`: approximate) mean that parameter errors and propagated yield uncertainties cannot be trusted.
- **Done**: the audit is central (`FitQualityRecorder`, the record and the warning above). **Open**: nothing
  downstream reads the record, so a compromised cell is flagged but neither excluded nor marked in the results.

**2. Evaluation errors and parameter-at-limit detection:**
- When MINUIT calculates numerical gradients via finite differences, it tests parameter variations
  $\theta \pm \delta$. If a trial point produces negative PDF values ($f(x) \le 0$) or mathematical
  domain errors, RooFit generates an *evaluation error* and assigns a large penalty to $-\ln L$.
- **Benign vs. pathological errors**:
  - *Benign*: Normal exploratory gradient steps in early iterations; MINUIT discards the step and
    converges cleanly inside the physical region (`status == 0, covQual == 3`).
  - *Pathological*: Range or model misspecification in the JSON configuration (e.g., background
    polynomial permitted to dip below zero, width parameter allowed to reach $\le 0$, or a parameter
    colliding with its hard boundary `min` or `max`).
- **Log control strategy**:
  - `PrintEvalErrors(-1)` completely suppresses all evaluation error output, eliminating log pollution
    but also hiding symptoms of ill-bounded configurations.
  - `PrintEvalErrors(0)` offers a clean middle ground: zero per-step spam during minimization, but a
    single summary line at the end if evaluation errors occurred (`Notice: N evaluation errors...`).
  - Programmatic tracking, **done**: `numInvalidNLL` and the parameters at a limit are columns of the record, and
    the warning names them. The log control (`PrintEvalErrors`) is not set: RooFit's default applies.

---

## 4. Name objects by interval, not by index

Done on 23 October 2026, the fit and extrapolation overrides included: `DESIGN_HISTORY.md`, *Objects and
overrides named by interval*. The number is kept so that references to the sections after it stay right.

---

## 5. Known bugs, not yet fixed

**`hIntegral_tmp` in `SpectrumExtrapolator` is degenerate when the integral is
≤ 0.** It was left alone while the class had to match `YieldMean` number for
number, because the reference behaves the same way. The reference left the chain
in `6c78e4c`, so that reason is weaker now: it can be fixed, provided the fix is
recorded as a deliberate departure from `YieldMean`.

**Unknown keys are not rejected.** A key that no task reads passes in silence.
`use_legacy_extrapolation` showed the cost: after the legacy branch was removed it
stayed in `globalConfigDatapp_OnlineEffonly.json` (a coarser-binning configuration, deleted on
22 October 2026), set to `true` in three blocks,
which then ran `SpectrumExtrapolator` while declaring the opposite - the
configuration-that-lies case from `CLAUDE.md`. The key has been removed from that
file (13 October); nothing would catch the next one. Rejecting unknown keys needs
each task to declare the keys it reads, `inherits` resolved first, so it is a
larger change than it looks.
What is done (17-18 October): every block whose set of keys is closed and has optional
keys refuses an unknown one (`JsonConfig::RequireKnownKeys`): the sections and nodes of
`fitConfig.json` and `extrapConfig.json`, the entries of the arrays (`associated_particles`,
`yield_ratios`, `mc_particles`, `purity_particles`),
`global_binning` and the entries of `corrections.particles`. The blocks whose keys are all
required (`purity_sources`, the top of `corrections`, `acceptance_efficiency`) were given it
on 17 October and had it removed on 18 October: there a typo already stops as a missing key. What is left is the case above: the task
blocks themselves, where `inherits` mixes keys that different tasks read.

*The way to close it, and to stop maintaining the lists (idea, 18 October, agreed with the
user, not designed).* `RequireKnownKeys` is not redundant: `Require*` and `Optional*` only see
the keys the code asks for, so a misspelled **optional** key (`calculate_purty`,
`dir_nme`, `signal_los`) reads as "not written" and the fallback applies in silence; only a
check of every key present catches it. Where every key is required (`acceptance_efficiency`) it adds
little. Its real cost is that the list of keys is a second copy of the reads, kept aligned by
hand (a key added to the code and not to the list is refused: loud, but one more rule to keep
in step). The fix is to derive the list instead of writing it: read a block through a small
object that records every key asked for (`Require*`, `Optional*`, `Try*`) and, at the end,
refuses any key present and never asked for:

```cpp
JsonConfig::Reader r(node, ctx);
auto name  = r.RequireString("name");
auto label = r.OptionalString("label", name);
r.RequireAllRead();   // any key present and never asked for stops the run
```

One source of truth, and the same mechanism on the merged block of a task, at the end of
`Init`, would close the task-level case above: what the task did not read is unknown. The point
to design is the keys a task reads only conditionally (`extrapolation_config_file` with the
extrapolation off, `corrections_file` where no map is read from it): they must count as read, or
be declared as known-but-unused, or every configuration that switches a feature off would be
refused.

**`mcclosure pp` stops at its first task.** Since `65a2c76` ("Remove duplicates in json
configs", 13 August) the blocks `phi_fit_task_{offline,online}_efficiency_{2024,2026}` in
`globalConfigMCClosurepp.json` are empty (`{}`) and inherit nothing, so `PhiFitTask` stops
with `'input_data_file' missing in JSON!`. Before that commit the generic blocks read
`MCClosure/AnalysisResultsMCclosure_136_7maggio.root`; which files the 2024 and 2026 blocks
should read is the user's to say. Found on 16 October 2026 while running the chain to check
the corrections refactoring; left for later on the user's request, and that check was done
without `mcclosure`. `globalConfigMCClosureppref.json` was changed by the same commit and was
not looked at.
It also blocked `globalConfigComparisonpp.json` (found on 19 October 2026): its closure comparisons
read `MCClosurewPDG_OnlineEff_{2024,2026}` and `MCClosureGen_{2024,2026}_PhiAssocSpectra.root`, which
date from 12 August, before the binning stamps. The file went with `comparison_task` (2 December 2026); the
closures come back as plots of the two files, once the `mcclosure` runs have made them again.

**The extrapolated error of a species depends, in the last digits, on what was fitted before
it.** Found on 16 October 2026 while checking the corrections block: with only the K0S efficiency
changed (integrated to binned), the errors of the extrapolated trends of Pi and Xi
(`h1MultTrendExtrap_*`, `Ratio_Extrap_Meas_*`, `Ratio_Xi_Pi_Extrap_*`) moved by 1e-14 to 6e-12
relative, their contents and every measured quantity unchanged. No physical weight, but it means
some state survives from one extrapolation fit to the next (a minimiser, a `TF1`, a cached integral:
not looked into). With identical inputs the outputs are identical bit for bit, which is what the
before/after check relies on; a check that changes one species must expect the others' extrapolated
errors to move at that level. Seen again on 18 October: `run_mode: "optimized"` and `"legacy"` with the 1D
engine give the same contents and extrapolated K0S trend errors that differ by up to 3.5e-12 relative (the
two modes fit in a different order). Runs of one mode on the same inputs are identical.

**The L2 signal cache does not say which settings produced it.** Found by the review of
19 October 2026. With `use_signal_cache` (since 27 November 2026 `projection_cache: "signals"`) the final signals of a cell are read back as they were
written, and they already carry the mixed-event normalisation and the corrections. Nothing records
which `me_normalization` (or `apply_mixed_events`, or `corrections`) made them: a run with `fit` and the
cache off, then one with `bins_at_zero` and the cache on, gives the first run's numbers (up to 9.6% on
the K0S) under a provenance that says `bins_at_zero`. The hole existed for the corrections before; the
declared normalisation widens it. Since 27 November each section of the cache carries the provenance of the run that
built it (the merged block, `me_normalization` included: `DESIGN_HISTORY.md`, *The projection cache stamped per
section*), so the settings are written down; nothing compares them on read, and provenance never stops a run. The
general fix, rather than one check per key: stamp the section with the settings that change its numbers, and refuse
a mismatch on read, as `RootIO::RequireMatchingBinningStamp` does for the binning.

**A key retired by a migration still passes when a parent declares its replacement.** Found by the same
review. `RejectReplacedKey` was dropped on 19 October because the required `corrections` stops a
configuration that was not migrated. But a child block that still says `"apply_efficiency": false`, and
inherits `corrections` from a migrated parent, satisfies the required key through the parent and runs
with the parent's corrections, in silence: the "off must be a value" trap of `CLAUDE.md`. A table of
retired keys was considered and set aside (one more list to grow with every rename); this is the
strongest argument for the key-recording reader described above, which refuses any key a task did not
read.

**ROOT's own warnings are not in the end-of-run summary.** ROOT prints through its own error handler, not
`Logger`, so `RunAnalysisChain`'s count of warnings never sees them. Measured on 21 October 2026, data pp at
`25fe5fb`: the log holds 323 `GSLError` 18 (round-off in an integral), 182 `TF1Helper::IntegralError` (the error of
an extrapolated bin known to less than the 1e-6 asked for), 5 `GSLError` 22 (an integral divergent or slowly
convergent) and the `IntegralOneDim` lines around them, while the summary says "1 distinct warning". The ones seen
so far are harmless (the extrapolation study of `OldComparison/extrapolation/` counts them in its programs too),
but a ROOT message that matters would pass the same way. A `SetErrorHandler` that hands `kWarning` and above to
`Logger::Warn` would put them in the count; what to do with the hundreds that are expected is the open part.

**The efficiency maps go to the CCDB through `Macros/uploadToCCDB.py`** (since 16 November 2026), driven by
`HYConfigs/CCDB/h2EffMapsUpload.yaml`; why it is built as it is, in `DESIGN_HISTORY.md`, *The CCDB uploader*. It
replaces `Macros/uploadToCCDB.C`, whose defects (two datasets on one path, nothing checked, everything hard-coded) were
listed here on 21 October. Each object carries metadata saying where it comes from (MC train and wagon, framework
commit, when it was made, correction mode, a hash of its content), read from the provenance `mc_correction_task` now
writes into every file for the CCDB next to `ccdb_object` (`RootIO::WriteCcdbFile`). Open:

- **The first real upload was made on 2 December 2026** (upload id `f1564b77fcb3`): the 14 maps of the `_epswin` blocks
  (2026 general-purpose MC of 2 December, seven particles, HighIR and LowIR by run range) to
  `Users/s/scannito/EffMaps/pp26_perIR/h2EffMap`, as `h2EffMapsUpload.yaml` declares. `uploadToCCDB.C` was deleted after
  it, as agreed with the owner, together with its ACLiC products.
- **A path is uploaded once** (`h2EffMapsUpload.yaml`, its header): new maps go to a new path, since a train record
  holds the path and not the object. The strangeness-injected maps will go to `Users/s/scannito/EffMaps/pp26_perIR_strinj`
  when their `_epswin` blocks exist. Per-period maps are not needed: one path with a map per interaction-rate class,
  by run range, read with `perPeriodEfficiency` (section 13), covers every period, LHC26ah included, which falls
  inside the LowIR range and is not analysed. The macro's other targets (`pp26_updated`, `pp26/perIR_Updated`) are
  not carried over.
- **Not uploaded:** the 3D maps (`h3EffMap`) and the purity maps (`h2PurityMap*`), which `data_correction_task` also
  writes as files for the CCDB, with their provenance since the same day.
- **The other half of the trace:** from a data train to the object it read. The train record has the path
  (`ccdbEfficiencyPath`), not the object; `ccdb->get` returns the newest object valid when the job ran. A lookup of
  the path as it was when the train ran, written into the train record by `downloadHYOutput.py`, would close it;
  it needs the time the train ran, which the record does not hold yet.
- **What is in the CCDB today.** The dry run lists every object at a path (`/browse`). On 16 November
  `pp26_lowIR_updated/h2EffMapPhi` held one object, full validity, created 21 October 2026 20:42 UTC, without
  metadata; `pp26_lowIRaf_updated/` held nothing.

**Background-ratio uncertainty is computed but not propagated.** `bkgRatioAndError`
now reaches `h2TriggerBkgRatio`, but `CorrelationCalculator` still scales the
sideband by an exact factor. Adding it per bin would be wrong: σ_R is fully
correlated across the Δy bins of a cell, so quadrature at integration time would
dilute it. It should either be propagated as a per-cell scale uncertainty or
treated as a systematic. Decision pending.

*Measured on 27 October 2026* (2026 HighIR, offline efficiency, the 2026 block of `correlation_task`, `run_mode:
"legacy"`): R + σ_R in one trigger-pT bin at a time, all classes together, seven runs against the nominal, the
shifts summed in quadrature (independent fits). σ_R/R itself is 0.06-0.72% per cell (larger at high trigger pT), the
background under the peak 36-77% of the signal region. On the extrapolated trends (|Δy| < 1) it moves the yield by
0.15-0.17% at 0-1% and 0.02-0.10% elsewhere, nearly the same for every species of a class: it acts almost like a
normalisation, and cancels in the ratios between species (≤ 0.05%, against statistical errors of 0.4% and more).
Against the statistical error of the trends it matters for the π only (0.16% against 0.09% at 0-1%, the same order
elsewhere), a fifth of it for the K0S, nothing for Ξ and Ω; |Δy| < 0.1 is the same. Comes from the same fit as the
trigger count, so the two are correlated (`QUESTIONS_FOR_EXPERTS.md`). Natural home: an R ± σ_R variation of the
systematics driver. The runs and the macro are in `~/alice/claude-sandbox` (`rshift-out/`, `plots/rshift.C`).

**The extrapolation warning says more than it knows** (26 October 2026). `SpectrumExtrapolator::FitOrWarn` warns that
"the yield below is NOT an extrapolated one. Do not use it" whenever ten fits in a row end with a status other than 0,
on the assumption that the covariance is then unusable, `TF1::IntegralError` returns 0 and the extrapolated part is
dropped. In the data runs of 26 October (2024 and 2026, the π blast-wave over 0.2-3 GeV/c) it fired for five cells,
and in every one the yield was extrapolated all the same: the π extrapolated/measured ratio is that of the neighbouring
cells and of the other two procedures (1.335 against 1.335 and 1.338 in 2024, offline, |Δy| < 1, mult 20-30%; with the
π's single fit dropped, both sides would go and it would be 1), and `warnIfEmpty`, which measures exactly that symptom, stayed silent.
A status other than 0 does not mean an unusable covariance. The warning should say what was observed (the status) and
leave "not extrapolated" to `warnIfEmpty`; as it stands it tells the reader to throw away a good point.

**The `WTrigger` corrections are the minimum-bias ones** (27 November 2026). The data blocks
`correlation_task_online_efficiency_no_phi_*` correct the associated yields of φ-triggered events with the event loss
and the signal loss / event loss of `*_WTrigger_*_Corrections.root`, made by `mc_correction_task` from the `WTrigger` MC
trains (`eventSelectionType` 1, `processMCRecoWPhi`, `processMCGenWPhi`): both are meant to be measured in events with a
φ. No `WTrigger` train applied the φ condition, on either side. Measured on all 34 `WTrigger` outputs downloaded through
`effBatchDownload.yaml` (20 July to 23 November, pp and pp_ref): in every one of the 22 that have a no-trigger twin the
event loss and the ratio match the twin to the third or fourth digit (2026 HighIRac, 22 October: 0.6631 and 1.149 for
the K0S, against 0.6634 and 1.149), and the task counts all the selected reconstructed events (1.17·10⁹) while the
producer flags 6.0·10⁶ with a φ. Two causes in O2Physics, both independent of the configuration, which was right:

- *Reconstructed side.* The task's filter was
  `(eventSelectionType == 0 && defaultSel == true) || (eventSelectionType == 1 && defaultSel == true && phimesonSel == true)`.
  DPL has no expression operator for a `Configurable` against a number (`Framework/Expressions.h`, `BINARY_OP_NODES`:
  `Configurable` only against a node or a column), so `eventSelectionType == 0` went through `Configurable::operator T()`
  and became a C++ constant when the `Filter` member was built, with the default 0: the filter was `defaultSel` alone,
  whatever was configured. The `if (eventSelectionType == 0)` in the process code read the configured 1, which is why
  the φ maps of the `WTrigger` files are empty. The one-level filter of the branch,
  `selectionLevel > as<uint8_t>(eventSelectionType)`, goes through `as<>`, a placeholder that DPL updates from the
  configuration.
- *Generated side.* `PhimesonCandidatesMcGen` was indexed to `Collisions` and filled with the `McCollision` index, so
  `processMCGenWPhi`, over `McCollisions`, received the candidates of the whole DF: every event of a DF with one
  candidate in the window passed. Fixed by `6062e25b5`. With `trueGenPhi` the true φ was also written with a mass of
  0, outside the window, so no generated event passed: fixed by `8fad67fd5`.

Measured with the merged code (`36fded884`) on a local MC AO2D (LHC24f4d, 112408 generated INEL>0 events,
`O2Workflow/`), the two definitions of a generated event with a φ (`trueGenPhi`, an option of `phi-meson-cand-producer`):

| | events with a φ, generated / reconstructed | K0S | π |
|---|---|---|---|
| no condition (minimum bias) | 112408 / 80960 | 1.131 ± 0.007 | 1.137 ± 0.004 |
| `trueGenPhi` 0: a generated K⁺K⁻ pair in the window | 3494 / 204 | 1.005 ± 0.10 | 1.022 ± 0.08 |
| `trueGenPhi` 1: a generated φ → K⁺K⁻ | 1509 / 90 | 1.055 ± 0.16 | 1.036 ± 0.12 |

The columns K0S and π are signal loss / event loss; the errors treat the counts in reconstructed events as independent
Poisson, an upper bound. The φ condition matters (1.00-1.05 against 1.13); the two definitions do not differ within
this statistics, while the classes do: about 57% of the events with a K⁺K⁻ pair in the window have no generated
φ → K⁺K⁻ (1 − 1509/3494). This measurement does not choose between them; the owner chose 0 (30 November): the
trigger of the `WTrigger` trains on the reconstructed side (`processMCRecoWPhi`) is a K⁺K⁻ candidate in the window,
combinatorial pairs included, and 0 defines the generated trigger the same way, so the event loss compares one trigger
at two levels. The argument for 1 was what the data consumers measure, the sideband-subtracted pairs of a true φ,
since every one of them runs with `eventSelectionType` 0; the combinatorial pairs are expected to grow faster with
multiplicity than the φ (not measured), so the two classes would differ in multiplicity, which is what signal loss
and event loss depend on. A train with more statistics can show whether the difference is visible.

What follows, in order: the `WTrigger` MC trains are rerun with the merged code (`36fded884`) and `trueGenPhi` 0 (done:
train 818910 of 2 December, general-purpose 2026 only, read by the `_epswin` blocks, whose φ trigger works); `mc_correction_task`
is rerun on the `WTrigger` blocks (done for `_epswin`) and the `no_phi` blocks after it (with the data trains of
December). The `_updated` `WTrigger` blocks still read the trains of 22 October. The data trains do not change: every data consumer of the correlation, `OnlineEfficiencyNoPhi`
included, runs with `eventSelectionType` 0, the sideband subtraction; 1 is only for the `WTrigger` MC trains, whose
signal loss and event loss are applied here, never online (the consumers in section 13, *Where the two sides touch*). The check on the first new train: its event loss differs from the twin's, and the
events counted by the task are those the producer flags. Until then the `no_phi` results carry minimum-bias
corrections.

---

## 6. Physics questions still open

**The phi line shape below 0.8 GeV/c is a Voigtian, and nobody knows why yet (24 October 2026).** The phi fit is a
P-wave relativistic Breit-Wigner convolved with the resolution (`RelBWKK`) on `BkgMattia`, everywhere except the first
pT bin, 0.4-0.8 GeV/c, where `fitConfig.json` sets the Voigtian cell by cell (ten overrides, one per multiplicity
class: an override key is a whole cell). Measured on the production of 22 October: from 0.8 GeV/c the mass-dependent
width describes the asymmetry near the KK threshold that the Voigtian cannot (mult 15-20%: chi2/ndf 4-9 against 26-48,
with either background); at 0.4-0.8 it is the other way round in all ten multiplicity classes (chi2/ndf 12-64 against
2-29), with yields 1.4% apart. A guess, not checked: at low phi pT the single-kaon pT cut removes more pairs with slow
kaons in the pair frame, which sculpts the line shape near threshold. The MC reconstructed phi line shape, with the same
selection, would say. Until then the Voigtian stays in that bin, and the difference is a candidate systematic.

**The background of the π TOF purity fit assumes where the kaons are (24 October 2026).** Measured on the
production of 22 October (model study in the sandbox, after phase 3 of the RooFit research, Part III). In nσ_TOF(π)
a slower particle sits on the right (positive), a faster one on the left. The background of the π TOF fit is a
Gaussian for the kaons plus an exponential for the mismatched tracks, and the Gaussian is held at least 5σ from the
pions with a width of at most 2.5. What that rests on:

- **Where the kaons are.** Where their peak is in the range, its free position falls smoothly with pT: 8.9σ at
  2.0 GeV/c, 8.1 at 2.2, 7.5 at 2.4, 6.8 at 2.6, 6.2 at 2.8, about 5.9 at 3.0, 5.8 at 3.6, 5.4 at 3.8 (source bins,
  width 0.5-1.5). Up to the last π TOF bin (4 GeV/c) the kaons stay beyond the 5σ limit, which there does not bind:
  with the limit at 3σ the fits find the same position and purity. **Above about 4 GeV/c the kaons come within 5σ,
  and the limit has to be revisited (pT dependent), or it would push them out of the window and overstate the
  purity.**
- **What the limit stops.** At 1.5-1.6 GeV/c, with the limit at 3σ, the fit put a narrow Gaussian (width about 1) at
  +3σ, ΔAIC 5e4-6e4 better, purity 0.011-0.026 lower. Not the kaons: on the trend above they are beyond 10σ there,
  out of the range. Taken to be the late tail of the TOF response of the pions themselves (time walk, mismatch),
  which the signal's right tail (DSCB alpha2/n2) also describes: the two compete for it, and the limit keeps it in
  the signal. Below 1.5 GeV/c the Gaussian sits on the 5σ limit in most fits for the same reason. Not verified with
  an independent reference (MC, or TPC and TOF combined).
- **Electrons.** Faster than pions, so on the left: scaled from the kaons' separation, about −1.4σ at 1.6 GeV/c, inside
  the [−3, 3] window. Today they would count as pions. The fits show no left-side component that the signal does not
  describe; their weight is assumed negligible (below 1e-3 on the purity) and was not measured. A check: a small
  Gaussian at the expected electron position, and the fraction the fit gives it.

The same pattern - a flexible background taking the tail of a signal shape that does not describe the peak - was
found for the K0S below 1.2 GeV/c (purity 0.008-0.010 under the sideband estimate with Chebychev3/Bernstein and a
single DSCB; within 0.002 with a DSCB + Gaussian signal). The physics constraint, or a better signal shape, is what
decides between a background and a tail; the fit's likelihood cannot.

**Cells where the mixed event is empty at zero.** *Where it stands (2 December 2026):* for Ξ and Ω, where they were,
the mixed event is pooled over multiplicity since 26 November (`me_mult: "integrated"`, the next entry), and the 470
such cells of 2023 became none; what is left is two sideband cells of LHC26ag, empty even pooled, which now affect
every class of their cell. The rest of this entry is how it was found. Since 19 October 2026 a mixed event that
cannot be normalised goes through `Logger::Warn` instead of passing in silence, and the first `data pp`
run showed where: the **sideband** mixed event of the **Ξ**, multiplicity **70-100%**, associated pT
**4.2-6.5 GeV/c**, is 0 at Δy = 0 for the four φ pT bins from 2 GeV/c up (2-2.8, 2.8-4, 4-6, 6-10), in every
task and year (24 warnings). There the sideband is divided by raw mixed-event counts instead of a mixed
event scaled to 1, then subtracted from the signal: those cells are not corrected as the others are.
It has always been so; the numbers did not change, only the silence. What to do is the user's call: drop
the sideband subtraction in such cells, normalise with a wider window or the fit, merge the cell with a
neighbour, or stop the run.
The fit is no way out as it stands: with `me_normalization: "fit"` and the 2D engine (one block,
`data pp` 2024, 19 October) the same four cells give a0 = -0.059 in the first (left unnormalised) and a
fit status 1 in the other three, whose a0 is used as it is.

**The mixed event pooled over multiplicity (proposed 12 November, implemented 26 November 2026; what is still open is
at the end of *Implemented*).** Today each cell
(species, multiplicity class, φ pT, associated pT, signal or sideband) is divided by its own mixed event, which has
only about 3.4 times the statistics of the same event. For the rare species and the sparse cells this gives the
empty cells above, same-event pairs dropped where the mixed event has no entry (`Divide` says nothing), a ratio
SE/ME biased upward where the mixed event is sparse (E[1/ME] > 1/E[ME]), and a noisy normalisation whose error is
not propagated. A study of 12 November (outside the repository) measured:
- **the shape in Δy does not depend on multiplicity** within statistics for K0S, Ξ and Ω (χ²/ndf about 1, each cell
  against the pool without it); the π, with about 10⁷ pairs per cell, shows a real dependence of about 1-1.5 % at
  the edges of |Δy| < 1;
- **it depends strongly on φ pT and associated pT, by 10-25 %**: the Δy acceptance comes from the η acceptance
  converted into y, which depends on pT and mass. So: pool over multiplicity, never over pT;
- **pooled over the ten classes**, about 10 times more statistics, no empty cell left except 2 sideband cells of
  LHC26ag; the yields move by 1-5 % at |Δy| < 1 where statistics are fine (π, K0S, merged Ξ and Ω), by tens of
  percent for the Ω of 2023 and of single LowIR periods, whose current numbers are not reliable at that level.

The h-strangeness correlation analysis (analysis notes of September 2024 and May 2026) builds the mixed event per
multiplicity, z vertex (2 cm), trigger pT and associated pT, normalised on the average of the bins at Δη = 0, finds
it poorly filled (in O2Physics the mixing stays within one time frame), and takes one z-vertex bin and the pT
integral as default; in May 2026 its h-cascade systematics list the mixed event "as a function of multiplicity"
among the variations, so its default appears to be integrated over multiplicity too (a reading of the variation
list; section III-B still describes it per class). It can integrate over pT because it works in Δη, whose acceptance
does not depend on pT; in Δy we cannot.

It is a framework change. The O2Physics task needs nothing: its mixed event is already filled per multiplicity
class, and summing the classes is done here. The only lever online is statistics, `cfgNoMixedEvents` (the depth
of the mixing buffer), at the cost of CPU in the trains.

**Implemented (26 November 2026), after the design review of both agents:** `me_mult: "binned" | "integrated"`, the
vocabulary of `acceptance_efficiency.mult`, required in every entry of `associated_particles` (per species, below). The mixed event has a
cell of its own (`CorrelationCalculator::Request::meCell`, a cut with its name): with `integrated` it is the projection
over the whole multiplicity axis (`AxisToCut::Whole(0)`, which equals the sum of the classes since the analysis
binning is the file's), named after the union (`mult0-100`). A projection cache holds its last build only (a rebuild
empties the section, `ClearOwnSection`), so a run with the other value stops at the missing mixed event. With `integrated` the union's
mixed event is projected again for every class, the same object each time (a cost, not a difference). Refused with
the 2D engine until its shape is checked. Before it: the
sideband and mixed-event containers are required to have the signal's axes (`RequireSameAxesAsSignal`, the P1 of the
study), when the containers are read; a projection cache built before that was not checked. Still open:
- the systematic for Ξ and Ω (the per-class mixed event measures mostly their statistical noise; pooling over
  neighbouring classes is the candidate), the owner's call;
- the pooled mixed event is shared by every class, so its per-bin errors and its normalisation are 100 % correlated
  across classes; the trends treat them as independent (with P3, the normalisation term belongs at trend level, with
  N_eff = (Σw)²/Σw² where the containers are weighted online);
- the online-efficiency blocks pool their weighted mixed event too; their shape against multiplicity was not tested
  (the owner: not refused, looked at if something does not add up);
- a pooled mixed event still empty at zero (2 sideband cells of LHC26ag) now affects every class of its cell (P5).

**Why per species (measured 26 November 2026, 2023, offline- and online-efficiency blocks, ratio integrated/binned
of the per-trigger spectra).** `binned` reproduces the previous output exactly (every file compared). With
`integrated`:
- at |Δy| < 0.1 the π and K0S do not move (1.000-1.003), the normalisation being there;
- at |Δy| < 1 they acquire a **slope in multiplicity**: π 1.009 (0-1 %) to 0.988 (70-100 %), K0S 1.031 to 0.980. It
  is the real dependence of the shape on multiplicity, landing on the classes at the edges since the pool is
  dominated by the classes with most statistics; for the K0S of 2023 larger than the study's estimate on the merged
  LowIR (0.984-1.008). The slope is the observable, so the π and K0S keep their own mixed event;
- the Ξ moves by 0.81-1.07 per class with no pattern, the Ω by much more, some yields negative either way: the noise
  of the per-class mixed event, which is what pooling removes. The 470 cells of 2023 whose mixed event could not be
  normalised (divided by raw counts) became none;
- run time +4 %.
Owner, 26 November 2026: `binned` for π and K0S, `integrated` for Ξ and Ω; "at most they are all set alike", and the
full chain on every dataset will be run.

**Spectra in Δφ: to be looked at (30 October 2026).** `projection_axis: "delta_phi"` is supported in principle, the
2D engine projects on Δφ, but it is refused at `Init` in every engine for now, at the owner's choice: what a spectrum
in Δφ is has never been defined. `ConstructSpectrum` integrates each cell over |x| < `delta_y_limits`, and
`GenerateSpectraAndTrends` divides the spectrum by 2 × limit, the Δy acceptance the spectra are normalised to; on the Δφ axis neither the window nor the
normalisation means anything (|Δφ| < 1 is not an acceptance). Before lifting the refusal
(`CorrelationTaskBase::InitCommonFlags`): which Δφ window, if any, defines the spectrum; what it is
normalised by; which limits replace `delta_y_limits` (a separate key, so that a Δy configuration cannot be read as Δφ
by accident); and what the trends and ratios built on it mean. The normalisation of the mixed event in Δφ, below, is
the other half.

**Δφ in the 1D engine: which normalisation of the mixed event? To decide.** Recorded on
18 October 2026. `CorrelationCalculator` has two engines, and they differ in more than the
normalisation:

| | 1D engine (`Extract1D`) | 2D engine (`Extract2D`) |
|---|---|---|
| projection | SE and ME projected **at once on Δy**, integrated over Δφ | SE and ME projected on **(Δφ, Δy)** |
| mixed-event correction | **1D** division, (∫SE dΔφ)/(∫ME dΔφ) | **bin-by-bin 2D** division SE/ME, then the projection |
| ME normalisation | chosen by `me_normalization` (since 18 October; before, fixed per engine; the choices are below): on the Δy projection | `fit` and `area`: on the Δy projection, divided by the number of Δφ bins (the value **averaged over Δφ**); `bins_at_zero` and `bins_at_zero_corrected`: the bins at (Δφ, Δy) = (0, 0) (the value **at Δφ = 0**) |
| final axis | Δy only | Δy or Δφ, with the orthogonal cut and the QA |

The second row is the one of substance: ∫SE/∫ME ≠ ∫(SE/ME) in general. The pair acceptance
depends on Δφ and Δy, and the 2D engine corrects it cell by cell before integrating; the 1D
engine corrects only its average over Δφ. They agree only if the ME is flat in Δφ.

`run_mode: "legacy"` (every current configuration) and the WPDG task always build the 1D
engine, and `projection_axis: "delta_phi"` there used to give Δy spectra with no error. It is
now refused at `Init` (`CorrelationTaskBase::RequireEngineSettingsSupported`, which asks
`CorrelationCalculator::Supports`, where the rule is written once). When the 1D engine learns Δφ,
`Supports` is the one line to change. The user wants Δφ in the 1D engine eventually; what is open is the
normalisation. In Δy the ME peaks at 0 and is normalised there; integrated over Δy the ME is
about flat in Δφ, so "the value at Δφ = 0" has no special role. Candidates: the 2D engine's
convention (the value at (0, 0)), the mean over the whole Δφ range, or the value around Δφ = 0
by symmetry with Δy. They give different spectra; the user's call.

**The normalisation of the mixed event (2 January 2027).** `me_normalization`, for both engines; every configuration says
`bins_at_zero_corrected`.

- **`bins_at_zero_corrected`**: the value at Δy = 0, from the mean of the two bins that meet there. The mixed event falls from its
  peak as 1 − |Δy|/(2 y_cut) for two particles flat in |y| < y_cut, so that mean is 1 − w/(4 y_cut) of the peak, 0.95 with
  w = 0.1 and y_cut = 0.5, and is divided by it. The narrower the bins the closer to 1. PWGCF has the same factor
  (`CorrelationContainer::getSumOfRatios`).
- **`bins_at_zero`**: that mean taken as the peak, as until 2 January 2027: every yield 5% low, of every species alike, so
  spectra and trends go up by 1/0.95 with the correction and the ratios between species do not move. Kept to repeat the
  earlier results, under its old name so that a file says which of the two it was made with (the owner); never a variation
  for the systematics, being a known bias.
- **`fit`**: a0 of a0 + a1·|x| + a2·x² in |Δy| < 0.5, the value at zero, which needs no such factor. Most of the up to 10%
  it differed from `bins_at_zero` by was that factor.
- **`area`**: the integral of the mixed event, times the bin width, over 2 y_cut. What divides the pairs is
  A(Δy) = ∫ ε_φ(y) ε_a(y + Δy) dy / (2 y_cut ε̄_φ ε̄_a), with ε̄ the efficiency averaged over y, which is what is applied
  here. Its integral over Δy is 2 y_cut whatever the shape of ε(y); its value at zero is 1 only for a flat ε(y). With the
  efficiency applied online, candidate by candidate in y, the weights flatten ε(y) and both hold. It assumes
  the particles produced flat in |y| < y_cut, as the efficiency averaged over y does.

Toys of known yield, |Δy| < 0.5, yield over the true one:

| efficiency against y | `bins_at_zero_corrected` | `fit` | `area` |
|---|---|---|---|
| flat | 1.001 | 1.001 | 1.001 |
| 40% lower at the edges, both particles | 1.042 | 1.028 | 1.002 |
| 60% lower at the edges, the associated one | 1.023 | 1.008 | 1.002 |

On the data (2026 HighIR, offline efficiency, classes and φ pT summed), `area` over `bins_at_zero_corrected`: K0S 0.999-1.004, Λ
0.997-1.004, π 1.004 below 0.5 GeV/c and 0.992-0.997 above, where the TOF is asked for. `fit` over `bins_at_zero_corrected`: K0S and Ξ
1.00-1.01, Λ 1.01-1.02, π 1.03-1.04, which does not cancel in K0S/π; it describes the π badly (χ²/ndf in the thousands). The
statistical error of the norm with `area` is 2.3 times smaller than with two bins, and a cell empty at zero is still
normalised.

Open: which one is the nominal. `area` is the one the offline procedure asks for; the owner keeps `bins_at_zero_corrected` for now. The
range (±0.5) and the shape of the fit are fixed in the code. The error of the norm is not propagated by any of them.

The rapidity cut comes from the train record alone, as the mass windows do, and is not in the configuration: an input
without a record stops, where the normalisation needs the cut.

**Primaries in the efficiency numerator.** The efficiency is
`MCReco / MCGenAssocReco`. If the numerator is not restricted to primary
particles, the correction silently absorbs secondaries from weak decays instead of
subtracting them. Relevant especially for pions. Needs checking on the O2 side.

**Two conventions for the kinematics of the efficiency's numerator (2 December 2026).** The `McReco` tables give the
φ, the V0s and the cascades at their true pT and y, the π at its reconstructed ones, so the π map corrects the bin
migration and the others do not. Measured for the π: the generated kinematics would move its efficiency by up to
5.6 % at the TOF threshold. Whether to keep both, as the LF analyses each do, or align one with the other is in
`QUESTIONS_FOR_EXPERTS.md`, *The kinematics of the reconstructed side of the efficiency*. Kept as they are meanwhile.

**The extrapolation fit does not describe the data.** *Where it stands (2 December 2026):* the π default is the
blast-wave over 0.2-3.0 GeV/c since 20 October (`DESIGN_HISTORY.md`, *A second fit for the high side, and the
blast-wave for the π*), the K0S fit is good. Still open: whether the low-pT spread between the π fits (up to 1.8 % of
the yield) is quoted as a systematic of the extrapolation, and whether the χ²/ndf of 10-30 that remains is the model's
or comes from errors that are statistical only. The measurements below are the record that entry points to; the
first lines are the Lévy-Tsallis of before.

```
NDF=3  Chi^2=157.241  Chi^2/NDF=52.4138
NDF=3  Chi^2=36.9467  Chi^2/NDF=12.3156
```

The fit converges, which is not the same as being good. A Levy-Tsallis over
[0.2, 1.0] with three free parameters is rejected by the data at that chi^2, and
between 26% and 30% of the yield comes from extrapolating it - for pi, the tail
above the measured range contributes only ~3% of the yield but enters the mean p_T
weighted by p_T, so it matters far more there than the yield fraction suggests.

Two readings, and they call for different fixes:

- the model or the fit range is wrong for this spectrum, or
- the uncertainties on the spectrum are underestimated, which inflates chi^2
  without the model being at fault - the usual cause being bins correlated through
  the efficiency and purity corrections but treated as independent.

Separate these before trusting the extrapolated yields.

**Measured on 20 October 2026**, while comparing the 2024 K0S/π ratio with the pre-framework one
(`OldComparison/`; 2024 offline, |Δy| < 1.0, the ten multiplicity classes):

- **π, the current fit (Lévy-Tsallis over 0.2-1.0 GeV/c) overshoots the data above 1 GeV/c**: data/fit about
  0.8 at 1.7 GeV/c, down to 0.5 at 2.5 GeV/c (20-30 %); χ²/ndf from 2.7 (70-100 %) to 40 (1-5 %), 3 ndf. The tail
  it integrates from 3 to 10 GeV/c, where no data constrain it, is 0.4 % (70-100 %) to 3.5 % (1-5 %) of the
  yield, growing with multiplicity.
- **π, the fit over 0.2-3.0 GeV/c (all the data) converges in every class but describes them worse**: χ²/ndf
  15-221 on 7 ndf, with structured residuals (about 1.1 between 1 and 2 GeV/c, about 0.85 above). The tail
  above 3 GeV/c drops to 0.3-1.0 % of the yield; the yield itself drops by 0.5-5.2 %, more than the tail, the
  rest coming from the **low-pT extrapolation (0-0.2 GeV/c), about 20 % of the π yield** and drawn from the same
  function: that part, not the high tail, is the largest model dependence of the π yield.
- **K0S: the fit (Lévy-Tsallis over 0-6.0 GeV/c) is good**, χ²/ndf 1.3-3.7 with flat residuals, and its tail
  above the data is 0.1 % of the yield. Extending the fit to 6.4 changes nothing: the last bin, 4.2-6.4, has its
  centre at 5.3 and was already in. `fit_range` is now `[0.0, 6.4]`, the last measured edge, so that it says
  what it does.
- **π, every model of `ExtrapolationModelFactory`, over 0.2-1.0 and 0.2-3.0** (χ²/ndf; yield relative to the
  current fit; classes 0-1, 20-30, 70-100 %):

  | model, fit range | χ²/ndf | yield |
  |---|---|---|
  | Lévy-Tsallis 0.2-1.0 (current) | 8.2, 34, 2.7 | — |
  | Lévy-Tsallis 0.2-3.0 | 77, 147, 15 | −4.5, −3.3, −0.5 % |
  | Blast-wave 0.2-1.0 | 10, 37, 3.4 | −2.7, −1.4, −0.8 % |
  | **Blast-wave 0.2-3.0** | **11, 15, 4.5** | −4.6, −1.6, −1.6 % |
  | Bose-Einstein, mT- and pT-exponential, either range | 68 to 3700 | −0.5 to −11 % |

  Blast-wave over all the data is the only single fit that describes them, the 2-3 GeV/c bin included (data/fit
  0.948-1.005 over the classes). An earlier reading of this entry said that bin sat 15 % below the curves in every class and should be
  checked in the data: it sits below the two Lévy-Tsallis curves only, so it is the Lévy-Tsallis shape and not
  the bin. The blast-wave function has a numerical kink above about 3.7 GeV/c in 0-1 %, checked on the function
  itself and not only on its curve in the file: 0.0682, 0.0469, 0.0248 at 3.5, 3.7, 3.9 GeV/c, a factor 0.53 for
  the last step where 1-5 % falls by 0.69 at every step. The tail it integrates is 0.1-0.3 % of the yield, so the
  kink costs nothing here, but it would above the data of a harder species. The low-pT part (0-0.2 GeV/c) is 20-27 % of the yield; between the three fits with the
  smallest χ² (Lévy-Tsallis 0.2-1.0, blast-wave 0.2-1.0 and 0.2-3.0) it varies by 0.4-1.7 % of the yield, while
  the tails of the fits that reach the last bins (blast-wave 0.2-3.0, the two fits below) agree within 0.1 %:
  once the tail is fitted to the data, the low side is the largest model dependence of the π yield.
- **π, two fits** (`ExtrapConfig::high`, added for this): Lévy-Tsallis over 0.2-1.0 for the low side, a second
  Lévy-Tsallis over 1.0-3.0 for the high side. The high fit has 1 ndf, the price of four points above 1 GeV/c;
  over 0.8-3.0, 2 ndf and the same yields within 0.06 %. The tail above 3 GeV/c drops to 0.1-0.3 % of the yield
  and the yield by 0.2 (70-100 %) to 3.2 % (1-5 %), 2.9 % in 0-1 % (chain, 2024 offline): all of it from the
  tail, since the low side is the current fit. Blast-wave over 0.2-3.0 is within 0.5 % of it in the middle
  classes and 1.8 % (0-1 %) and 1.4 % (70-100 %) lower at the two ends, all from its low side. The mean 2024/old of `OldComparison` goes from
  0.947 to 0.965, the 0.966 of no high-pT extrapolation at all: the current tail accounts for 2 of the 5 %, the
  rest is elsewhere.

- **Blast-wave over 0.2-3.0 against the two fits**, on the same ten points (0.2-3.0 GeV/c) and recomputed with
  the live functions (the curves in a file were not the fits then, `DESIGN_HISTORY.md`, *The toy fits and the saved curves*):

  | class (%) | χ²/ndf, blast-wave (4 par.) | χ²/ndf, two fits (6 par.) | χ², first 3 bins: blast-wave | two fits |
  |---|---|---|---|---|
  | 0-1 | 66.8/6 = 11.1 | 42.4/4 = 10.6 | 24.5 | 6.5 |
  | 1-5 | 176.9/6 = 29.5 | 133.0/4 = 33.2 | 82.5 | 29.3 |
  | 5-10 | 107.2/6 = 17.9 | 99.2/4 = 24.8 | 35.1 | 19.2 |
  | 10-15 | 73.5/6 = 12.3 | 74.8/4 = 18.7 | 16.2 | 13.8 |
  | 15-20 | 38.9/6 = 6.5 | 49.5/4 = 12.4 | 3.8 | 10.0 |
  | 20-30 | 90.4/6 = 15.1 | 107.0/4 = 26.8 | 11.3 | 24.4 |
  | 30-40 | 64.4/6 = 10.7 | 56.5/4 = 14.1 | 7.6 | 13.7 |
  | 40-50 | 62.4/6 = 10.4 | 61.3/4 = 15.3 | 6.4 | 9.5 |
  | 50-70 | 64.3/6 = 10.7 | 56.2/4 = 14.0 | 12.2 | 15.8 |
  | 70-100 | 27.1/6 = 4.5 | 13.6/4 = 3.4 | 5.6 | 5.7 |

  (Recomputed on 21 October 2026 by `OldComparison/extrapolation/twoFits.cpp`, whose Lévy-Tsallis limits are the
  configuration's, n ≤ 20; the first version had n ≤ 30, which moved two cells by 0.4 and 0.1.)

  The high side is the same for both (tails within 0.1 % of the yield). Over all the points the blast-wave has the
  lower χ²/ndf in 8 classes of 10 with two parameters fewer, and needs no fit with 1 ndf. On the first bins, which
  decide the low-pT part and with it the 0-1.8 % between the two yields, neither wins: the Lévy-Tsallis is closer
  in 0-15 %, the blast-wave in the middle classes. Neither is good in absolute terms, but the fits are weighted
  with the statistical errors alone (no systematic spectrum reaches the extrapolator yet), so a χ²/ndf of 10-30
  does not by itself condemn a model.

The tables and figures of this entry are reproduced by `OldComparison/extrapolation/run.sh` (its README; the
results of 21 October 2026 are in its `reference/`), which also holds the checks of the two ROOT behaviours found on
the way (`DESIGN_HISTORY.md`, *The toy fits and the saved curves*).

**Decided on 20 October 2026 (owner):** the π default is the blast-wave over 0.2-3.0 GeV/c; the two fits stay
available through `high` (the block is in the README, *The extrapolated yield*). Measured with it, data pp: every
fit converges in every |Δy| window and file, no new warning; the K0S/π of `OldComparison` goes to 0.971 of the
old on average (`OldComparison/README.md`). Still open: whether the low-pT spread between the two (up to 1.8 %
of the π yield) is quoted as a systematic of the extrapolation.

This was recorded with a condition attached: keep the legacy branch
(`use_legacy_extrapolation`) until the question is settled, because if the fit
turns out to be wrong the reference is what tells whether the new path is wrong in
the same way. The branch was removed in `6c78e4c` (8 August) with the question
still open.

What still holds is the reproduction recorded in `DESIGN_HISTORY.md`: on the same
spectra the two paths gave the same chi2 to six digits, so they perform the same
fit, and this chi2 belongs to the model, the fit range and the uncertainties, not
to either implementation. What was lost is the ability to repeat the comparison on
new spectra or after changing the fit: `OldCodes/YieldMean.h` is still there, but
`YieldMean.C` was deleted and nothing in the chain calls it, so a new check means
wiring it back by hand.

**Systematics.** Results carry statistical uncertainties only, with one exception:
`SpectrumExtrapolator` propagates the four upstream variations (extreme high, hard,
extreme low, soft) when a systematic spectrum is supplied, and fills
`yieldSysHigh/Low` and `meanPtSysHigh/Low` in `ExtrapolationResult`. Nothing supplies one
yet: `SetSystematicSpectrum` is never called, and the place where it *would* be
called says so — see the comment in `CorrelationTaskBase::ExtrapolateSpectrum`, just
before `Extrapolate()`, which is the one line to change once a driver exists.

The mechanism is therefore present and dormant, deliberately. It exists so that the
day `hsys` is produced the extrapolation already takes it; until then it takes a
`nullptr` and `hasSystematics` stays false.

What is missing is everything upstream of that: `hsys` itself.

### What `SpectrumExtrapolator` already does with `hsys`

**The systematic machinery is back, and waiting for its input.** It was half
ported and wired to the wrong errors: the four builders existed, nobody called
them, and they read `fMeasuredSpectrum`, whose errors are statistical - so
switching them on would have returned the statistical error propagated
coherently, wearing the name of a systematic.

Now `SetSystematicSpectrum(TH1*)` supplies the systematic band explicitly,
`ComputeSystematics` refits each of the four extremes exactly as the central value
was fitted (same `FitOrWarn`, extracted so the two cannot drift), re-integrates,
and takes the absolute shift. `nullptr` is the normal state today and the
variations are simply skipped.

Three things worth keeping in mind about it:

- `hasSystematics` exists so that "not computed" and "computed and found to be
  zero" are different states. Four zeros in a result that carries no such flag is
  exactly the ambiguity that `extrapolatedFraction` cost us.
- The pairing is the reference's: the **yield** uncertainty comes from the shifted
  pair (every bin moved coherently by +-sigma, which moves the integral and barely
  the shape) and the **mean** from the tilted pair (a pT-dependent pivot, chosen by
  scanning for the node that moves the mean most, which does the opposite). Reading
  all four numbers from all four variations would not be more conservative, only
  noisier.
- The model is fitted in place, so the four extra fits would leave it on the last
  variation's parameters - and the caller integrates it and writes the curve next
  to the spectrum. `ComputeSystematics` saves the central parameters and restores
  them. The covariance matrix in the global fitter is *not* restored; nothing reads
  it afterwards today, but anything added there that calls `TF1::IntegralError`
  would silently use the wrong one.

What is still missing is the input. Nothing in this chain produces per-bin
systematic uncertainties (see "Systematics" above), so this is machinery ready for
a driver that does not exist yet. `CorrelationTaskBase` carries the one line to
change when it does.

When that driver is written, two things belong with it. First, the systematic
spectrum is the SPECTRUM - measured contents, systematic errors - not a histogram
of the errors; `SetSystematicSpectrum` documents the contract because getting it
backwards runs silently and produces "systematic plus systematic" in the
variations. Second, that contract is the place for a content-versus-measured
check, which is deliberately absent today: it needs a tolerance, and the tolerance
depends on how the band is built. Written now it would be a guess, and the first
false alarm would widen it into nothing. The bin count is checked already, being
structural.

Note also that this is only *one* of the two things called a systematic on the
extrapolation. It propagates the spectrum's own band. The systematic on the
**choice of extrapolation** - refitting with the other four models the factory
already builds, and with alternative fit ranges, then taking the spread - is a
separate contribution, needs no `hsys`, and is not computed anywhere. Given a
chi2/ndf of 52 and an extrapolated fraction near 30%, it is likely the larger of
the two.

### Where `hsys` has to come from

`OldCodes/ratioK0SPiCorrectedUpdated.C` already does all of this, in the
pre-framework style, and it is the reference for the port — `BarlowVar2`, the
per-source breakdown, the pass/fail histograms against multiplicity, the five
extrapolation models as a source. This is a port, not a blank page.

Reading it corrects an assumption that was written here before: **most systematic
sources are not offline variations.** They are separate O2 productions —

```
Systematics/K0S/DCADauToPV/phik0shortanalysis_tightDCADauToPV_id25651Systematics.root
Systematics/K0S/NSigmaTPC/phik0shortanalysis_tightNSigmaTPC_id25957Systematics.root
Systematics/K0SPiCorrelated/NTPCClusters/..._tightTPCClusters_id25957Systematics.root
```

— different Hyperloop trains, different selections, arriving as files. The offline
chain does not generate them; it consumes them. Only the fit systematic and the
extrapolation model are born offline.

That changes what the driver is. It is not primarily a configuration generator:
it is a **collector**: it divides each variation by the nominal, through the one comparability check
the plots use (section 1: the same X axis and the binning stamps). A task does not include the plots, so
that check and the ratio built through it live below both, in `RootIO` (`CompareBinningStamps` on branch
`plots`), and the collector and the plots call the same functions.

Steps, in dependency order:

1. Run the chain on each variation production. One configuration per variation,
   changing `input_data_file` and `output_prefix` and nothing else. No new code.
2. A new collector task divides each variation by the nominal, spectrum by spectrum, and emits `hsys`: a TH1 shaped like the
   spectrum whose bin errors are the combined systematic. Barlow decides whether a
   variation is significant; the uncorrelated sources add in quadrature.
3. **Correlated sources are propagated on the ratio, not per species.** A cut that
   moves K0S and pi together partly cancels in K0S/pi, so the ratio needs its own
   `hsys` and it is NOT the quadrature of the two. This is the detail a port loses
   most easily, because the result stays plausible either way.
4. Decide about the `Smooth(1)` the old macro applies to the systematic-versus-
   multiplicity profiles: port it with the reason written next to it, or leave it
   out deliberately.

Note the level: `hsys` is a **spectrum**, per particle and multiplicity bin. Once
it exists, `SetSystematicSpectrum` carries it to the trend by itself, and the four
`ExtrapolationResult` numbers stop being zero. Producing a trend-level systematic
directly would be solving the problem at the wrong layer.

### `Macros/run_systematics.py`

The skeleton of the offline half only, and **not usable as it stands**. Three
reasons, two of which fail silently:

- The example variations set `extrap_function` and `extrap_fit_range` inside
  `correlation_task`. **No such keys exist.** The extrapolation model and its
  ranges are `model`, `fit_range` and `domain_range`, and they live in
  `extrapConfig.json`, a *different file* the task only points at. A variation
  written this way runs to completion and reproduces the nominal numbers under a
  new prefix.
- `if task_name in current_config` skips a block that is not found instead of
  failing. Blocks are named `correlation_task_2024`, not `correlation_task`, so a
  literal name matches nothing — again silently, and again producing a full set of
  "varied" results identical to the nominal.
- There is no collection step. Generating and running is the cheap half.

The first two are the same defect the C++ side is built to prevent — a
configuration that lies — reintroduced in Python, where none of the checks apply.
Whoever finishes this should resolve keys against the same configuration chain the
tasks use, and treat an unmatched block name as fatal.

### Two things to check when wiring it up

- `yieldSysHigh` and `yieldSysLow` are `TMath::Abs` of a shift, so they are
  **magnitudes and not directions**. Drawing them as a +Hi/−Lo band assumes the
  +1sigma variation moves the yield upwards. Usually true, not guaranteed if the
  fit responds non-monotonically, and nothing verifies it.
- They need somewhere to go. Today the only thing that touches them is a
  log line in `CorrelationTaskBase::ExtrapolateSpectrum`. Two TH1 beside the trends, `_systHi` and
  `_systLo` — two and not one, because they are genuinely asymmetric.

**MC closure has no verdict.** The corrected/generated ratio will be computed bin by bin
by the plots (branch `plots`), as it was by the retired `comparison_task`, with `divide_option: "B"`
for the correlated case. What they deliberately do not do is state whether
it closes: no threshold, no pass/fail. That was a design decision rather than an
omission — the code divides, the physicist reads — but it means the second half of
this item is still open. Closure not closing is a systematic, and nothing yet turns
the ratio into one.

---

## 7. Comparing against pre-framework results

Until 2 December 2026 this was `ComparisonTask` in its declared mode (`objects`): a denominator the framework did
not write, nothing to discover, nothing to verify beyond the axes of the objects themselves. The task is retired
(`OldCodes/ComparisonTask.h`), and the comparison with the preliminary (`OldComparison/`) is a plot since 15 December
(`OldComparison/preliminary.json`, design `with_reference`), where the foreign object is read by its path, carries no
stamps, and only the axis check is left. **Naming it asserts that
the two are comparable**, which is the same assertion the `objects` entry made.

What stays true from the task's notes: when these comparisons stop being occasional, the better route is to
**convert the old results into this framework's layout once** (`Macros/convertGraphHist.C` takes the target binning
from the new result; it could write the converted histogram at the path a reader looks it up by), so that it is read
like any other result. **Do not copy the stamps from the reference** when doing so: that would verify the numerator
against itself, and a circular check is worse than none because it looks like one. Written without stamps, the
comparison runs and says, per stamp, what it could not verify.

---

## 8. Deciding by itself whether the projection cache is usable

`projection_cache` (`use_projection_cache` until 27 November 2026) is set by hand, and the obvious wish is for the task to work
it out: build the projections the first time, reuse them afterwards. It is worth
writing down why that is not a matter of checking whether the file exists.

**The stamps answer the wrong question.** A cache carries `binning_mult`,
`binning_ptPhi` and `binning_ptAssoc`, so it can say *with what binning* its
projections were built. Nothing in it says *what they were built from*. Two
productions - 2024 and 2026, or the same one re-run after a change in the O2 task -
routinely share a binning, so a cache reused across them passes every check that
exists and holds the projections of the wrong input.

That is the same shape as the trigger-container bug recorded under "Known bugs":
the binning was right, the contents came from elsewhere, and every check passed
because every check was about binning. Auto-switching would reintroduce it one
level up, on objects that are expensive enough that nobody rebuilds them casually.

**Note which direction is already safe.** Asking for the cache when none exists is
fatal today, with a message saying to run once with `"rebuild"`. So forgetting to build
it cannot hurt. The unguarded direction is reusing a stale one - and that is
precisely the one an automatic switch would make more likely. The flag is not
protecting against forgetting; it is protecting against remembering wrong.

**What has to come first, and is now done.** The cache writes its provenance -
`config_block`, timestamp, git commit - beside the stamps, per section since 27 November 2026. Documentation only:
nothing reads it back on reuse. But without it the question "is this cache mine?"
had no answer at all, and `Macros/ShowProvenance.C` had nothing to say about these
files.

**The remaining two steps.** On reuse, compare a *restricted* key rather than the
whole block: `input_data_file`, `base_path_data`, `is_pure_gen`, and the names of the
particles. Not the whole block, or changing `output_prefix` would
invalidate a perfectly good cache. Then the rule becomes statable: use the cache if
it exists, came from this input, and agrees on the binnings; rebuild if it is
absent; and **refuse** if it exists but came from something else - because
rebuilding silently there would mean two productions are quietly fighting over one
file.

Do not land this while output files are being rebuilt: introducing a cache key
invalidates every existing cache at once.

---

## 9. The delivery format, and the stage that is missing

The chain ends at "corrected trends, as TH1". A published result is not that, and
the gap is not cosmetic — it is three things a TH1 structurally cannot carry:

- **two errors per point.** Statistical and systematic need two objects.
- **asymmetric errors.** `ExtrapolationResult` already produces `yieldSysHigh` and
  `yieldSysLow` separately.
- **an error on x.** In `OldCodes/ratioK0SPiCorrectedUpdated.C` the abscissa is
  `mult[] = {28.51, 24.54, ...}` with `errstatmult` and `errsystmult`: it is
  <dN/deta>, a *measured quantity with its own statistical and systematic
  uncertainty*, not the centrality percentile the trends carry on their axis.

The old macro delivers pairs of `TGraphAsymmErrors` sharing the same points and
differing only in the error, grouped in `TMultiGraph`, and finally a canvas.

**The decision: TH1 stays the internal currency, the graph is a terminal
rendering.** Everything that compares works on histograms — `RequireSameAxis`,
`TH1::Divide` with `"B"` — and a `TGraph` has neither an axis to
verify nor a division. So the conversion happens once, at the exit, in one
direction. Old results come *in* as TH1 through `Macros/convertGraphHist.C`; new
results go *out* as graphs at the last step and nothing downstream consumes them.

What is missing is that last stage: a task taking trends, the two systematic
histograms and the <dN/deta> table, and emitting the graph pairs. Two notes for
whoever writes it:

- `histToGraph` is not enough as it stands. It uses bin centres, and the published
  abscissa is <dN/deta> — so it needs the same explicit map `graphToHist` demands,
  in the other direction, and the table of <dN/deta> values is an input with a
  provenance, not a constant in the code.

  This is also, in hindsight, *why* `graphToHist` refuses to compute the
  correspondence from the x values. That was argued on general grounds when it was
  written; the old macro shows it is not general at all. Going from a centrality
  interval to <dN/deta> is a measurement, not a reformatting.

- **Keep the data and the figure apart.** In the old macro the canvas *is* the
  result — saved to `/Users/stefanocannito/Downloads/updateK0SPi2.pdf`, a personal
  path, no provenance, and the numbers reachable only by opening a `TCanvas` and
  digging the graphs out of it. Every intermediate stage of this framework already
  solves that; it would be a poor place to lose it.

---

## 10. Engineering

**`workflow.inactive_tasks` is not checked (22 October 2026).** The list was added to every configuration
with a `workflow` block as bookkeeping, at the owner's choice, instead of deleting the blocks of older
productions; nothing reads it. A list nobody reads goes stale silently: a block renamed or deleted, a typo,
a task left in both lists. The check, if wanted, is a few lines in `WorkflowManager`, next to where
`active_tasks` is read: read the list with `JsonConfig::TryArray` (absent stays legal), and throw `[FATAL]`
for a name that is not a block of the file, or that is also in `active_tasks`. It changes no number and does
not belong in the provenance. Not done because the list is documentation; the signal to do it is the first
time a stale entry misleads someone. Since 7 November 2026 the inactive blocks themselves are parked in the
top-level object `inactive_task_blocks` (README, *`workflow.inactive_tasks` and `inactive_task_blocks`*), so the same
check would also compare the list with the keys of that object.

**A result does not record which maps and purities it was made with (19 November 2026).** The modes are separate
runs with separate configurations on purpose (the owner): `mc` is rerun only when the MC production changes, `data`
often. So a `data` run reads `Corrections/…Corrections.root` and `Purities/…Purity.root` as they are on disk, written
by an earlier run of another mode, and nothing ties the result to that version: rerun `mc` on a new production (the
updated LHC26ae MC) without `data`, and the results on disk were made with maps that no longer exist, unnoticed. The
binning stamps catch a different binning, not a different version; the record of opened files (`OpenRecord.h`)
only sees files the run itself writes. The correlation tasks print the provenance of the trigger, purity and
corrections files they read (`RootIO::PrintProvenance`, `CorrelationTask.h`, `CorrelationTaskBase.h`), and keep none
of it. To do, agreed with the owner: copy into the provenance of the output, per file read, the facts that identify it
(production time, commit, MC train record, its config block), so that a result leads back to the maps and purities
behind it, and a rerun of `mc` shows which results used the previous ones. Provenance, so it never throws. A warning
when an input is newer than the results made from it can come on top. A chain that reruns `mc`, `purity` and `data`
together is not wanted: avoiding it is why the modes are separate.

**`JSONConfigs/` in folders per collision system — a possibility, not a decision (20 November 2026).** Today the
directory holds 27 files: the workflow configurations with the system as a suffix (`globalConfigDatapp.json`,
`globalConfigDatappref.json`), the `fitConfig_<dataset>_<production>.json` (all pp) and `extrapConfig.json`. With two systems the
suffix sorts them as folders would, so a split buys little now. It becomes worth it with a third system (OO, for which
`MCSimulations/` already has scripts), or when the per-dataset fit configurations make the listing hard to read
(a `fit/` subfolder would then separate fit configurations from workflow ones). Two things to handle when it is done:
the log names come from the configuration's file name (`Logs/log_output_<config>.log`, `Logs/run_<config>_<time>/`),
so files of different systems with one name in their folders would share a log unless the system stays in the name;
and the paths written inside the configurations (`fit_config_file`, `"../JSONConfigs/…"`) and in `runAnalysis.sh`,
`FitModelSelection/selection.py`, README and CLAUDE.md move with them.

**Splitting RootIOHelpers further — a suggestion, not a decision.** The header now
holds two families: file access (open, get, navigate) and the records written into
those files (binning stamps, provenance). Both touch `TDirectory`, so by mechanism
they belong together; by concern they do not.

The first split was already made and was not a matter of taste: `RunEnvironment.h`
came out because those functions do not include ROOT at all, which is a fact and
not an opinion — and it left behind the only header in the framework that compiles
with a plain compiler, which is worth something on its own.

A second split into `Provenance.h` and `BinningStamps.h` is defensible but would be
three headers where there is one, on an argument that could go either way. The
signal to wait for is concrete: a caller that uses the stamps without the
provenance, or the reverse. As long as the four tasks always use them together,
separating them adds files without removing confusion.

**What a Try\* returns is a pragmatic choice, not a principled one.**
`TryArray` hands back a `ConstArray`, `TryObject` hands back the node. That looks
like a statement about arrays versus objects and it is not: rapidjson's
`GenericObject` has `operator[]`, `HasMember` and `FindMember`, and is as capable
as `GenericValue`.

The real reason is that the typed accessors in `JsonConfigHelpers.h` take a
`const rapidjson::Value&`. An object view cannot be passed to `OptionalString`, so
returning it would force the caller to look the key up a second time. Arrays escape
this only because their one consumer, `ReadNumberArray`, is ours and takes the view.

Two ways to make it principled, neither urgent:

- overload the typed accessors to take a `ConstObject` as well — comfortable at the
  call sites, eight or so extra overloads to maintain;
- have `TryArray` return the node too, like `TryObject`, and let callers write
  `GetArray()` — uniform and smaller, one more word per call site.

The signal to act is a caller that suffers from the current shape. There is none
today, and the comment above `TryObject` says all of this in place.

**`AnalysisStructures.h`, the common header, is fine as one header.** It holds the model shared across tasks,
which is the case for a common header, and it should stay *physics* vocabulary:
configurations, results, loaded data. Types that describe how something is drawn
(`PadMargins`, `YRangeOptions`, `RatioCanvas`) belong with `CanvasManager`, whose
interface they are, and `DynamicRooFitter` already depends on it. The signal to
split the header by theme (fit and extrapolation / loaded data) is it growing well
past the 346 lines it had when this was written, or pulling ROOT includes that only one theme needs. On 2 December
2026 it has 519 (the corrections, the pion window, the fit-quality facts): worth a look the next time it is touched.

**What the logger still does not cover.** Every task and helper logs through `Logger::`
(see `DESIGN_HISTORY.md`), but three things remain:

- **There is no way to switch `Debug` on from outside.** The threshold is `Info` and can
  only be changed with `Logger::SetLevel` in code, so the twelve `Debug` lines (the
  `[DEBUG EXTRAP]` block, the per-fit "Integrating in", the per-bin "Found custom
  parameters") are unreachable without editing a header. An environment variable read by
  the two entry points (`main.cpp` and the macro, which is where process-wide state
  belongs) would do. The same goes for `SetTimestamps`.
- **ROOT's and RooFit's own messages** go through other channels (`gErrorIgnoreLevel`, the
  ROOT error handler, `RooMsgService`) and do not reach the summary. Installing a ROOT
  error handler in the entry points that routes warnings to `Logger::Warn` would put them
  there.
- **The banners** of `WorkflowManager` (`>>> [STARTING TASK]`, the separators) and
  `RunAnalysisChain` are direct `std::cout`, on purpose.

`Codes/spdlog/` (1.1 MB, 102 files), included by nothing, was removed on 1 December 2026 (the owner);
`DESIGN_HISTORY.md` records why it was not adopted.

**Which particles are extrapolated is decided in a different place from which are fitted
or corrected. To decide.** Two models coexist:

| | who decides | a missing section |
|---|---|---|
| purity and trigger fits | the task configuration declares them (`purity_particles` with their `purity_key`, the fixed `"phi"`); `fitConfig.json` has to follow | error (`FitConfigManager::GetConfig` throws) |
| efficiency | the task configuration, per particle (`corrections.particles`, since 16 October 2026) | a particle not listed is not corrected, by declaration; an unknown name or an empty entry stops the run |
| extrapolation | **`extrapConfig.json`**: the task configuration has only the switch `apply_extrapolation`, and a section's presence decides per particle | the particle is skipped, with an `[INFO]` |

No rationale is written down. The behaviour comes from `87e5c89` (7 July, "Make extrapolation
configurable per particle", empty message body); the diff shows what it allows: a species
without extrapolation next to one with it, including a ratio of an extrapolated numerator over
a plain denominator (`numHasExtrap` / `denHasExtrap`). That is a real feature and should
survive. Today it is not exercised: `associated_particles` is `[K0S, Xi, Omega, Pi]` (`_updated`) and
`extrapConfig.json` has exactly those four sections, so nothing is skipped. The Λ, an associated species of
`mc_correction_task` since 23 November, has no section: the day it enters `associated_particles` it would not be
extrapolated, with one `[INFO]` line, unless a section is added.

The cost of the implicit model is the case this framework is built against: a typo in
`extrapConfig.json` (`K0s` for `K0S`) switches extrapolation off for that particle with one
`[INFO]` line, and the numbers change with no error. The fit side stops at the start for the
same mistake.

Options, in the order I would take them:

1. **A declared list**, symmetric to the per-particle `corrections` block (it was `apply_efficiency_to`
   when this was written): `"apply_extrapolation_to":
   ["K0S", "Xi", "Pi"]`, required when `apply_extrapolation` is true. A listed particle must
   have its section (error at `Init`); one not listed is not extrapolated, by declaration and
   not by absence. Results do not change with the current lists. `HasConfig` and the
   `Skipping` message go away. Cost: one key in the correlation blocks of the JSONs
   (`correlation_base_settings`, `correlation_wpdg_base_settings` and their `ref` variants) and
   about ten lines in `CorrelationTaskBase`. Required and not defaulted, because it changes a
   number (`CLAUDE.md`, "A key that changes a number is declared").
2. **A key in each `associated_particles` entry** (`"extrapolate": true`), in the spirit of
   the per-entry choice proposed in item 2 above for PDG matching. Same guarantee as 1, and
   the two per-particle choices would then sit in the same place; more restructuring of the
   entries.
3. **Keep the model and raise the `[INFO]` to a warning** (`Logger::Warn`), so the case shows
   in the end-of-run summary. Cheapest; it makes the silent case visible but leaves two ways of
   deciding in one framework.

Already done around it: `ExtrapConfigManager::GetConfig` throws for a particle with no section
(its only caller asks `HasConfig` first, so that branch is reachable only by misuse). The
efficiency side of the same problem (`apply_efficiency_to` missing fell back to "all active
particles") is gone with the `corrections` block, where nothing is defaulted.

**How a spectrum is extrapolated is written twice: in the chain and in the study.** The sequence of
`CorrelationTaskBase::ExtrapolateSpectrum` that builds the models from the configuration (the high one through
`HighConfig`), configures `SpectrumExtrapolator` (fit and domain ranges, `SetHighModel`, and the three options
`kFitOption`, `kLowPrecision`, `kHighPrecision`, local constants there) and runs `Extrapolate` is private to the task,
so `OldComparison/extrapolation/Chain.h` repeats it (`Chain::Extrapolate`). Today the two agree:
`checks/asTheChain` there remakes a file's yields and fails if they differ (21 October 2026: within 4e-8). But it
finds a drift after the fact, and only when someone runs it. The way out: that sequence as one public function of
the framework, e.g. `ExtrapolateAsConfigured(TH1*, const ExtrapConfig&, name)` in `SpectrumExtrapolator.h`,
returning the fitted functions, the result and the convergence, with the three options and their comment moved
with it. `ExtrapolateSpectrum` would keep what is the task's (the report, the `_extended` spectrum, the curves, the
writing), `Chain::Extrapolate` and the copied constants would go, and `asTheChain` would remain as a check that a
file's provenance reproduces it. About 25 lines moved, no operation changed: the six spectra files must come out
identical. Proposed on 21 October 2026, left for later by the owner.

**Purely static classes that would read better as namespaces.** `EfficiencyCalculator`
is ten `static` functions, no data member, nothing private, and a deleted constructor
(commented "Purely static class"); only `MCCorrectionTask` uses it. A class used that way is a
namespace in a more elaborate form: it gives no encapsulation because there is no state
and no private part, and it is out of step with the other stateless utilities
(`AnalysisConstants`, `BinningUtils`, `HistogramUtils`, `RootIO`, `RunEnvironment`,
`JsonConfig`, and now `Logger`), which are namespaces. `ExtrapolationModelFactory` has the
same shape (twelve `static` functions, deleted constructor) but also has a private
section, so it is a separate decision. `CorrelationCalculator` is not a case of this: it is
a real class, built with its configuration (`applyME`, `useCacheMode`, ...) and holding
it as instance state.

Converting is mechanical and callers do not change: `EfficiencyCalculator::Compute...`
reads the same, and the nested `ParticleCorrectionMode` and `Maps1D` stay reachable under
the same names. The one thing that must not be forgotten is `inline` on every function:
inside a class a function defined in the body is implicitly `inline`, in a namespace it is
not, and a definition in a header without it breaks as soon as a second `.cpp` includes
the header. With the single translation unit of today it would still compile, so the
omission would stay invisible (the same family as the missing `inline`s found by hand
before the compiled mode existed).

Low priority, a matter of consistency and not of behaviour. Not worth a change on its own;
a good moment is the next time `EfficiencyCalculator.h` is edited for another reason. The
compiled build catches a missing `inline` only once there is a second `.cpp`, so do it
together with the check mentioned under the translation-unit note below.

**Regression test.** A large amount changed on 31 July with the intention that the
numbers stay identical except where deliberately changed. Nothing verifies this. A
script that runs a known configuration and compares bin contents against a saved
reference would catch exactly the class of regressions this codebase produces:
silent ones.

**Compiled build is one translation unit: fine today, with a known way out.** The
whole framework is header-only and `main.cpp` is the only `.cpp`, so touching any
header recompiles everything. Measured on 14 October 2026 (ROOT 6.36.10, Apple
clang, `-O3`): touching `CanvasManager.h`, which everything includes, gives a
rebuild plus link of **4.5 s**. That is shorter than the wait an interpreted run
already pays, so there is nothing to fix. Re-measure before acting; the threshold
worth reacting to is roughly ten seconds.

Splitting into several `.cpp` is not free just because the code is header-only.
That style does work across translation units as long as every definition is
`inline`, in-class or a template - the same rule that found the missing `inline`s by
hand - but each `.cpp` re-parses every header it includes, so the total grows with
the number of files unless they share little. The 49 distinct ROOT/RooFit headers
included are the likely bulk of the cost, not this code. In order of effort:

- **Precompiled headers**, `target_precompile_headers` on the main ROOT/RooFit
  headers. No code change, and it works with a single translation unit. First thing
  to try.
- **Split by how often a header changes, not by class.** Move only the heavy and
  stable ones (`DynamicRooFitter`, `SpectrumExtrapolator`) into `.h`/`.cpp` as a
  library; the tasks being edited stay header-only.
- **One `.cpp` per task**, methods out of the headers. Most work, and the one that
  pays most when a single task is edited.

The cost shared by the last two: once a header no longer holds its definitions it
stops being enough for the interpreted mode. The macro would have to load the
compiled library (`R__LOAD_LIBRARY`) or include the `.cpp` files, which gives up the
"edit a header and rerun" property that is most of the reason for keeping both
modes.

**`global_binning` is per workflow, but the expectation is per production.** A
single JSON can only describe one family of tasks. If one ever mixes an MC task
(fine binning) and a correlation task (coarse), one declaration cannot describe
both. The inheritance mechanism already supports the fix: allow a `global_binning`
block inside a task node, overriding the global one.

**`AnalysisSettings` is no longer "global".** What is genuinely shared by every
task of a workflow is now only the scheme name and the two colour palettes; the
binnings are declarations about the production being read. Options: rename the
JSON key `global_binning` → `expected_binning` (with a deprecation period
accepting both), or split the struct into `ExpectedBinning` + `AnalysisSettings`.
Best done together with the decision above, so the naming falls out instead of
being chosen.


**One struct per associated particle, before anything removes a particle mid-`Init` (29 October 2026).** The
per-particle state of the correlation tasks lives in parallel containers indexed alike: `assocParticles`,
`loadedDataCollection`, `projectionFiles`, `qaFiles` (only with `do_more_qa`), then
`h1PhiAssocNoPtPhi`, `h1MultTrends`, `h1MultTrendsExtrap` once sized. Nothing goes wrong while the set is
fixed after `InitAssocParticles`. It was not with `on_invalid_correction_bin`'s third value, `drop_particle`
(take an associated particle with an invalid map bin out of the task and go on): the drop had to erase from
every container by hand, and one added later and forgotten there would read another particle's data under its
name, with no error. Both review agents asked for one struct (configuration, loaded data, projection and QA
files) held in one vector, so that erasing an element removes all of it; that touches every `pIdx` loop. Two
more things the drop met, which the struct does not solve by itself: the projection cache of the dropped
particle has already been stamped by `ResolveBinningAndCache` with this run's provenance (the stamping has to
move after the corrections are loaded), and its QA file has already been opened with `RECREATE`. So
`drop_particle` was deferred to after the struct, and the key has `warn` and `stop` only. The loop over the cells
of a multiplicity class (trigger pT, associated pT), once written twice, is one function since 2 November 2026
(`AccumulateSignals`, called by `CorrelationTask::RunOptimized` and `RunLegacy`); its `pIdx` loop is one of those the
struct would change.

*Is it needed without `drop_particle`? (analysis of 2 November 2026, on main 77e282c.)* Not yet; what follows is what
was looked at, so that the question need not be reopened from scratch.

- **The state, by how it is addressed.** By index, filled in `Init` in the order of `assocParticles`:
  `assocParticles` (configuration, plus the pT binning `ResolveBinningAndCache` writes into it), `loadedDataCollection`,
  `projectionFiles`, `qaFiles` (empty without `do_more_qa`), and once sized in `SetupTrendHistograms`
  `h1PhiAssocNoPtPhi`, `h1MultTrends`, `h1MultTrendsExtrap` (empty without extrapolation, and per particle empty for
  one that is not extrapolated). By name: `correctionCollection`, `purityCollection` (`CorrelationTask`),
  `extrapolatedParticles`; `AssocIndex` goes from a name to an index for the ratios. About 55 lines use `pIdx`
  (43 in `CorrelationTaskBase.h`, 12 in `CorrelationTask.h`).
- **No path today desynchronises them.** Nothing erases or reorders an element after `InitAssocParticles`: the only
  writes are the `clear()` with which it starts, `push_back` in loops over `assocParticles`, and
  `resize(assocParticles.size())`.
  The two containers of a different size are guarded where they are read (`!qaFiles.empty()` in `AccumulateSignals`,
  `!h1MultTrendsExtrap.empty() && !h1MultTrendsExtrap[pIdx].empty()` in `Terminate`). The name copied into
  `LoadedAssocData::name` is filled from the same loop and read only in the calculator's exception messages.
- **What a struct would still buy.** A container added later and not filled would be caught by being a field to
  initialise, instead of failing on an index (an empty vector read at `[pIdx]` is undefined behaviour, in practice a
  crash, not a wrong number); `for (auto& p : particles)` where a loop needs no other index (a minority: the results
  are also indexed by multiplicity class and |Δy|); one name instead of two. Readability and future-proofing, no
  defect fixed.
- **Why not before the split of section 1.** That split moves the trends, the extrapolation, the cross-species
  ratios and `extrapolatedParticles` to a second task. Three of the seven containers leave with them, and Task A's
  per-particle record becomes configuration, loaded data, projection and QA files, and the signals summed over the
  trigger pT. A struct drawn now would be redrawn then.
- **When to do it.** Whichever comes first: a feature that changes the set of particles after `Init`
  (`drop_particle`, or skipping a particle whose input is missing); the split of section 1, together with it; a new
  per-particle container. Cost then: the `pIdx` loops of the two task files and the loading of both tasks, a pure
  refactoring checked by comparing every output file against main, plus a separate check of `RunOptimized`, which
  no configuration runs (every one uses `run_mode` legacy).
- **Smaller, independent of the struct, done the same day.** The loading of `loadedDataCollection`, once written in
  both tasks, is `CorrelationTaskBase::LoadAssocData`, given the kinds of container each task reads
  (`AssocContainerKinds`).

**Writing into a directory without `cd()` (30 October 2026).** The framework writes an object by moving
`gDirectory` there and calling `Write`: `dir->cd(); obj->Write(nullptr, TObject::kOverwrite)`. `TObject::Write`
is nothing more than `gDirectory->WriteTObject(this, name, "OverWrite", bufsize)` (ROOT 6.36, `TObject.cxx`
942-953; TH1, TH2 and TH3 do not override it), so `dir->WriteTObject(obj, nullptr, "Overwrite")` writes the same
key without touching the global state, and leaves `gDirectory` where the caller had it: the same reason that
makes canvas names unique and every `TF1` owned (CLAUDE.md). `RootIO::WriteCcdbFile` is the first place that
does it, by the owner's choice; the other writes are worth moving the same way where they are touched for another
reason (about 40 `Write` calls, in `CorrelationCalculator`, `CorrelationTaskBase`, `PhiFitTask`, `MCCorrectionTask`,
`DataCorrectionTask`, `CanvasManager`, `FitQualityRecorder`; not every `cd()` is a write). The thing to
check at each: a `TCanvas` or a `TTree` writes differently from a histogram, and the output must stay identical
(`CompareRootFiles`).

**The signal cache records nothing (30 October 2026).** `use_signal_cache` (since 27 November 2026 `projection_cache: "signals"`) reads, from the projection files,
the per-cell signals (`h1Phi{X}Final...`) a previous run committed, and skips the calculator. Nothing says which
run that was or with which corrections, purities and background ratios in a form that is checked: the projection
files carry binning stamps and, since 27 November 2026, the provenance of the run that built the section, which is
documentation and is not compared on read (the same hole as *The L2 signal cache* in section 5). And a run that reads the cache (`projection_cache: "projections"` in
`correlation_base_settings`) opens those files read-only, so it cannot update the signals: until 30 October it
tried, and ROOT refused with an error of its own outside `Logger`; now it does not try. The next
`use_signal_cache` run reads the signals of whatever run last wrote them, and says so with a `Logger::Warn`, in
the run whose numbers are at risk. The fix belongs on the reading side: a provenance record (or a fingerprint of the
corrections and settings that shape the signal) written with the signals and compared when they are read, so
that a stale cache stops the run as a binning mismatch does. The other way out is to remove the signal cache:
no configuration asks for `"signals"`, so a feature nobody uses would no longer need defending (suggested on 2 November
2026). Not done: the owner to decide between the fingerprint and the removal.

---

## 11. Cling constraints learned the hard way

- **`std::format` with a format spec did not compile under ROOT 6.36.** `{:g}`, `{:.2f}`, `{:%F %T}` made the
  consteval format-string validation fail (libc++ reaches `__builtin_clzg`, which that interpreter could not fold),
  hence `snprintf` in `BinningUtils::FormatEdge` and `std::vformat` in `Logger`. ROOT 6.40 takes them, and both went
  back to `std::format` on 5 December 2026 (`DESIGN_HISTORY.md`, *ROOT 6.40*). The local time stays on `strftime`
  (`RunEnvironment::TimestampNow`): `std::format` reaches it only through `std::chrono::zoned_time`, absent from
  Apple's libc++.
- **The code already requires C++20** beyond `std::format`: `emplace_back` on an
  aggregate uses parenthesised aggregate initialisation (P0960), which does not
  compile in C++17.
- O2 is C++20 with `CMAKE_CXX_STANDARD_REQUIRED`, and the framework is now compiled
  as well (`--compile`, see `DESIGN_HISTORY.md`); `CMakeLists.txt` takes the
  standard from ROOT.
- **A header is only checked when something loads it.** The first compiled build found
  errors in `CanvasManager.h` that Cling reports too (verified by loading the previous
  version): it had not been run since it was edited. The compiled build checks every
  header whether or not a run reaches it; see `DESIGN_HISTORY.md`.

---

## 12. The online configuration: what is checked, what is not

Recorded on 15 October 2026 as possible directions. *Where it stands (2 December 2026):* idea 1 is in use since 12
November (`TrainConfig.h`: the train records, the online corrections, the φ and associated mass windows, the pion
selection, the MC production records); what is still open is listed at the end of idea 1 and in the window points
below. The two paragraphs that follow describe the state of 15 October.

**What is covered today.** Everything the framework checks against its inputs is about binning and bin
indices (*The rule the whole framework is built on* in `CLAUDE.md`): the binnings are read from the
`AnalysisResults` files, whose axes the O2Physics tasks build from their configurables
(`AxisSpec{(std::vector<double>)binsMult, ...}`), and compared with the JSON. That part already gets its
information from the online run, through the axes.

**What is not.** The framework knows nothing of the configuration the O2Physics train ran with: mass windows,
PID cuts, selection flags, `eventSelectionType`, `analysisMode`, the cuts of the producers and of
`track-selection`. Two productions with the same binning and different cuts pass every check, and so does a
data file paired with an MC/efficiency file produced with different cuts.

A concrete case. In the train configuration `configuration-8.json` the windows of `phi-strange-correlation`
are `rangeMK0sSignal` = [0.475, 0.515], `rangeMXiSignal` = [1.305, 1.335], `pidTPCMax` = 3: the same windows
as `integration_range` in `fitConfig.json`, so the purity is computed in the window used online to select the
candidates. But they agree only because they were set by hand: the defaults in `phiStrangeCorrelation.cxx`
are [0.47, 0.53] for the K0S and [1.31, 1.33] for the Xi. A train run with the defaults would give a purity
for a different sample, and nothing would say so.

A smaller case of the same kind is caught but not recognised: a directory renamed in O2Physics stops the run as
"histogram not found" (`CLAUDE.md`, *Configuration*, now says to ask for the new path). A second one, a change of
histogram type, went when the corrections were read as `TH1` (`DESIGN_HISTORY.md`, *Corrections read as TH1, not TH1F*).

**Idea 1: read the train's `configuration.json`.** Hyperloop already writes it, with every task of the train,
producers included. Keep it next to each `AnalysisResults` in `DataFile/`, have the framework read it, record
it (or a fingerprint of the relevant blocks) in the provenance, and check a list of keys declared in the
configuration: online windows and PID cuts against `integration_range`, and the keys that must agree between
data and MC inputs. A mismatch throws, as the binning checks do. No change to O2Physics and no question of
merging. The open point is how a file is associated with its train configuration (a naming rule, or a key in
the global configuration next to each input file).
Part of it exists already: `HYConfigs/Trains/*.yaml` maps each `train_id` to the `output_name` of its
`AnalysisResults`, so the download step can fetch the train's configuration too. *Checked on 12 November 2026*:
`analysis/wagon/download-configuration.jsp` with `referenceTime` set to the train's `wagons_timestamp` gives
each wagon's configuration as it was when the train was composed, producers included. On train 786854 it
matched, value for value, the `dpl-config.json` of the train's test workdir (which Hyperloop deletes after a
few weeks), while the wagons' current configuration differed in one option changed since. Without
`referenceTime` the endpoint returns the wagon as it is today, which is not the train. `Macros/downloadHYOutput.py`
saves it next to each data file (`X.root` gives `X.train.json`), with the train, the data file and its runs.
*Read since 12 November 2026* by `Codes/TrainConfig.h` (design reviewed by both agents, the owner's choices: the
record next to the file, every option read equal across the parts of a summed file, the record's facts and the
device's options in the provenance). First use, in the correlation tasks (`CheckOnlineCorrections`): an efficiency
applied online and again in `corrections` stops the run, an associated species corrected in neither place is a
warning, and the same event and the mixed event must have been corrected online alike. A file without a record
is a warning. *Since 14 November 2026* the triggers too: `phi_fit_task` writes whether its input weighted the
phi online (`PhiWeightedOnline`, a `TParameter<bool>` in its summary, absent when its input has no record), and
the correlation task compares it with its pairs: weighted otherwise stops the run (the per-trigger yield would be
off by the phi efficiency); with no record for the pairs, the triggers alone still stop a phi efficiency applied
to them online and again here, and the rest is a warning. A device made with `propagateEffError` on is a
warning too (`TrainConfig::MapErrorAddedPerEntry`), **temporary**: it goes once every production read comes from
the O2Physics task without the per-entry map error (its commit 15646e3d1, not merged upstream yet). Next steps:
the online windows against the offline ones (done, below, for the associated species and the phi),
which map version a train read (the record has only `ccdbEfficiencyPath`), and a stamp for the MC maps. *Since 16
November 2026* `mc_correction_task` records the production of its MC input (`train_config_mc_<particle>`, `train_config_mc_event_loss`
in the provenance of `Corrections.root`, or "none"); nothing in it is compared yet. The per-particle files uploaded to
CCDB (`h2EffMap*.root`) carry the same provenance since 16 November, and the uploader puts the facts that identify
them into each object's CCDB metadata (`Macros/uploadToCCDB.py`); which object a train read is still open. Summed
inputs (the `LowIRall` files) get their `merged_from` record from a `sum` entry of the batch file
(`downloadHYOutput.py`, which makes the sum with hadd, or, for a sum already on disk, writes the record with
`summed_with_this_record` false). `TrainConfig::Load` requires each part's record to name its part, and the parts not
to share runs: compared by the runs the records list, so a part downloaded before its record (runs null) is a warning.
The existing MC sum `LowIRall_PtMod_20ottobre` was rebuilt from its five parts on 16 November 2026: identical, 218
objects.

The windows to compare (the owner, 14 November 2026): the mass window of the **correlation** device
(`rangeMK0sSignal`, `rangeMXiSignal`, `rangeMOmegaSignal` in `phiStrangeCorrelation`, applied by `isAssocValid` when
`select{K0S,Xi,Omega}InSigRegion` is on, in the ΔY-vs-Δφ mode) against the integration window of the purity fit of
`data_correction_task` for the same species. The purity divides the counted sample only if the two are the same. The
producers' own `rangeMK0sSignal` and `rangeMLambdaSignal` (`phiStrangeCorrelator.cxx`) are declared and never
used: not the window to compare. *Since 15 November 2026* this is checked: `data_correction_task` writes, next to each
purity, the window each of its bins was integrated in (`h1<key>PurityWindow{Low,High}_<class>`, one `TH1D` per edge
on the purity's axis, error 0; `FitResults::signalWindow`), and the correlation task compares it, cell by cell, with
the online window of the species (`CheckPurityWindow`), equal within 1e-6 or the run stops naming
every cell that differs (`AnalysisStructures::SameWindow`). Before the containers are loaded, `PurityWindowsToCompare`
sorts each purity source by what is known online: no window at all stops the run, no train record or the pion are a
warning, not compared. A purity file made before the stamp is a warning, not compared. The phi's windows too (*15 November 2026*):
`rangeMPhiSignal` and `rangeMPhiSideband` of the correlation device put each pair into the signal or the sideband
containers, always (no switch). `phi_fit_task` stamps the windows each cell was integrated in next to the trigger
matrices (four TH2D, `IONames::PhiMassWindow`; a cell without a sideband has [0, 0]), and `CorrelationTask` compares
them with the windows of the devices of its own pairs, before the containers are loaded (`CheckPhiMassWindows`); that
these are the same on every device read is checked for both correlation tasks (`CheckOnlineMassWindows`). The
pairs' devices and not the one `phi_fit_task` read, because a block may take its triggers from the fit of another
device or wagon when that fit is the same (the owner, 15 November 2026: the `no_phi` blocks read the pairs from
`OnlineEfficiencyNoPhi` and the triggers from the offline fit, the `strange_injected` blocks the pairs from another
wagon; the triggers are filled without online weights in both, so a second identical fit would add nothing). A cell without a sideband (R = 0, the sideband pairs not
subtracted) differs from any online sideband that is not empty. A trigger file made before the stamps is a warning,
not compared. The windows are compared within 1e-6 (`AnalysisStructures::kWindowTolerance`): the record is the wagon
configuration, where they are written as typed ("1.05"), while O2Physics holds and writes floats ("1.04999995").
The fits are settled first, in `Init`, before any fit runs, as the binnings are: `data_correction_task` integrates each
purity in the online window of its species (since 30 December 2026, *The signal window in units of the peak's width*),
and `phi_fit_task` compares the signal and sideband windows of every cell with those of the device it reads
(`CheckFitWindowsAgainstTrain`, 8 December 2026). The correlation checks above stay: they compare with the device of the
pairs, which may be another. The price: the devices of a train must agree on a species' window for its purity (a
subwagon varying it for a systematic stops `data_correction_task`), and `phi_fit_task` fits in the windows of the
device it reads.
`CorrelationWPDGTask`, reconstructed, counts its triggers over the whole mass axis of `h3PhiData` while its pairs are
in `rangeMPhiSignal`: right because the candidates are matched to a true phi by PDG code and sit around the peak,
99.99% of them in [0.999, 1.05] in every pT bin (2026 closure, measured 15 November 2026). The producer does not cut
there (`maxMPhi` 1.5) and a Breit-Wigner of the phi width would leave a few percent outside, so presumably the
generator truncates the mass range (not checked); if that changes, the triggers would have to be counted in the
online signal window (`onlinePhiMassWindows`, already read for this task). Points open:
- The pions (`pidTPCMax`, `pidTOFMax`, `minPtTOFInPID`, formerly `tofPIDThreshold`): the online choices are now understood and partly changed
  (24 November 2026); what the framework has to read and check is in section 13, *The π*.
- **The efficiency and the mass window** (the owner, 15 November 2026: to be thought through). *Since 1 December
  2026, for the π:* the map is counted without the n σ window and the spectrum divided by its window efficiency
  ε_win (section 13, *The ε_win design*). *For the strange species and the φ:* still open, as below. The pairs are counted in the online mass window of the associated species, and the purity describes
  that window; the efficiency maps of `mc_correction_task` come from the default wagon (`mc_base_path`
  `phi-strange-correlation/`), with no window. What was found:
  - In O2Physics `processParticleEfficiency` (`…FromProducer` and `…InTask` since #19402) passes the reconstructed K0S, Λ, Ξ, Ω through `isAssocValid`, the
    function of the pairs: with ΔY-vs-Δφ and `select...InSigRegion` on, `h4...MCReco` is filled only in the window
    (the pions with `selectPionInSigRegion`, in n σ). The generated `h4...MCGen` are never cut.
  - **There is no such option for the trigger.** `h4PhiMCReco` is filled for every reconstructed phi candidate,
    with no mass window (`rangeMPhiSignal` is not applied), so O2Physics cannot give a phi efficiency in the
    window the pairs and the trigger count are made in. An option would have to be added there first.
  - The `...McReco` tables are matched (`phiStrangeCorrelator.cxx`, read 15 November 2026, the code of today and not
    necessarily that of the train): V0s with the PDG of the hypothesis and physical primary (with the Λ from Ξ apart),
    cascades the same, the phi from a K⁺K⁻ pair of primaries with a common phi mother. The mass is the reconstructed
    one, pT and y the generated ones. So what a window removes from them is true signal outside it.
  - The MC productions have a second wagon, `phi-strange-correlation_TightAssoc`, with the window. In
    `AnalysisResultsMC_136_2026_LowIRaf_PtMod_20ottobre.root` its reconstructed counts over the default wagon's are
    K0S 0.9889, Λ 0.9942, Ξ 0.9929, Ω 0.9966, π 1.0000, the generated identical: about 1% of true signal is outside
    the window, and an efficiency without the window counts it while the pairs do not, so the yields would be about
    1% low. Inferred from the counts: these files have no train record, so neither the options of TightAssoc nor
    whether its window is the data's ([0.475, 0.515] for the K0S on train 786854) are known; the record would come
    from `Macros/downloadHYOutput.py`.
  - The usual practice (the owner) is the opposite of a window: the efficiency on the whole sample, with selections
    that keep all of it in, except for the pions, which are tracks.
  Options: (a) the efficiency in the window of the pairs, from the TightAssoc wagon (not possible for the phi, above);
  (b) the efficiency without the window and a separate correction for the fraction of signal outside it; (c) no
  window on the pairs and the background of the associated particle subtracted from its sidebands, as for the phi.
- No mass window online (`select{K0S,Xi,Omega}InSigRegion` off, or a mode other than ΔY-vs-Δφ) with `apply_purity`
  on stops the run (the owner, 14 November 2026): every mass was counted, and the purity of a window does not
  describe that sample. In a correlation analysis the alternative to the window is to subtract the background of
  the associated particle from its sidebands too, as is done for the phi.
How a device is found in a record (`TrainConfig::Devices`), from what Hyperloop returns (observed on train 786854,
not enforced by the download): each wagon's configuration comes with its dependencies, so a producer
(`pion-track-producer`, `v0-reduced-cand-producer`, ...) appears in every wagon that depends on it, with the same
options, since in the train it is one device (a table cannot be produced twice) and its directory has no suffix.
The `_id<wagon id>` suffix of a directory of `AnalysisResults.root` is added only to an analysis task that runs in
several wagons of one train (`phi-strange-correlation_id66810`). A device without the suffix found in several
wagons with different options is an inconsistent record, and stops the run. Each task checks only the devices it
reads, from the first component of its paths (`base_path_data`, `hist_name`): no check of every directory of the
file, so the service wagons the record also holds are never read (the owner, 14 November 2026).

**Idea 2: an `OutputObj` in the O2Physics task.** `OutputObj<T>` (`Framework/AnalysisHelpers.h`) writes any
TObject into `AnalysisResults.root`; a `TNamed`/`TObjString` holding the relevant configurables as JSON would
make each file describe itself. Two limits: it covers only the tasks that are modified (not the producers or
`track-selection`), and Hyperloop merges the outputs of many jobs, so the object needs a sensible `Merge` —
how the merger treats a `TObjString` is not known and must be tested by merging two outputs before relying on
it. Writing the binnings this way as well is not worth it: they are already on the axes, and a second copy is
one more thing to keep aligned.

Suggested order: idea 1 first (complete, no O2Physics change), idea 2 only as a complement once the merge
behaviour is verified.

**Idea 3: setting the wagons through the Hyperloop MCP server** (30 November 2026, noted, not set up). The other side
of the same gap: what reaches a wagon is set by hand on the Hyperloop page, and on 30 November the sync after the
merge of #18958 moved existing keys to the new defaults in some wagons and not in others, so every wagon was
downloaded, compared and re-uploaded by hand. O2 has an MCP server for Hyperloop,
`Framework/Core/scripts/hyperloop-server/hyperloop_server.py` (AliceO2 #15451, May 2026; then #15734, #15829,
#16111): read tools (`wagon_config`, `train_wagons`, `analysis_wagons`, `train_detail`, ...) and write tools
(`set_wagon_config`, `sync_wagon`, `clone_wagon`, `set_wagon_dependencies`). Not usable on this analysis's wagons
as merged:
- the write tools are hard-locked to analysis 50446 ("O2 Development") and off unless `HYPERLOOP_ALLOW_WRITE=1`;
- authentication goes through the security proxy of `alisw/ali-bot` (`security-proxy/`, a local daemon holding the
  grid certificate), and the module `security_proxy_client.py` the server imports is in neither AliceO2 nor ali-bot
  (checked 30 November 2026), so the server does not start.
Using it means the proxy, the missing module, and either a local copy with this analysis allowed (which removes a
guardrail the authors put there on purpose) or a configurable analysis upstream (to ask the author). Either way the
check stays the same as by hand: after a write, download the wagon's configuration again and compare it with what
was meant. Reading needs none of this: `Macros/downloadHYOutput.py` already queries the Hyperloop API with the grid
certificate (`download-configuration.jsp` with a `wagon_id`).

## 13. Corrections across O2Physics and the framework: a plan in phases

Recorded on 16 October 2026, after a review of `phiStrangeCorrelation.cxx`. Several changes on the
O2Physics side have a counterpart here, and the order matters; this section is the plan, with the decisions it
still needs marked as such.

*Where it stands (2 December 2026).* The O2Physics branch below was merged upstream as #18958 on 27 November 2026
(`36fded884`): phase 0 is closed, `propagateEffError` is gone online. Phase 3 is done here (section 12). The π: the
map without the window, its MC window efficiency and the checks are done (*The ε_win design*, steps 1-4); the
maps are in CCDB per interaction-rate class (2 December, `perPeriodEfficiency` tested locally on two runs of two
periods), and the data trains with them run on every 2026 period. Still to do here: ε_win from data, the purity of
the counted π sample, the reader of the zero-efficiency and out-of-map counters, and phase 4.

**What is already done.** On the O2Physics branch `phistrange-ccdb-ownership` (fork `scannito/O2Physics`,
pushed, no PR yet), four commits, rebased on upstream `master` `8a6e896b6` on 17 November 2026 (the state of that
day; merged since, above):

- `7bbc55e22` — the efficiency maps are non-owning. With caching on, which is the default
  (`mCachingEnabled = true` in `BasicCCDBManager.h`; `setCaching(true)` only states it), the manager owns
  every object it returns and hands out a raw pointer: the task's `shared_ptr` deleted each map twice, and at
  a run change with `perPeriodEfficiency` the reassignment deleted a map the cache was still serving
  (use-after-free on the second run). They are also fetched once as `TH1` and dispatched with
  `dynamic_cast`: the cache is keyed by path only and returns `reinterpret_cast<T*>` of what it holds, so
  asking a path as `TH3D` and then as `TH2D` returned a `TH2` as a non-null `TH3` on a cache hit. `TH1` works
  for both because the CCDB API reads with `TFile::GetObjectChecked`, which accepts the class or a derived one.
- `fe762a2f0` — the code commented out in #18061 is removed (the user's rule: commented code goes at the next
  PR), with seven unused axes and the "TO BE REMOVED" tags on `cutZVertex`/`vertexZAxis`, which stay.
- `28be7d7be` — the weighted histograms are filled with the weight alone and `Sumw2`; the per-entry map
  uncertainty goes, with `propagateEffError` and `customFillHist`/`customFillTHn` (point 3 below).
- `ac7d93fde` — a candidate whose efficiency cannot be computed is dropped and counted, per particle (point 5).

The only conflict of the rebase was upstream #18390 (`std::vector<double>(x)` for `(std::vector<double>)x` in the
axes), kept in the lines the clean-up leaves. Checked: both files compile (`-fsyntax-only`; a planted error is
caught), clang-format and the O2 linter pass, and the partial aliBuild build (`Common`, the two Strangeness
directories) installs both executables. Not yet done: a run on data, the PR description (phase 0).

### Where the two sides touch

1. **The efficiency maps.** `MCCorrectionTask` produces them, `uploadToCCDB` puts them in CCDB, the O2Physics task reads
   them. The axis order must agree: 3D = (multiplicity, pT, y), 2D = (pT, y), as `BoundEfficiencyMap` reads
   them. Nothing checks it. The bin errors matter too: the online propagation uses them.
2. **Where a correction is applied.** The efficiency of a particle is applied online (`applyEfficiency`,
   `applyPhiEfficiency`) or here (`acceptance_efficiency` in the `corrections` block), never both. With
   `applyEfficiency` on, the online task corrects **every** active associated species; only the φ can be left
   out. Valid combinations: everything online and nothing here; associated online and `["Phi"]` here; nothing
   online and everything here. Signal loss and event loss, where a consumer applies them, are applied here, never
   online; only the `*_online_efficiency_no_phi` blocks do. *Checked since 12 November 2026*, when the input has a train
   configuration (section 12): `CorrelationTaskBase::CheckOnlineCorrections` stops a run that applies the
   efficiency of a particle online and again here, and warns for an associated species corrected in neither
   place. Not checked: a map uploaded as efficiency x signal loss (`particle_correction_mode: "combined"`) and
   `signal_loss` applied here as well; the record says which map was read, not what it holds.
   The split by particle works because the pair weight factorises, 1/(ε_φ · ε_assoc): one factor can come
   from the task, the other from here (`totalCorrection = phiCorrection * assocCorrection` in `CorrelationTaskBase`). For the
   *same* particle the two are not interchangeable even in principle: online, each candidate gets its own
   efficiency in (multiplicity, pT, y); here, a pT cell is divided by one average efficiency, with the y
   dependence already integrated out.
   The `no_phi` blocks listed `["K0S", "Xi", "Pi"]` in `apply_efficiency_to` with `active_corrections:
   ["signal_loss", "event_loss"]`: no double efficiency. The key name was what misled (it meant "corrections
   to", not "efficiency to"), one of the reasons for the per-particle `corrections` block, where those blocks
   now list the three particles with `signal_loss` only.
   The consumers and where each correction comes from (the owner, 28 November 2026). Every data consumer of the
   correlation runs with `eventSelectionType` 0, the sideband subtraction. Two MC consumers make the corrections:
   one without trigger (`eventSelectionType` 0), for the efficiencies, and `WTrigger` (`eventSelectionType` 1,
   the producer's `...WPhi` processes), for the signal loss and event loss in events with a φ.

   | data consumer | corrected | efficiency | signal loss, event loss | π primary fraction |
   |---|---|---|---|---|
   | offline efficiency | φ and associated | here, from the MC without trigger | none | here, MC without trigger |
   | online efficiency | φ and associated | online, maps from the MC without trigger | none | here, MC without trigger |
   | online efficiency NoPhi | associated only | online, the same maps | here, `WTrigger` MC | here, MC without trigger |

   In the configuration (9 December 2026): `corrections_file` is always the file of the MC without trigger, and
   the `WTrigger` one is `wtrigger_corrections_file`, required where signal loss or event loss is applied;
   `corrections_file` too is required only where a map is read from it (an efficiency, or ε_win or f_prim with
   `"source": "mc"`; since 10 December 2026, before always), so that a block's provenance names no file that gave none
   of its numbers: a NoPhi block with only the signal and event loss here needs none. Until then
   the NoPhi blocks pointed `corrections_file` at the `WTrigger` file, so that whatever else they read from it came
   from the `WTrigger` MC; a block of that time stops at the missing key.
   *Checked since 9 December 2026*: swapped, or the same file in both, the NoPhi blocks would take their signal and
   event loss from the MC without trigger, or the primary fraction from the `WTrigger` one, with no error, and only the
   names typed in the MC and data configurations said which is which. `mc_correction_task` stamps whether its MC
   counted only the events with a φ (`PhiTriggeredMC`, from `eventSelectionType` of the correlation devices it reads,
   the same in all its inputs), and `CorrelationTaskBase::MapFileOf` requires it false for `corrections_file` and true
   for `wtrigger_corrections_file`; unstamped, a warning.

   "NoPhi" means no efficiency for the φ: the φ trigger enters through the signal loss and event loss of the
   associated particles in φ events. The online maps are the same for the two online consumers, never ones made
   with `WTrigger`; `eventSelectionType` 1 makes only numbers applied here.
3. **The uncertainty of the maps.** It is the same for every entry that reads a map bin, so it is fully
   correlated: summed in quadrature per entry it is underestimated by √N, and it is also correlated across the
   Δφ/Δy bins it feeds. A worked case: ε = 0.50 ± 0.05 (10%), so w = 2 and wErr = 0.2; 100 pairs in one
   (Δy, Δφ) bin, all from the same map bin; content 200. Per entry: statistical √(100·4) = 20, map
   √(100·0.04) = 2, i.e. 1%. Correct: the map term is 100·0.2 = 20, i.e. the 10% of the map. The per-entry
   sum makes a systematic shrink with statistics, which a systematic does not do.
   - Online, the productions so far add `wErr²` per entry (`propagateEffError: true`, which the user always
     set). On the branch (`28be7d7be`, 12 November) the task fills only the weight, with `Sumw2`: the error of a
     bin is the statistical √Σw². The per-entry term was dropped rather than kept as a default, as first planned
     with an `effErrorOffline` switch, because it is not a partial propagation: it gives the statistical error
     times √(1 + r²), numerically the same as leaving the map out, and it cannot be separated afterwards. Bin
     contents do not change; errors shrink by √(1 + r²) where the efficiency is applied. The map uncertainty
     is left to be propagated afterwards.
   - "Propagated afterwards" cannot mean here, from the output alone: the map is read at the y of each
     particle, and the output keeps only Δy, so the map bins behind an output bin are unknown. It means runs
     of the task with the map shifted by ±1σ, compared here as a systematic (phase 4).
   - Here, it is not propagated at all: `totalCorrection` is read with `GetBinContent`
     (`CorrelationTaskBase`, where `phiCorrection` and `assocCorrection` are built) and divides the spectrum with
     `Scale(1.0 / totalCorrection)`, so its error is lost. Here it *can* be propagated from what is at hand,
     because a whole pT cell is divided by one number: a shift of `totalCorrection` by ±1σ, fully correlated across
     the Δφ bins of the cell. It belongs at trend level, as the normalisation does.
     *Measured on 27 October 2026* (2026 HighIR, offline efficiency, the maps integrated in multiplicity, measured
     trends at |Δy| < 1): carried as one factor per pT bin of the spectrum (Y_k · σ_ε/ε; the map bins are
     independent MC counts, so the bins add in quadrature), the MC-statistics error of the associated maps is 0.001%
     of the π trends (statistical 0.04-0.08%), 0.01% of the K0S (0.4-0.7%), 0.11-0.13% of the Ξ (2.5-8.9%) and
     1.1-1.3% of the Ω (9.6-18.6%): negligible, the Ω included once added in quadrature. The φ map, 0.13-0.78% per
     bin, cancels in part between pairs and triggers (next point). Being integrated in multiplicity, one map bin
     moves every class together. This is the MC statistics only; the efficiency uncertainty that matters
     (material, tracking, selections) is a systematic. Macro: `~/alice/claude-sandbox/plots/effmaperr.C`.
   - **The φ map: what cancels and what does not.** Offline, the triggers and the pairs of a trigger-pT bin j are
     divided by the same ε_j (one reader, `CorrelationTaskBase::Correction`, serves `CountTriggers` and
     `totalCorrection`). In one multiplicity class, leaving the associated efficiency aside, the per-trigger yield is

         Y = Σ_j N_j / Σ_j M_j,   N_j = P_j/ε_j (pairs),   M_j = T_j/ε_j (triggers)

     With a single trigger-pT bin Y = P/T: ε cancels exactly, and its error with it. With several,

         ∂ln Y / ∂ln ε_j = f_j − g_j = f_j · (1 − y_j/ȳ)

     where f_j = M_j/ΣM is the share of the corrected triggers in bin j, g_j = N_j/ΣN the share of the corrected
     pairs, y_j = P_j/T_j the per-trigger yield of bin j and ȳ its average. The map bins are independent MC
     counts, so

         σ_Y/Y = √( Σ_j [ (f_j − g_j) · σ_εj/ε_j ]² )

     It vanishes when the per-trigger yield does not depend on the trigger pT, and grows with that dependence
     (harder triggers bringing more associated particles is the expected case). Counted on the triggers alone
     it would be √( Σ_j [ f_j · σ_εj/ε_j ]² ), which is what the `test` branch of 1 August did: it adds to the
     normalisation what the pairs take away. It is not an upper bound of the true residual in general: that needs
     |f_j − g_j| ≤ f_j, i.e. g_j ≤ 2 f_j, in every bin, and a high-pT trigger bin with 5% of the triggers and 20%
     of the pairs breaks it. The bound that always holds is |f_j − g_j| ≤ max(f_j, g_j).
     Three conditions under which this holds: the correction is applied offline (online, the pairs are weighted
     per candidate and the triggers by another route, so nothing guarantees the same number on both sides);
     the φ map is the one read by `Efficiency` for both; the bins of the map are statistically independent.
     With the map integrated in multiplicity, ε_j is the same in every class, so the residual is correlated
     across classes (with a different weight f_j − g_j in each).
     Nothing in the code accounts for it: `CountTriggers` leaves the φ efficiency out on purpose, the pairs drop
     it with `Scale(1.0 / totalCorrection)`.
     *Measured on 28 October 2026* (`correlation_task_offline_efficiency_2026_highIR_updated`, 1D engine, the φ map
     integrated in multiplicity, 7 trigger-pT bins; N_j summed in the task over the associated pT bins of the
     |Δy| window, T_j, ε_j and σ_εj as the task reads them). The φ map is 0.13-0.78% per bin (0.13% at low trigger
     pT, 0.78% in 6-10 GeV/c). f_j − g_j is small and has one sign pattern: positive in the lowest trigger-pT bins,
     negative above, i.e. the per-trigger yield grows with the trigger pT, more so in the low-multiplicity classes
     (|f_j − g_j| ≤ 0.04 for π, K0S and Ξ, up to 0.2 for the Ω, where it is mostly the Ω's statistical scatter).
     Residual on the measured trends, against their statistical error:

         π    0.001-0.009%   (stat 0.04-0.13%;  largest at 70-100%, an eighth to a sixth of the statistical error there)
         K0S  0.001-0.010%   (stat 0.3-1.0%)
         Ξ    0.004-0.027%   (stat 1.5-8.9%)
         Ω    0.004-0.06%    (stat 7-32%)

     Counted on the triggers alone it would be 0.08% in every class and for every species: 10 to 100 times the
     residual, and larger than the π statistical error. Added in quadrature, the residual moves the π error by
     less than 1.5% of itself, and the others by nothing visible: negligible, as the associated maps. It is also
     not a per-class number: g_j depends on the species and on the |Δy| window, so it could not go into
     `h1NormalisationRelError` without becoming one histogram per species and window. Not propagated, for these
     reasons; to be measured again if the trigger-pT binning, the φ map or the efficiency mode changes.
     Instrumented copy of `RunLegacy` and the script: `~/alice/claude-sandbox/phieff/` (not in the repository).
4. **The mass windows.** The defaults in the O2Physics task, the train configuration and `integration_range`
   in `fitConfig.json` agree only because they were set by hand (section 12). Checked on 29 October 2026 against
   the train of the 2026 HighIR production: `rangeMPhiSignal` {1, 1.05} and `rangeMPhiSideband` {1.06, 1.08}, as in
   `fitConfig.json` (the task's defaults are {1.0095, 1.029} and {1.1, 1.2}). Agreeing was not enough: the sideband
   was counted in whole 1.5 MeV mass bins, [1.059, 1.08] instead of [1.06, 1.08], 4.5-5.0% too many candidates
   (`DESIGN_HISTORY.md`, *The φ sideband counted on its window*). A window that comes from the train has no reason
   to fall on the binning; what the fit computes on it must not assume it does.
5. **Candidates with zero efficiency.** The online task gives weight 1 to a pair whose efficiency product is
   ≤ 0 (for instance a candidate outside the map), and loses the correction of the other particle too.
   `hStrangeCorrelation` sets the efficiency of that particle alone to 1, silently. Either way the number is
   wrong and nothing says so. A zero efficiency comes from a candidate outside the range of the map, or from
   a map bin without MC statistics; in both cases the right correction is not computable, and weight 1 mixes
   corrected and uncorrected entries in the same bin. Recommended: check per particle, discard and count
   (an acceptance cut that closure tests see); the fallback is efficiency 1 for that particle alone, as
   `hStrangeCorrelation` does, plus the counter. `hStrangeCorrelation` also adds the efficiency error per
   entry (`fillCorrelationHistogram`), so it is no reference for point 3 either.
   Done on the branch (`ac7d93fde`, 12 November; the user chose discard and count): the check is per particle;
   a φ that fails is dropped before the trigger count and its pairs, an associate per pair, and each is counted
   over multiplicity, pT and y: the φ in `zeroEfficiency/SE/h3Phi` (once per candidate; the mixed event's φ are the
   same candidates and are not counted again), the associates per pair in `zeroEfficiency/{SE,ME}/h3<particle>`. The
   candidates beyond the last pT bin of a map, dropped by the same rule, are counted alike in `outOfMap/` (27
   November: until then they were dropped uncounted, 34 φ of 8549 in a local data run). Reading the counters here is
   still to do.

### Phases

**Phase 0 — close the current O2Physics branch.** No dependency on this side. A run on data with
`perPeriodEfficiency` and more than one run, compared with an earlier output produced with
`propagateEffError: true`: bin contents must agree, errors must be smaller by √(1 + r²) where the efficiency is
applied, and the entries that had weight 1 for a zero efficiency must be missing and counted in
`zeroEfficiency/`. Then the PR to `AliceO2Group/O2Physics`, and `propagateEffError` removed from the wagon
configurations.

**Phase 1 — replace the correction keys here with a per-particle structure. Done on 16 October 2026** (see
*The correction configuration: done* below). Independent of O2Physics. The
names say "efficiency" but the keys cover every correction: `apply_efficiency` decides whether
`LoadCorrections` runs at all (efficiency, signal loss, event loss), `apply_efficiency_to` lists the particles
efficiency *and* signal loss go to, `input_efficiency_file` is the `Corrections` file. First proposed as a
rename (`apply_corrections`, `apply_corrections_to`, `input_corrections_file`), then replaced by a structure:
see *The correction configuration is per particle* below. The C++ side is designed first, the JSON after. The
old keys were first made to throw, naming what replaces them; that check was removed on 19 October,
since `corrections` is required and an unmigrated configuration stops at it (`CLAUDE.md`, *Configuration*). `DESIGN_HISTORY.md` keeps the old names, being a record of what was.

**Phase 2 — small O2Physics changes, with a reader here.** Defaults aligned with the train: not only the mass
windows, several configurables have defaults that differ from what the trains use (deferred by the user, 16 October).
Zero-efficiency candidates checked per particle, not on the product, and counted in a histogram per species:
done on the current branch (point 5). This side reads the counter and issues a `Logger::Warn` when it is not
empty: still to do.

**Phase 3 — let the framework know how the train ran.** Section 12, ideas 1 and 2. What is needed for the
corrections: `applyEfficiency`, `applyPhiEfficiency`, the CCDB path of the maps, the mass windows. Done with
idea 1, the train records of section 12 (12–16 November), with no O2Physics change; which CCDB object a train
read is the part still open there. With that, the framework throws when `acceptance_efficiency` is applied to a particle already
corrected online, compares the windows with `integration_range`, and records the online settings in the
provenance. A file without the information (every production made so far) gets a `Warn`, not an error, or the
existing productions become unusable. (Since 30 December 2026 a purity stops without it: its window comes from there.)

**Phase 4 — propagate the map uncertainty properly.** O2Physics: a way to shift the map by nσ, either a
configurable used in separate wagons or extra histograms filled in the same pass with the shifted weights.
Here: a systematic from those outputs, and, for the corrections applied here, the uncertainty of `totalCorrection`
propagated at trend level. The online side of it, the plain fill with `Sumw2` in place of the per-entry
version, is already on the branch (point 3).

Order: phase 3 before phase 4, because without knowing how the train ran the framework cannot choose which
propagation applies.

### The correction configuration: done

Phase 1 is done (16 October 2026): the correction keys are replaced by a per-particle
`corrections` block. The design, its reasons and how it was checked (identical numbers on every
output object, 12 refusals tested) are in `DESIGN_HISTORY.md` (*The corrections block*, *How the
corrections block was checked*); the keys are in `README.md`. What is left of it:

- **The K0S to `"mult": "binned"`.** Every configuration still says `integrated` for every particle,
  which reproduces the earlier numbers. Moving the K0S, as the user's efficiency studies suggest, is
  a physics change of its own: one key per mode block, and a K0S whose trends move by up to 2.4% in
  the one task where it was tried.
- **The species-specific corrections**, below: their keys are reserved and refused.
- **Phase 3** checks `perParticle[p].efficiency` against the particles corrected online.

### How the O2Physics side is delivered

- **The current branch.** Four commits, one PR or several: the ownership fix (a crash, small, to go in fast),
  the clean-up (pure removal, 320 lines that would hide the fix), `Sumw2` (changes the errors), zero efficiency
  (changes the contents). The ownership fix and the clean-up apply alone on upstream `master` (checked with
  `git merge-tree` on 17 November); `Sumw2` and zero efficiency do not, they build on the commits below them.
- **What is left forms a stack on it.** Zero efficiency (phase 2) went into the branch, and phase 3 needed
  no O2Physics change. The shifted maps (phase 4) build on the branch. The defaults are independent and go
  straight to `master`.
- **Stacking from a fork.** GitHub's native stacked PRs and ghstack need every branch in the target
  repository, and the user has no push on `AliceO2Group/O2Physics`. Sapling (`sl pr submit`) works from a
  fork: it pushes `prNNNNN` branches to the fork and opens overlapping PRs upstream, each containing the
  commits below it, with the stack listed in a footer. Giulio Eulisse uses it in O2 and O2Physics (O2 #15443
  and #15444: merging the top PR landed both commits; O2Physics #16158, #17725). Without Sapling the same
  shape is kept by hand: PR n on `master` with "depends on #…", and `git rebase --update-refs` after each
  squash-merge.
- **Sapling and aliBuild**, measured on a scratch clone (Sapling 0.2.20260929, aliBuild 1.17.44). aliBuild
  supports Sapling (`alibuild_helpers/sl.py`) and uses it for a development package whose source has `.sl` or
  `.git/sl`, when `sl` is in `PATH`; any `sl` command in a git checkout creates `.git/sl`. With Sapling the
  build is named `O2Physics-latest-none` unless a bookmark is active; commit and clean-tree hash are the same
  as with git (whether the switch forces a rebuild was not checked). Git and Sapling must not both *write* in
  one checkout: `sl commit` moved the checked-out git branch, `sl prev` detached HEAD, `sl hide` deleted a git
  branch that pointed to hidden commits. Read-only git commands are harmless. A second checkout for Sapling
  is costly with aliBuild (it needs `alidist` and `O2` next to it, and two copies on the same commit may share
  a build directory configured for the other's sources, not checked), so the plan is one checkout, Sapling
  only. `brew install sapling` upgrades `openssl@3` and `python@3.13`: not while a build runs.

### Species-specific corrections: π primary fraction, Λ feed-down

**The π primary fraction from MC (8 December 2026).** `mc_correction_task`, with `"primary_fraction": true` on the π entry
of `mc_particles` (and its `producer_path`, shared with `nsigma_window`), divides the producer's `h2RecMCDCAxyPrimPi` by the sum of it, `h2RecMCDCAxySecWeakDecayPi` and
`h2RecMCDCAxySecMaterialPi` (`h3…`, with a multiplicity axis, since O2Physics #19402), each projected on pT over every
DCA_xy and multiplicity bin and merged onto the map's binning before the ratio, multiplicity-integrated, into `PrimFrac/MultBin/
h1PiPrimaryFraction_<union>`; next to it, at `PrimFrac`, the selection of the producer from the MC record, without
a window (`AnalysisStructures::PionProducerSelection`, `TrainConfig::WritePionSelection`; why each track cut, and why
not the rest, at `PionTrackCuts`).
A secondary born outside the inner ITS layers has fewer clusters there, so the cluster cuts change the fraction as the
DCA cut does. The correlation tasks multiply the π spectrum by it, as by the purity, with
`corrections.particles.Pi.primary_fraction` (`"source": "mc"`, `"mult": "integrated"`; `"data"` and `"binned"` stop
the run), after comparing the stamp with the selection of the producer of their pairs: different stops, not known
on either side warns. It is read from `corrections_file`, the MC without trigger, in all three consumers, NoPhi
included (the owner, 9 December 2026), as the efficiencies are. Its error enters every bin of the spectrum, as the
window efficiency's does, although it is one map for every class and every Δy limit, so correlated across them
(CLAUDE.md, *Physics*): a choice, not a right treatment, small while the secondaries are below 1 %, where the larger
uncertainty is how well the MC describes them, which the template fit on data is for. Refused for the WPDG task, whose pions are primary. Measured on all the selected pions and
applied to those associated with a φ, the open question of `QUESTIONS_FOR_EXPERTS.md`. On LowIRae the secondaries are
0.6 % of the selected true pions.

**The track cuts in the pion selection (10 December 2026).** Until then the stamp of the pion map, ε_win and the π
purity (`PionSelection`) held the n sigma window and the producer's TOF rule only, and the primary fraction had a stamp
of its own with the track cuts; the map is counted after the whole selection of the producer, so DCA, cluster or
rapidity cuts that differed between the MC and the data changed the efficiency with no error. Now `PionSelection`
holds the window and the selection of the producer (`PionProducerSelection`: the TOF rule and the track cuts,
`PionTrackCuts`, and since 23 December the rejection of the other species, below), read from the record with the rest, and
one stamp and one comparison (`CorrelationTaskBase::RequirePairsSelection`) serve all four: whole for ε_win
and the purity, the producer's part for the map, whose window is compared apart, and for the
primary fraction, counted without a window. The primary fraction compares the whole TOF rule, where it compared the
requirement alone: a stop that may not be needed, never a number let through, as for `minPtTOF`. A stamp written
before, without the cuts, gives a warning and they are not compared (the owner, 10 December 2026), so that the files
already produced stay readable; the primary fraction's of 9 December, in the layout it had, stops the run: re-run
`mc_correction_task`. `mc_correction_task` stamps ε_win^MC and the primary fraction with the producer's part of the
selection of the pion map, read from the same records: one producer is one device in a record, so the device at
`producer_path` is only required to be the correlation device itself where it selects its pions, and a producer where it
reads their tables (`TrainConfig::PairsWithCandidatesFrom`), in `data_correction_task` as well. Which producer is not
checked: a wrong one does not hold the histograms, and the run stops there.

**The pions selected in the correlation task (22 December 2026, O2Physics #19402).** The cuts of the pions are now a
group, `pionSelectionOpts.*`, in `pion-track-producer` and in `phi-strange-correlation`, which selects them itself when its
processes `…InTask` are on. The device whose cuts are the pairs' is told by those switches
(`TrainConfig::PairsPionProducer`), and its histograms are where `producer_path` says, `pi/` of the correlation task in
that case. There each subwagon has its own cuts and histograms, so `data_correction_task` reads the selection of the
devices whose pions are at `producer_path`, and not of every correlation device of the train.

**The purities of the strange species in such a train (23 December 2026).** `hist_name` is checked in the same way: the
purity is that of the candidates of some correlation device, and its mass window is compared with the fits'.

**The cuts of the phi, the V0s and the cascades (23 December 2026).** Stamped in `Corrections.root`, `Purity.root` and
`PhiDataHistograms.root` (`IONames::OnlineSelectionPath`), one TNamed per cut, and compared with those of the pairs
(`TrainConfig::OnlineCuts`, `CorrelationTaskBase::RequirePairsCuts`), so that a map or a purity of the nominal cuts is
not applied to a subwagon that varies the cos(PA). As the train has them and not interpreted, unlike the pion's: more
than 90 options, of which only the exceptions are named in the code. Another value stops the run; a cut on one side only
is a warning, as an option that was renamed and a cut that was added look the same (`applyBachBaryonCut`).
- **The TPC PID of the daughters** (`nSigmaCutTPCSec*`) acts in the data only, so against an MC a difference is a
  warning: what it loses is in no efficiency, 0.01% of the V0s at 4σ but 9% at 2σ (two Gaussian daughters). With the
  same value on both sides nothing is said, and the loss is there all the same.
- **The `etaMax` of the phi** acts on the reconstructed kaons since #19402, and before on the generated ones alone: the
  same 0.8 is another phi, and is stamped so.
- **`furtherV0Selection`**, one switch of the V0s until October 2026, is read as the four that replaced it.
- **The event loss and the signal loss** of the `WTrigger` MC are of generated particles, but in the events with a phi,
  which the cuts of the phi decide: the `Phi` stamp of `wtrigger_corrections_file` is compared where one of them is read.
- **Open.** The efficiency applied online (a warning): the train says which map it read, not with which cuts it was made.
  The mass window in which `event-selection-producer` looks for the phi of an event (`rangeMPhiSignal`, 1.00-1.05 in every
  train) is not compared with that of the pairs.

**The η cut and the rejection in the pion selection (23 December 2026).** Subwagons can now vary every cut of the pions, so
these joined the selection that is stamped and compared between the MC and the data:
- **The rejection of the other species** (`PionRejection`: `pidTPCMaxHadrons`, `pidTOFMaxHadrons` and, with
  `applyElRejection` on, `pidRangeTPCEl`), which no check saw before. 3, 3 and off in every train until then. A stamp
  written before, without it, gives a warning, as for the track cuts.
- **`etaMax`**, new in #19402 (0.8), a track cut stamped as the train has it and compared by what it does
  (`PionTrackCuts::EffectiveMaxEta`): at |y| < 0.5 and pT > 0.2 GeV/c the pions have |η| < 0.6 (sinh η = sinh y · m_T/p_T),
  so 0.8 removes none and equals no option, as in the trains before. Compared by value, it would stop every MC of before
  against the data of after, with the same pions.
- **The pT threshold** (`cMinPionPtcut`, 0.2 GeV/c in every train until then), which that needs, and which inside a pT bin
  removes part of its pions. In a stamp written before it is not known: taken as the pairs', with the same warning.

Not compared: the options of the `track-selection` service (`itsMatching`, `etaMax`, `ptMin`…), which decide
`isGlobalTrackWoDCA`. They are the same in every train record (23 December 2026), and nothing checks it; the record holds
them, so they could be compared too.

#### The Λ feed-down

The Λ (and anti-Λ) from Ξ decays, subtracted from the corrected Λ spectrum of each cell (multiplicity class, Δy window)
before it is written, fitted and integrated (23 December 2026, `FeedDown.h`). For the Λ bin i:

  term(i) = Σ_k f(i,k) · X(k) / (ε_Λ(i) · SL_Λ(i) · Δ_i),  X(k) = Y_Ξ(j) · Δ_j · SL_Ξ(j) · w(k,j)

- k: the fine Ξ pT bins of the MC histograms; j: the wide bin of the measured Ξ spectrum that holds k; Δ the bin widths,
  because a spectrum is a density and f relates numbers.
- f(i,k) = reconstructed Λ in i from a Ξ generated in k, over the generated Ξ− + Ξ+ of k. It holds the branching
  ratio and the acceptance and efficiency of the secondary Λ, so the term is divided by the ε_Λ the spectrum was divided by.
- The denominator of f has both charges and the numerator one: the measured Ξ spectrum, which f multiplies, is Ξ− + Ξ+,
  while the Λ come from the Ξ− and the Ξ0 and the anti-Λ from their antiparticles. Over the Ξ− alone the term of the Λ
  would be twice as large. It assumes in the data the Ξ+/Ξ− ratio of the MC (631/625 generated in the local test of 23
  December 2026); measuring the two apart would drop the assumption (*Limits*, below).
- ε_Λ is the multiplicity-integrated map, as f is, in every consumer, also where the efficiency was applied online: it
  relates the two counts of one MC, whoever corrected the pairs.
- Y_Ξ: the corrected φ-Ξ spectrum of the same cell, purity included.
- w: how the Ξ of a wide bin are spread inside it, `xi_shape`: the Levy fitted to that spectrum (`fit`), or the MC (`mc`).
  The Ξ outside the measured pT come from the fit whatever the shape, and their part of the term is written apart.
- SL: the signal losses, only where they are applied (NoPhi). f counts the Ξ of the reconstructed events and Y_Ξ those of
  all, so only the ratio of the two losses is left.
- The neutral Ξ is not measured, `neutral_xi`: `mc`, the Λ from it as the generator makes them, or `twice_charged`, as many
  as from the charged one. The two values of each choice are its systematic.

Written: by `mc_correction_task` (`"feed_down": true` on the Λ and anti-Λ of `mc_particles`), f from charged and neutral
mothers and the generated Ξ, in `{binning_name}/FeedDown/{species}`; by the correlation tasks, in
`{scheme}/{section}/{species}/FeedDown`, the spectrum before, the term, its part from outside the measured pT and the X(k)
it was made from. What was asked is in `Applied/feed_down`.

What stops the run: an efficiency counted in a mass window, since the Λ of f are counted without one (it would not divide
out); a charge without its generated Ξ (O2Physics fills each only with its Λ in `activeCorrelationTypes`); an MC that counts
only the events with a φ; the Ξ not among the associated particles, not extrapolated, or with its efficiency or that of the
Λ applied nowhere. A cell whose Ξ spectrum is empty or whose fit did not converge follows `on_invalid_correction_bin`.

Checked with a toy (Ξ spectra different in the data and in the MC): the term over the true one is 0.99-1.02 with the
statistics of the toy with the `fit` shape, 0.96 ± 0.07 in 4.2-6.4; with the `mc` shape 0.95-1.03, and 0.66 in 4.2-6.4,
where the wide bin holds most of the difference.

Limits.
- Not in the errors of the bins: one Ξ bin moves several Λ bins together, the Λ and the Ξ of a cell share the error of the
  Ξ (and so does their ratio), the error of ε_Λ is common to the spectrum and to every class.
- **To propagate: the error of the extrapolated Ξ.** The X(k) outside the measured pT have error 0, which is a missing error
  and not a small one: `Compute` receives the fitted function without its covariance, and `TF1::IntegralError` without a
  matrix takes that of the last fit made, which may be another. To do: keep the covariance of the central Ξ fit next to the
  function, pass it to `IntegralError`, and sum these k linearly, since they move with the same parameters (today each is a
  range of its own, so they would add in quadrature). Left out even then: the correlation with the measured Ξ the fit was
  made on, and the choice of the function, a systematic. How much it matters is told by the part of the term from outside,
  written apart; not measured yet (30 December 2026).
- **To propagate: the error of the signal losses** (NoPhi only). `Compute` reads their contents and not their errors, the MC
  statistics; the spectra do the same (section 13, *The uncertainty of the maps*). SL_Ξ cancels for the measured Ξ, whose
  spectrum was divided by the same bin of the same map: its error matters only through the fit, so mostly for the Ξ outside
  the measured pT. SL_Λ divides the inclusive spectrum and the term alike, so its error is one factor on the primary
  spectrum of each pT bin: to be propagated there with that of the other maps, not added to the term as independent.
- The Λ from Ω decays are not subtracted.
- |Δy| < 0.1 is biased if the φ-Ξ near side is narrow (below).
- Not on in any configuration: it needs MC trains with O2Physics #19402, with both Λ and anti-Λ in
  `activeCorrelationTypes`, no mass window in the efficiency, and the last Ξ edge at 6.4.
- To do with those trains: an MC closure, the inclusive spectrum minus the term against the primary Λ.
- Possible later, not planned: matter and antimatter apart, the Λ corrected with the Ξ− alone and the anti-Λ with the Ξ+.
  It would drop the assumption on Ξ+/Ξ−, and each Ξ spectrum, with its fit, would have half the statistics. The MC side is
  nearly ready: the generated Ξ are already in one histogram per charge, and so are the numerators, one per Λ. Missing: in
  O2Physics the Ξ as two species (`kXi` holds both; the sign is known when a cascade is selected), with their pairs, mass
  spectra and efficiencies; here two associated particles instead of `Xi`, with their purities and maps, and the Ξ of each
  Λ in `feed_down` instead of the one `IONames::kXiParticle`.

**How the inclusive V0 analysis subtracts it (12 December 2026).** The ALICE analysis note on V0s versus multiplicity
in pp at 13.6 TeV (2025, section 6.4, eqs. 6-7; the note the Λ cuts were taken from) subtracts the feed-down from Ξ on
the raw counts, bin by bin in pT:

  Λ_raw,primary(pT_i) = Λ_raw,measured(pT_i) − Σ_j F_ij ∫_{pT_j} dN/dpT(Ξ) dpT,
  F_ij = N_reco(Λ in pT bin i, from a Ξ in pT bin j) / N_gen(Ξ in pT bin j),

with dN/dpT(Ξ) a Levy-Tsallis fit to the measured charged Ξ spectrum, in the same multiplicity classes as the Λ, and
F from the minimum-bias MC (it holds the branching ratio and the acceptance and efficiency of the secondary Λ). The
denominator of F is always the charged Ξ; the Ξ0, not measured, enters through the numerator: "MC Ratio", the nominal
one, fills it with the Λ from charged and neutral Ξ (the generator's Ξ−/Ξ0); "Double Charged Ξ" fills it with the Λ
from charged Ξ only and doubles the result. The difference of the two is the systematic. The same for the anti-Λ, with
the Ξ+.

Here F is made from the histograms of O2Physics #19402: `h2LambdaFromChargedXi` and `h2LambdaFromNeutralXi` (and the
anti-Λ pair), split by mother so that both methods can be formed and without a |y| cut on the mother (see below), over
`h2XiMinusMCGenAssocRecoFeedDown` and `h2XiPlusMCGenAssocRecoFeedDown`. The older `h2LambdaFromXi`, both mothers together
and with that cut, is not read.

One difference from the inclusive case: the Λ from a Ξ does not have the rapidity of its Ξ, so in the correlation it
may fall in another Δy class than the Ξ it is subtracted with. The decay has Q ≈ 66 MeV; in the Ξ rest frame the Λ has
p* ≈ 0.14 GeV/c, so |y_Λ − y_Ξ| ≤ 0.12, less at higher Ξ pT. The inclusive analysis meets the same shift at the |y| < 0.5
edge and has it in F, since F counts generated Ξ and reconstructed Λ each in its own |y| < 0.5. For the Δy classes the
shift only moves Λ across the class edges, in both directions: estimated, not measured, a small part of an already
small feed-down for the |Δy| < 1.0 and 0.5 windows, and a sizeable one for |Δy| < 0.1, whose width is comparable to
the shift.

Measured with a kinematic toy (12 December 2026, `~/alice/claude-sandbox/feeddown-toy/xi_lambda_dy.py`: Levy Ξ
spectrum, isotropic Ξ → Λπ, Ξ uncorrelated with the φ or on its near side): F in pT alone gives the feed-down in every
Δy class to 0.999-1.005 integrated, |Δy| < 0.1 included, within 1-2 % per bin. F needs no Δy. What does matter is the
rapidity of the mother in the numerator: about 4.7 % of the Λ in |y| < 0.5 come from a Ξ with |y| > 0.5, so a
numerator that also requires the mother in |y| < 0.5, as `h2LambdaFromXi` does, against a denominator of generated Ξ in
|y| < 0.5, underestimates the feed-down by about 4 % (0.95-0.99 per bin) in every class. The numerator must cut on the
Λ only, which is what the branch above does.

**Λ and anti-Λ, where they stand (23 November 2026).** Separate species, as in O2Physics.
- Done: masses (`AnalysisConstants.h`), source binning in the MC `global_binning`, Λ in `mc_base_settings_updated`
  (analysis pT 0.8 1.2 1.6 2.0 2.4 3.0 4.2 6.4).
- Anti-Λ was left out of `mc_particles`: every MC production up to November 2026 filed the generated anti-Λ under the
  Λ (`std::abs` on the PDG code in `phiStrangeCorrelation`), so its generated histograms were empty, and the Λ maps
  divided Λ candidates by generated Λ and anti-Λ (about half the true efficiency). The MC trains of 2 December 2026
  (818909/818910) have the fix: the generated Λ and anti-Λ are about equal and sum to the Λ of before. Anti-Λ is back
  in `mc_base_settings_epswin` and in `h2EffMapsUpload.yaml`; the `_updated` blocks, on the older MC, stay without it.
- Purity: a fit-model study per period on `h3LambdaCandidatesMass` / `h3AntiLambdaCandidatesMass` first, then their
  models in the `fitConfig_<dataset>_<production>.json` and the purity keys in `purity_particles`.
- Correlation blocks (`associated_particles`, `corrections.particles`, `yield_ratios` Λ/π, anti-Λ/π, Λ/K0S) once the
  data trains have Λ and anti-Λ switched on in `activeCorrelationTypes`.

**To solve: the competing-mass rejection is off in the trains, for the Λ and for the K0S (23 November 2026).** In
`phiStrangeCorrelator` (`v0-reduced-cand-producer`) the rejection of a K0S among the Λ candidates (|M(ππ) − m_K0S| <
`rejMassLambda`) and of a Λ among the K0S ones sit under `furtherV0Selection`, which is 0 in the data trains of
22 October; the same flag gates the cτ cuts and the K0S Armenteros cut, so switching it on changes the K0S selection
too. With it off, a K0S → π⁺π⁻ whose π⁺ the TPC cannot tell from a proton (|nσ_p| < 4 at high momentum) enters the
Λ's p π⁻ mass with a kinematic lower edge: 1.103 GeV/c² at pT 1 GeV/c, 1.092 at 3.5 (computed over the decay angle),
and 14 % of the reflected K0S fall in 1.08-1.15, under the Λ peak too. The Λ among the K0S, with the proton taken for a
pion, has an upper edge in M(ππ): 0.467 at pT 0.3-0.5, 0.530 at 0.8-1.2, beyond 0.55 above 1.6 GeV/c. In the K0S fits
(2026 HighIRac) no step shows: a falling `ErfStep` at that edge in the 176 cells of pT 0.3-1.6 made the fits worse
(flagged 54 → 173) and moved the purity by 0.977-1.018 (median 0.998), so the reflection is absorbed by the polynomial
at the 2 % level. What each rejection would remove (kinematics, before PID): 5-6 % of the Λ (the K0S rejection, above
1 GeV/c) and 5-6 % of the K0S (the Λ rejection); the MC applies the same cut if its trains run with it. What was tried for the Λ purity (sandbox `sb-evloss`, branch
`lambda-purity-study`, 2026 HighIRac, 396 fits per species; flagged fits, Λ / anti-Λ):
- the K0S models (DSCB, DSCB+Gaussian; Chebychev1-3): 324 / 344, the polynomial cannot follow the step;
- a step `ErfStep` (1 + erf((m − edge)/width), non-negative) summed to Chebychev2: 307 / 302; to Bernstein2/3:
  273 / 283, 132 / 166 without the Bernstein coefficients at 0 (a shape, not a failure; the owner, 23 November);
- the edge per pT cell from the kinematics (± 2 MeV): above 2 GeV/c the background follows the data, step included;
  below about 1.6 GeV/c the edge falls under the Λ peak, where the fit cannot tell it from the signal's tail, so the
  purity there depends on the model. Only removing the reflection (the rejection, or an MC template) settles it.
The study waits for the decision on the next trains: with the rejection on the background changes and the study is
redone; with it off, the step model is what there is. `ErfStep` and the study configurations are on that branch only.

The π needs the fraction of primaries (the pions from weak decays and from the material are not part of the
measurement; the user, 16 October 2026). Nothing provides it today: the framework has no such correction, and
the O2Physics task only selects `isPhysicalPrimary()` at generator level. Same treatment in the structure: an
optional per-particle correction, accepted only for the π, throwing until it is implemented. Where the fraction
comes from (MC, or a fit of the DCA distribution in data) is still to be decided.

### The π: one TOF threshold online, the nσ window's efficiency from data (24 November 2026)

Decided with the owner, after the comparison with the pre-framework analysis (`OldComparison/OLD_VS_NEW_ANALYSIS.md`,
untracked, section 9). O2Physics side done and merged (`36fded884`, 27 November 2026); framework side not started.

**What is counted online.**
- **The producer** (`pion-track-producer` in `phiStrangeCorrelator`) applies the track cuts, requires the TOF from
  `minPtTOFInPID` up (`cfgIsTOFChecked`; 0.5 GeV/c in every train), and applies the K/p rejection (a track
  compatible with K or p in the TPC is rejected unless the TOF is used and excludes it).
- **The correlation task** counts a π inside $|n\sigma_{TPC}| <$ `pidTPCMax`, and inside $|n\sigma_{TOF}| <$
  `pidTOFMax` as well, but only from `minPtTOFInPID` up.

**The history.** The task's window had the threshold in #15469 (March 2026) and lost it in #15770 (April 2026), with
no reason recorded. From then until the change of 24 November it cut nσ_TOF on every track that had a TOF signal, at
any pT, and the K/p rejection did the same. Now the producer writes the column `UseTOFInPID` (pT ≥ the threshold
and a TOF signal), which replaces `HasTOF`. `InNSigmaRegion` and the K/p rejection both read that column, so the
threshold exists in one place and the task keeps no copy of it.

**The option was renamed with its meaning** (25 November 2026): `tofPIDThreshold` became `minPtTOFInPID`. The values
are the same before and after, the rule is not, and the rule changes the K/p rejection as well as the window. So a
train record says which rule a production ran with by the key it holds: `tofPIDThreshold` is the old rule (TOF on
every track that has it), `minPtTOFInPID` the new. Not the presence of `h4PionTPCTOFnSigma` in the file, which comes
from another commit and may reach master separately; not the `package_tag`, which needs dates kept by hand.

**Why the change.** The pre-framework analysis used the TPC alone below 0.5 GeV/c and the TOF above; it fitted the
nσ and had no PID in its efficiency.
- **The mixed sample.** Before the change, between 0.3 and 0.5 GeV/c only the tracks with TOF (4 % to 30 % of the
  tracks, growing with pT) passed the TOF cut, so the efficiency there depended on TOF matching and mismatch.
- **The MC.** Measured on 2024 with the MC of 20 July, the MC reproduces the window's efficiency where there is no
  TOF (MC/data 0.995 at 0.2-0.3 GeV/c). Once the TOF enters it loses 3-5 % more pions than the data at 0.3-0.5 and
  about 10 % more above 0.5 (MC/data about 0.90). The data value is a lower bound, so the MC/data ratio is an upper
  bound.
- **The step.** Between 0.4-0.5 and 0.5-0.6 GeV/c the efficiency ratio new/old falls 9 % (0.760 to 0.694), while the
  data are continuous. The 9 % step of the new π efficiency at 0.5 GeV/c therefore comes from the MC. It accounts
  for about half of the 7.5 % gap in K0S/π.
- **No purity lost.** Below the threshold the TPC separates the pion alone; the `pi_tpc` purity is about 1.

**What O2Physics now provides.**
- **`pion-track-producer`, data and MC alike:** `h4PionTPCTOFnSigma`, a THnSparse of (multiplicity, pT, nσ_TPC,
  nσ_TOF) for the selected tracks with a TOF signal, and `h3PionTPCnSigmaNoTOF`, a TH3 of nσ_TPC for those without.
  The same pair exists for the true primary pions in MC reconstruction (`h4RecMCPionTPCTOFnSigma`,
  `h3RecMCPionTPCnSigmaNoTOF`). They are split by the TOF signal, not by `UseTOFInPID`, so below the threshold the
  tracks with TOF still show what a TOF cut would remove there.
- **The old histograms are the sums of the new ones**, and they are kept until the framework reads the new ones
  (then removed in O2Physics):
  - `h3PionTPCnSigma` = `h3PionTPCnSigmaNoTOF` + the projection of `h4PionTPCTOFnSigma` on (0, 1, 2). The
    projection has no range on the TOF axis, so it includes that axis's under- and overflow.
  - `h3PionTOFnSigma` = the projection on (0, 1, 3), plus the tracks without TOF in its underflow (nσ_TOF = −999,
    `PIDTOF.h`).
  - Above the threshold `h3PionTPCnSigmaNoTOF` is empty.
- **The correlation task: nothing new, a switch.** `pi/h4PiMCReco` is cut in the nσ window only if
  `selectPionInSigRegion` is on, as the pairs are and as every other species is with its own `select<X>InSigRegion`.
  The MC trains (`DataFile/pp/MC/*.train.json`) have it on in the default wagon `phi-strange-correlation`, while
  the strange species have theirs off there, and on in `_TightAssoc`. With it off in the default MC wagon,
  `h4PiMCReco / h3PiMCGen` is the efficiency of tracking, TOF matching and the producer's selection, without the
  window. A separate histogram without the window, filled whatever the switch says, was written and dropped (24
  November 2026): it took the switch's role away from it.
- **The window's efficiency as the MC sees it** needs no wagon: it is the fraction of the producer's `RecMC`
  histograms inside the window, $\varepsilon^{MC}_{win}$ (below the threshold the TPC projection of the 2D plus `NoTOF`, inside
  $|n\sigma_{TPC}| <$ `pidTPCMax`; above it the 2D inside both windows). Those histograms hold exactly the tracks the
  producer writes into `PionTracksMcReco`, the population `h4PiMCReco` counts. So
  $\varepsilon_{MC}\times \varepsilon^{MC}_{win}$ is the windowed efficiency of today, from a production with the switch off.
  Not identical to it: $\varepsilon^{MC}_{win}$ is integrated over y and z_vtx; the producer's pT binning (`binspTPi` of `pion-track-producer`) is its
  own configurable, not the task's `binspTPi`. The multiplicity is the same: the `RecMC` histograms are filled with
  the generated `centFT0M` (McCentFT0Ms) of the collision, as the event selection and the task are
  (`phi_strange_utils::multPercentile` in the producer, 25 November 2026; before it they had the reconstructed one).

**What the framework has to do.** *Done (1 December 2026):* item 3 and the first check of item 5 (the map against
the pairs), online too (*The ε_win design*). *Not started:* items 1, 2 and 4, and the checks that wait for item 1.
1. **Purity of the counted sample** (`data_correction_task`, new `hist_name` keys):
   - below the threshold, the TPC fit over all the tracks: `NoTOF` plus the TPC projection of the 2D, which is what
     `pi_tpc` does today on the old histogram;
   - above the threshold, the 2D: the band $|n\sigma_{TOF}| <$ `pidTOFMax` projected and nσ_TPC fitted over the whole
     range, and the other way round. These are two estimates of one purity, the cross-check that the old TPC/TOF
     average was;
   - counts summed, never purities averaged:
     $$P = \frac{S_{\text{no TOF}} + S_{\text{TOF}}}{N_{\text{no TOF}} + N_{\text{TOF}}}$$
   - `pi_tof` as it is today (TOF over every track) then has no reader.
2. **The window's efficiency from data**, from the same fits:
   $$\varepsilon_{win} = \frac{\pi\ \text{in the window}}{\text{all}\ \pi}$$
   The π correction becomes counts × purity / (ε_MC without the window × ε_win). This does on single tracks what the
   old fit did on the pairs. ε_win has two sources, chosen in the configuration and recorded in the provenance:
   **data** (these fits, the correction) and **MC** ($\varepsilon^{MC}_{win}$ above, the correction of today, kept as the
   fallback and as the comparison: data/MC is the window's systematic). It is legitimate because the window's efficiency is a property of the track (TPC and
   TOF response), not of the pair. It may depend on multiplicity (TOF mismatch grows with occupancy); the
   histograms have the multiplicity axis.
3. **`mc_correction_task`**:
   - the π map from `h4PiMCReco` of a wagon with `selectPionInSigRegion` off;
   - the selection the map was counted with, stamped next to it (the check of item 5);
   - $\varepsilon^{MC}_{win}$, written next to the map as a histogram with real edges, for the fallback and the comparison.
4. **The TOF mismatch.**
   - **The bias.** A π with a wrong TOF time is a true π lost by the window, but a fit of nσ_TOF puts it in the
     background. Unmodelled, it makes ε_win too high.
   - **Up to about 0.6-0.7 GeV/c.** Fitting nσ_TOF inside the TPC π band recognises those pions as π, as long as the
     TPC separates π from K.
   - **Above that.** The mismatch fraction has to come from the MC, where it is known. The `RecMC` histograms
     compare the nσ shapes of data and MC.
   - **What to check first.** Below the threshold, inside the TPC π band of `h4PionTPCTOFnSigma`, check whether the
     tracks with $|n\sigma_{TOF}| > 3$ are flat (mismatch: confirms the change) or peaked (K, e: to reconsider).
5. **Checks** (the rule of section 12: what is counted online and what describes it offline must agree). Designed
   with both review agents before any code (25 November 2026); the first is to be written now, the others wait for
   item 1.
   - **The map against the pairs.** Without it, a map with the window times an ε_win counts the window twice, and
     a map without it and no ε_win not at all, both silently; and an MC of one TOF rule corrects data of the other.
     - **The facts.** One function of `TrainConfig` turns the options into facts, so that their meaning is written
       once:
       - from the correlation device: the window on (`selectPionInSigRegion` and `analysisMode` 2, the rule
         `isAssocValid` applies to `h4PiMCReco` as to the pairs), its scalar `pidTPCMax` and `pidTOFMax`;
       - from `pion-track-producer`: `cfgIsTOFChecked`, and the rule with its threshold (`minPtTOFInPID`, or the
         old rule when the record has `tofPIDThreshold`). The producer's own `pidTPCMax`/`pidTOFMax` are arrays of
         the K/p rejection, not the window.
     - **Both sides call it.** The correlation tasks on their data devices, inside `CheckOnlineMassWindows`, through
       `SameOnAllDevices`; that also requires the threshold to be the same on every data device. `mc_correction_task` on
       the device of its MC input, writing the facts as `TParameter`s next to the π maps of `Corrections.root`, per
       particle (`input_mc_file` may differ per particle).
     - **`mc_correction_task` records, the correlation task decides.** What the map must hold depends on whether ε_win
       is applied, a setting of the correlation block: a key in the mc block would be a second copy of it, and could not
       prove that the `Corrections.root` read came from that run.
     - **The rule.** The producer facts are always equal between MC and data: the map's selection is the pairs'.
       The window facts are equal while no ε_win is applied; after the switch the rule becomes "the map has no
       window, and ε_win's window is the pairs'". The same stamps serve both.
     - **When it fires** (online too, since 1 December: *The ε_win design*). Only when the π efficiency is applied offline (`corrections.particles.Pi.acceptance_efficiency`):
       a map applied online, or generator-level containers, have nothing to compare. A `Corrections.root` without the
       stamps (every one so far) is a `Logger::Warn`, not compared, as `PhiWeightedOnline` is.
     - `Macros/CompareRootFiles.cpp` learns `TParameter<double>`, or the stamps show as NOT COMPARED.
     - Rejected: the stamps as histograms (a per-production scalar, not a number per cell); a configuration key
       checked by each side (two copies of one fact, which an old or foreign `Corrections.root` passes); reading the
       MC record back from the provenance of `Corrections.root` (documentation turned into a contract, and without
       the producer). The strange species keep their mass windows out of it until their maps' window is decided
       (section 12).
   - **The purity against the window: with item 1** (one scalar stamp instead, since 1 December: *The ε_win
     design*). Its per-cell window stamps carry both windows, TPC and TOF (or
     none), and are compared with the window above cell by cell. Not before: a key saying whether `pi_tpc` or
     `pi_tof` fitted TPC or TOF would be left over, and `pi_tpc` (TPC over every track) is not the counted sample
     above the threshold anyway. Until then the existing warning of `PurityWindowsToCompare` stays.
   - **The threshold as a pT edge: with item 1.** It matters where bins are merged before a fit, the purity's and
     ε_win's: a merged bin across the threshold holds both regimes and must stop the run. For the map alone a bin
     across the step is a bin average, not a wrong number.
6. **Online efficiency.** If the π efficiency is ever applied online (`applyEfficiency`), the map uploaded must be
   the one without the window, and ε_win is applied here; the pair weight still factorises.

**The order of the switch.** Planned as framework first, then the switch: `mc_correction_task` reads the π map from the
default wagon and applies no ε_win, which is right only while that wagon has `selectPionInSigRegion` on, and the other
order lowers the π yields by the window's efficiency (about 3 % below 0.5 GeV/c, 8-10 % above). The owner turned the
switch first (30 November 2026), for the MC trains of the efficiency maps that run now, on no data:
1. the default MC wagon (`CorrelationEff`, pp and pp_ref) has `selectPionInSigRegion` = 0; `_TightAssoc` stays on,
   and its π is counted as before (it differs from the default only in the windows of the strange species).
   `h4PiMCReco` there divided by the default's is the MC window counted on the pairs' own selection, a closure of
   $\varepsilon^{MC}_{win}$;
2. offline the other order no longer fails silently: the check of item 5 (`CheckPionMapSelection`) stops a run that
   applies a map without the window to pairs counted in it while no ε_win is applied;
3. online nothing checks it (item 5, "when it fires"). With ε_win applied here (*ε_win and the data trains* below)
   the online π map is the one without the window, and what has to be guaranteed is that ε_win (from data, or
   $\varepsilon^{MC}_{win}$ as the fallback) is applied to every π corrected online; a map with the window, from `_TightAssoc`
   (which needs a π map read from another subwagon than the other particles', `mc_base_path` being one per
   `mc_correction_task` block), is the alternative only for an online correction with no ε_win here (no longer an
   alternative now: *The ε_win design* below);
4. the data wagons keep the switch on: the pairs are counted in the window, only the efficiency changes.

**ε_win and the data trains** (30 November 2026, decided with the owner). *Done on 2 December:* the maps per
interaction-rate class uploaded by run range, `perPeriodEfficiency` tested locally (two runs of LHC26ac and LHC26ad:
the map changes at the run change, and the output of the two runs is the sum of the two single-run outputs), one
`Correlation` wagon for every period, and the medium trains launched on every 2026 period at once (not one HighIR
medium as planned below). ε_win from data is not started; $\varepsilon^{MC}_{win}$ is the correction meanwhile. The data wagon `Correlation` holds
three subwagons that run together: the default (offline, section 13, *Where the two sides touch*), `OnlineEfficiency`
and `OnlineEfficiencyNoPhi`. A Hyperloop rule fixes the trains (the owner): a train on a long dataset is requested
only after that train has run on a medium one, per train. The medium datasets are one per period, the long one holds
every period: one medium run (2026 HighIR) and one long run, whose output is downloaded per run and summed per period
(`downloadHYOutput.py --per-run`, the `sum` entries of a batch file; `TrainConfig` checks that the parts share no
events). Two things follow.

- **One configuration for every period, so the online maps are chosen per run.** With `perPeriodEfficiency` 0 the
  task reads one map (`ccdb->get<TH1>(path)`, the newest object valid when the job runs) and would apply the HighIR map
  to every period. The online subwagons need `perPeriodEfficiency` 1 and, in one `ccdbEfficiencyPath`, a map per
  interaction-rate class (the maps are per class, not per period: a period alone has too little MC statistics)
  uploaded with the validity of its run range (`uploadToCCDB.py`, `validity:` a run range), which the task picks with
  `getForRun`. 2026: HighIR over LHC26ac, LowIR over one range from the first run of LHC26ad to the last of LHC26ai.
  LHC26ah falls inside it and is not in the long dataset (another experimental setup, the owner): a train on it with
  this path and `perPeriodEfficiency` would get the LowIR map with no warning. The choice per run is point 6 part B
  of the local test plan, not run yet (it needs an AO2D with runs of two periods): to be run locally before the long
  train.
- **ε_win offline, per period** (the owner). ε_win depends on what differs between periods, TOF mismatch and
  occupancy, high against low interaction rate: one medium period cannot stand for all of them. Each period's ε_win
  comes from `pion-track-producer`'s `h4PionTPCTOFnSigma` and `h3PionTPCnSigmaNoTOF` in the long output summed for
  that period, and is applied here (item 6): no pass on the data before the long train, and no question of how
  representative a subset of runs is. The online π map is then the one without the window (the default MC wagon,
  `selectPionInSigRegion` 0), or the window would be counted twice; until ε_win from data exists, $\varepsilon^{MC}_{win}$ is
  the fallback and gives the correction of today. What is missing is a check that ε_win is applied at all to a π
  corrected online: item 5 covers only a map applied here, and an online map without the window corrected by no
  ε_win is the silent 3-10 % again (designed in *The ε_win design* below).
- **Later, if the periods' ε_win agree** within their errors, one ε_win for all could go online (inside the map) or
  be applied online some other way; to be thought out then.

What comes with ε_win applied here:
- **Its error is propagated exactly.** Online no error of a map is propagated (only `Sumw2`, the statistical
  √Σw²), and ε_win is not in the map anyway: its error belongs to the uncertainty of the corrections (item 3 of
  *Where the two sides touch*), fully correlated over the entries of a cell. ε_win has no y axis, so it scales every
  π of a (mult, pT) cell alike and the yield of that cell as 1/ε_win:
  $\delta Y/Y = \delta\varepsilon_{win}/\varepsilon_{win}$, correlated across the Δφ/Δy bins of the cell. Its
  statistical part should be well below 1 % (millions of π per pT bin); the fit's systematic (TOF mismatch, item 4)
  dominates.
- **Per analysis cell, not per candidate.** Applied here ε_win is a cell average in (mult, pT); inside a map it would
  be applied per candidate at its own (mult, pT). Neither has a y dependence: the producer's histograms have no y
  axis (a y axis would be an O2Physics change).
- **The maps in CCDB.** No upload while a train reading that path runs: each job reads the newest object at its own
  start, so an upload in the middle mixes two maps in one output. And the output does not say which object it read:
  the record gives the path, the object is the last one uploaded before the train ran, identified in CCDB by the
  metadata `uploadToCCDB.py` writes (`contentHash`, `uploadId`). Tying the two for good would need the task to write
  the `contentHash` of the map it read into its output (an O2Physics change, not planned).

Considered and dropped on the same day: ε_win from data inside the online map, measured on a medium run and uploaded
before the long one (one period's ε_win for all of them); and splitting the wagon into an offline and an online one
(with the medium runs per train it saves no run, and renames the output directories of the online subwagons).

**The ε_win design** (1 December 2026, put to both review agents with a neutral brief and decided with the owner).
*Done:* the MC side, steps 1-4 (`4e29260`, `5d6a6a7`, `ba16dfd`). *Done (8 December):* ε_win from data in
`data_correction_task` (`pion_window`, *How data_correction_task measures it* below) and the correlation side
(`"source": "data"`). It replaces, where they differ, item 5's *When it fires* and *The purity against the window*, and
item 3 of *The order of the switch*.

- **Where ε_win comes from.**
  - **Data: `data_correction_task`**, from the same fits as the π purity (item 1), written into `Purity.root` under
    `{binning_name}` as a histogram with real edges next to the purity. Not a new task (it would redo the same fits),
    not the correlation task (every consumer of a period would repeat them, and RooFit would enter it).
  - **MC: `mc_correction_task`**, $\varepsilon^{MC}_{win}$ counted on the producer's `RecMC` histograms (item 3 above: `NoTOF` plus the
    2D, inside the window), written next to the π map so that both come from one MC production. A count, no fit:
    the MC knows which tracks are π. Its error is binomial (`"B"`), the numerator being a subset of the denominator.
- **Where it is applied: on the spectrum, cell by cell, as the purity** (`h1Spectrum->Divide`, next to the
  `Multiply` by the purity in `CorrelationTaskBase`), so that $\delta\varepsilon_{win}/\varepsilon_{win}$ enters the
  bin. Not in `Correction()` with the efficiency: it reads the bin content only, and the error would be
  lost. In the base class, because the WPDG closures need $\varepsilon^{MC}_{win}$ too.
- **The configuration.** One key in `corrections.particles.Pi` choosing the source, `"data"` or `"mc"`, accepted for Pi
  only, recorded in the provenance. Written (1 December, with the owner) as `"window_efficiency": {"source": "mc",
  "mult": "binned"}`: `mult` because mc_correction_task writes $\varepsilon^{MC}_{win}$ per class and for the union, and the choice changes
  a number; `"data"` is accepted as a value and refused until data_correction_task writes ε_win. It counts as a correction in the "no correction"
  test and not as an efficiency, or every π corrected online would read as corrected twice. A block whose π is
  corrected online (today `"corrections": null`) gets a `corrections` block holding that key alone.
- **The window $\varepsilon^{MC}_{win}$ is counted in: an explicit key in the `mc` block**, written as a stamp next to
  $\varepsilon^{MC}_{win}$ and compared by the correlation task with the pairs' window. Not the MC wagon's `pidTPCMax` /
  `pidTOFMax`: with `selectPionInSigRegion` 0 those options act on nothing, and nobody has a reason to keep an inert
  option aligned with the data. Not the "configuration key checked by each side" rejected in item 5: one side writes
  it, stamped, and the other compares the stamp.
- **The window of the purity and of ε_win from data: one scalar stamp, `PionSelection`**, which `data_correction_task`
  takes from the train record of its input (one function of `TrainConfig`, item 5) and the correlation task compares
  with its pairs'. Not per-cell windows copied into `fitConfig`: the π window is one number per production, and a wrong
  `integration_range` would integrate in the wrong window with no error. `PionSelection` is split in two, the producer's
  facts (TOF rule, threshold, `cfgIsTOFChecked`) and the window.
- **The rule: the window is corrected exactly once.** It replaces `CheckPionMapSelection`. When the pairs are counted
  in the window, exactly one of {the π map has the window, ε_win is applied} holds, and ε_win's window is the pairs';
  when they are not, neither holds. The π map is the offline one (its stamp) or the online one (no window, guaranteed
  at upload, below; the maps uploaded before by their CCDB root). So:
  - a π corrected online with pairs in the window and no ε_win stops the run, `"corrections": null` included: the
    check lives in `CheckOnlineCorrections`, which knows which particles are corrected online;
  - the pairs' selection is read whenever reconstructed π are analysed, not only when the efficiency is applied here;
  - a `Corrections.root` without the stamps (every one so far, made with the window) stops the run when ε_win is
    applied; without ε_win it stays the `Logger::Warn` of item 5.
- **The online π map has no window, guaranteed by `uploadToCCDB.py`**, which refuses a π map stamped with the window:
  the record of a data train gives the path, not what the map holds, so the upload is the only place where this can
  be stopped. The `_TightAssoc` map online (item 3 of *The order of the switch*) is therefore no longer an
  alternative now, but one of the ways ε_win could later go online (with *Later, if the periods' ε_win agree*). Any
  such way must leave a trace in the train record (an option of the task), and the uploader's refusal and the rule
  above change together, in one commit.
  - **The maps uploaded before** (found while writing it, 1 December, decided with the owner). Every map in the CCDB so
    far was counted with the window, and the data trains read them online: taken alone, the rule above would stop
    every online block of every production, whose numbers are right (the map corrects the window), with no way to
    restart them (ε_win on top corrects it twice). The CCDB path is the fact: every map so far is under
    `Users/s/scannito/Efficiencies/` (`uploadToCCDB.C` and the first `uploadToCCDB.py`, more than twenty paths), all
    counted in |nσ_TPC| < 3, |nσ_TOF| < 3 (every record, 456 of them). Three ways: under that root the online π map
    holds that window, compared with the pairs'; under `Users/s/scannito/EffMaps/` (the owner's choice), where only
    `uploadToCCDB.py` writes, it is without the window, the script refusing any target elsewhere as well as a π map
    with the window or without the stamp (`PionSelection` in the π's `h2EffMap` file, written by `mc_correction_task`);
    any other path stops the run, as not known. Roots and not lists of paths: a path missing from a list would be read
    as what it is not. The producer's TOF rule of the online map cannot be compared with the pairs' (a warning).
    Rejected: a key in the correlation block saying what the online map holds (an assertion nothing checks); the task
    writing the CCDB metadata of the map it read into its output (the only real link between a train and a map, an
    O2Physics change, possible later). Left: an upload by hand under the new root (`uploadToCCDB.C`, which would have
    put maps without the window under the old root, was deleted after the script's first real upload, 2 December).
- **The period of `Purity.root`: a stamp of the production's identity** (from the train record of its input),
  compared by the correlation task with its own input's. ε_win is per period, and nothing says today that
  `Purity.root` is the period's; the purity has the same hole, and this closes both.
- **What the numbers rest on.**
  - **TPC and TOF independent** (the owner): combining the fits of the 2D into one ε_win above the threshold assumes
    it, and the note of the code says so.
  - **The error of ε_win from the fit's covariance**: $S_{in}$ and $S_{all}$ come from one fit and are not
    independent.
  - **Edges.** The window must fall on nσ bin edges (100 bins over ±10, steps of 0.2: 3.0 does, 2.5 does not), counted
    with `IntegralAndErrorWholeBins`, which throws; the TOF threshold on a pT edge where bins are merged (item 5).
  - **The rule per track** ("uses the TOF in the PID", `cfgIsTOFChecked` included) in one helper, the same for data
    and MC.
  - **The overflow of the nσ axes (±10).** A TOF mismatch beyond ±10 falls in the overflow, which a fit on data does
    not see and an MC count does: ε_win from data too high, and the data/MC ratio biased. Decided (the owner,
    3 December 2026): the denominator is the axis's range, its under- and overflow out, in data as in MC
    (`PionWindowInputs::DenominatorBins`); in MC the TOF overflow is cut only where the TOF is in the PID. On LowIRae
    $\varepsilon^{MC}_{win}$ moved by +0.8 % (+1.9 % in 70-100 %).
- **`pi_tof` as it is today** (TOF over every track) goes, as item 1 says.
- **How data_correction_task measures it: `pion_window`** (5 December 2026). The selection (window, TOF rule) is the
  pairs', the same on every `phi-strange-correlation` device of the input's train record, and must have the TOF required
  and in the PID from one threshold (`minPtTOFInPID`): those are the two samples the fits describe. Three purities are
  fitted from the producer's `h4PionTPCTOFnSigma` and `h3PionTPCnSigmaNoTOF`, each at every pT bin, so that one
  fitConfig section holds for all of them: `pi_tpc` (nσ_TPC of every pion), `pi_tof_in_tpc` (nσ_TOF of those with TOF in
  the TPC window), `pi_tpc_in_tof` (nσ_TPC of those in the TOF window). Each must fit the producer's whole nσ axis, checked
  in Init, and is integrated in the pairs' window, read from the train. What is written is the π as counted, bin
  by bin on its side of the threshold: purity `pi` next to the others, ε_win where `mc_correction_task` writes
  $\varepsilon^{MC}_{win}$ and under its names, and the selection as the `PionSelection` stamp; no window edges for `pi`
  (the window is 2D above the threshold, and the stamp records it) and no CCDB map for the three fits. Required in every
  purity block, `null` for none. `data_correction_base_settings_epswin` copies the strange entries of its parent, an
  array being replaced whole: transitional, until `pi_tof` goes and `pion_window` moves into the parent.

**Still outside: the K/p rejection.** It acts before every histogram of the producer, the new ones included, so
nothing measures it. At 2-3 GeV/c the data lose about 25 % more than the MC predicts, where the bands merge. It
needs histograms filled before the rejection (or the rejection off in a test wagon).

### Multiplicity: generated in MC, reconstructed in data (25 November 2026)

Noted with the owner as possible work, nothing decided.

**What is used now.**
- **In MC**, every histogram with a multiplicity axis uses the generated FT0M percentile of the collision
  (`McCentFT0Ms`): in the event selection, in the efficiencies of `phiStrangeCorrelation`, and since 25 November in
  the pion producer's `RecMC` histograms. The producer reads it through `phi_strange_utils::multPercentile`, written
  once in `phiStrangeCorrelator.cxx`.
- **In data**, the classes are in the reconstructed `centFT0M`.
- **Why both sides of an efficiency use the generated one.** A reconstructed collision in MC has its own `centFT0M`
  too. Binning the reconstructed side in it and the generated side in the generated one would put the migration
  between classes inside the efficiency, which would then need unfolding to go back to the generated multiplicity.
  With the generated one on both sides, the efficiency is a clean ratio.
- **What is left open.** Applying it to data classes in reconstructed multiplicity assumes that the migration is
  negligible.

**What could be done.**
1. **Measure the migration of events.** A 2D of reconstructed against generated `centFT0M` per collision, in
   `EventSelectionProducer::processMCReco`, is the response matrix of the events:
   - its diagonal fraction per class says how large the migration is. The narrow classes (0-1 %, 1-5 %) are where it
     is largest in proportion;
   - it corrects what is counted per event: events per class, normalisation, φ triggers per class, event loss.
2. **The response for particles, if efficiencies are ever unfolded.** An efficiency counts particles, and an event
   weighs as many particles (or pairs) as it carries, which correlates with its multiplicity. So the migration of
   particles is not that of events, and the per-event 2D does not unfold an efficiency. That needs the reconstructed
   multiplicity as an axis next to the generated one in the particle histograms (`h4<X>MCReco`, for instance).
3. **Reweighting.** Both responses depend on the MC's multiplicity distribution. If it differs from the data's, the
   response has to be reweighted to the data before it is used.

### Decisions still open

1. ~~Zero efficiency~~ — decided online: the candidate is discarded and counted per particle (merged with #18958).
   Here `on_invalid_correction_bin` decides, `warn` in the base settings (`DESIGN_HISTORY.md`, *An invalid
   correction bin warns by default*, 29 October 2026). Open: the reader of the online counters here.
2. ~~Where the per-particle corrections live~~ — decided on 16 October: a block of their own (see *JSON*
   above).
3. ~~How the framework learns the train configuration~~ — idea 1, in use since 12 November (section 12).
4. Shifted maps: separate wagons with a configurable, or shifted histograms in the same pass (three times the
   CPU against two or three times the memory of the THnSparse).

---

## 14. What to adopt when the standard moves to C++23

The standard comes from ROOT (`ROOT_CXX_STANDARD`, section 11), so this waits for ROOT and O2. Written on 29 October
2026, when `BinningUtils::BinIndices` (`std::views::iota`) brought in the first view: the views below were looked
at for C++20 and left out, because what would remove real code here arrives only with C++23. Each is a new template
for Cling to accept; check the interpreted mode (if it runs by then) before the first use.

- **`std::views::enumerate`** — the `pIdx` and `yIdx` loops (`for (size_t pIdx = 0; pIdx < assocParticles.size();
  ++pIdx)` and then `assocParticles[pIdx]`: 10 over the particles and 6 over the |Δy| windows, in
  `CorrelationTaskBase` and `CorrelationTask`) become
  `for (auto [pIdx, config] : std::views::enumerate(assocParticles))`: the index named once, the element without a
  subscript. The same reason as `BinIndices`.
- **`std::views::zip`** — containers kept parallel to `assocParticles` (`loadedDataCollection`,
  `projectionFiles`, `h1MultTrends`, ...) walked together without an index. Only a palliative: the fix those
  need is one struct per particle (the `invalid-bin-policy` reviews, 28 October), after which zip has nothing to do.
- **`std::views::join_with` / `std::ranges::to`** — the ", " joins written by hand (`JsonConfigHelpers.h`, twice:
  the enum and the known-keys messages; `DynamicRooFitter::FindVar`'s fallbacks; `WorkflowManager`) become
  `names | std::views::join_with(", "sv) | std::ranges::to<std::string>()`. Until then one `Join` helper in a single
  place is the C++20 answer, and needs no view: `Logger::Join`, which those messages use since.
- **`std::views::split` + `std::string_view` from a range** — `DynamicRooFitter`'s `std::getline` over `'+'` and
  `'*'` (the pdf expression). In C++20 the pieces of `split` are awkward to turn into strings, so `getline` stays.

Considered and not worth it even then: `views::reverse` for `SpectrumExtrapolator`'s two backward loops (kept as
YieldMean wrote them, the reference they are compared against), `views::keys`/`views::filter` for the few map walks
and `continue`-filtered loops (a line saved, a reader's step added).

## 15. Plots: what is left open

The plotting layer was done on branch `plots`, 3-4 November 2026 (`DESIGN_HISTORY.md`, *Plots: deterministic
components, composed*), and brought to main piece by piece between 2 and 15 December 2026; `PLOTS.md` explains every
part and how to use it.

- **The mass-fit canvases stay in the tasks** (`PhiFitTask`, `DataCorrectionTask`), drawn from the model as it was
  fitted (section 1, *What stays as it is*).
- **The summaries keep their own look** (`PlotSummaries::Detail::DrawSummary`, the one they always had) rather than
  the designs of `PlotDesigns`, and the efficiency maps keep their titles ("Acceptance x Efficiency" at the analysis
  binning, "Efficiency" at the source binning). Left as they are by the owner, 4 November, for the moment.
- **The local model is at its limit.** qwen2.5-coder:7b, measured again on 15 December on the 2026 _epswin files
  (`PLOTS.md` section 12, *Measured*): right on the plain requests, wrong on the choice among things that exist
  (another purity key drawn, pions drawn for protons) and on the layouts other than overlay and ratio. The owner's
  view (4 November): a larger model rather than more tuning of the prompt for this one. Not measured yet: a larger
  model, and llama-server.
- **The pT intervals of a purity key's fits are not in the catalog**: `list` gives those of the phi fits (from the
  file's stamps) but a purity file stamps only the multiplicity, so the cells of a purity `fit_grid` are written as
  the fits' binning has them, and a wrong one stops as not in the file.
- **Not in the specification**: `Table` (`render --table` gives the values instead), a band (`Panel::band`) outside
  `with_reference`, and the words of a key by value (a specification gives them by position). A request for them is
  a C++ composition.
- **What was applied to the spectra is recorded for the purity only** (`{species}/Applied/purity`, 15 December;
  `PLOTS.md` section 6), and compared by the plots, every fact by key: a difference is warned, in a plot and in a ratio
  or a sum, never stopped, since a ratio of spectra with and without a correction is how it is measured. The window
  efficiency, the primary fraction and the efficiency (offline or online) are applied in the same place
  (`CorrelationTaskBase::GenerateSpectraAndTrends`) and can be recorded there, one fact each, when a comparison needs
  them; the reader does not change. Reading the configuration in the provenance as a check was tried and taken out the
  same day: it holds only the keys the JSON wrote, and it would make documentation a check. A specification whose
  series must never mix says so (`same_applied`, `PlotSeries::RequireSameApplied`), and then a difference stops:
  `OldComparison`, where a mix reads the purity's 4 % as a difference between the procedures, as `show.C` stopped it.
- **Files written before the records of what they hold** (`particles`, `purity_keys`, `species_ratios`,
  `deltaY_limits`) are refused by `list` and `summaries`, with the task to re-run; nothing reads their names back.

---

# Part II. Opinions (Claude), not decisions

Written on 15 October 2026 by Claude, at the owner's request, as a second voice next to Part I.
These are **opinions, not decisions**: nothing here is agreed, planned or started. Where an item overlaps an
entry of Part I, the entry is named; Part I stays the place for what has been decided. Numbers in this part
(2.4, 3.6) are its own sections, II.2.4 and II.3.6.

**What the opinions rest on.** I know well the fitter (`DynamicRooFitter`), the purity step (`DataCorrectionTask`),
the configuration layer (`JsonConfigHelpers`, the config managers, the global configs), the logger and the
binning checks; I studied them closely during the RooFit research (`RooFitKnowledge/`). I know
`CorrelationTaskBase`, `SpectrumExtrapolator`, `MCCorrectionTask` and `ComparisonTask` (retired since) much less: on
those, the remarks below are about structure, not about what the code computes.

**What I would not do: rewrite it.** The framework works and reproduces its results bit for bit (the purity
step reproduces the archived files exactly, `RooFitKnowledge/11-...`). Everything below can be introduced
piece by piece, and several items are already in Part I.

---

## II.1 What I would keep as it is

- **Binnings are read from the input files, never trusted from the configuration**, and a mismatch stops the
  run (`CLAUDE.md`, *The rule the whole framework is built on*). This is the best decision in the framework.
- **Checks throw, provenance never throws**, and the warnings come back in the end-of-run summary.
- **A configuration that drives the run**, with no physics parameters scattered in the code.
- **Objects that cannot be half-built.** `PurityFit` derives `mappedSourceBins` in its constructor, and
  `MapToSourceBins` throws there, before any fit has run. That is the right style: invariants guaranteed by
  construction rather than checked later.
- **The task factory in `WorkflowManager`** (a map from name to constructor): simple and sufficient.

---

## II.2 The framework as a whole, by impact

### II.2.1 Address results by interval, not by index

Results live in many `TH1` named `..._multBin3`, and a large part of the checks (binning stamps,
`RequireSameAxis`, `VerifyTriggerAxes`) exist to close the hole "index 3 here is not index 3 there". One
multidimensional container per quantity, with real axes (multiplicity x pT x ...), makes consistency
structural instead of checked by hand. It is section 4 carried all the way. Highest value in
the long run, and the most invasive: best done when `CorrelationTaskBase` is reorganised.

### II.2.2 A pipeline of stages with artefacts and manifests

Each stage (projections, purity, phi fits, correlations, extrapolation, delivery) reads declared inputs and
writes its outputs together with a manifest: hash of the resolved configuration, hashes of the inputs, the
O2Physics train configuration. Only what changed is rerun. This replaces the reasoning about whether the
projection cache is usable (section 8) and gives the traceability that is missing on the
online side (section 12). A small hand-written DAG is enough; no workflow engine is needed.

### II.2.3 An explicit contract with O2Physics

One place that declares the histogram paths read from `AnalysisResults`, and the keys of the train's
`configuration.json` that must agree with the offline choices (mass windows and PID cuts against
`integration_range`; the cuts that must agree between data and MC inputs). The two problems found on
15 October — directories renamed in O2Physics, and online windows that agree with `fitConfig.json` only
because they were set by hand (the task defaults differ) — would become clear errors. Details and the two
possible routes in section 12. Note that the association between an `AnalysisResults` file
and its train already exists: `HYConfigs/Trains/*.yaml` maps each `train_id` to its `output_name`. If the
download step can fetch the train's configuration as well (checked since: it can, see Part I
section 12), the association problem is solved.

### II.2.4 The fit as a function that returns a record

Input: the histogram and the model specification. Output: a persistent record with values, covariance,
status, EDM, covQual, NLL, quality flags and provenance. Plots are made from the records, not from a fitter
object kept alive. The coupling "`DoFit()` before `ExtractYieldsAndPurity()`, and keep the object alive for
`DrawFit`" (section 3) disappears. The robust procedure (offset, refit, a few random starts
in the cells at risk, `IntegrateBins`; `RooFitKnowledge/00-summary.md`) lives in one place, and the quality
of every cell becomes data instead of a line lost in the log. The HS3 provenance record prototyped in
`RooFitKnowledge/02-json-hs3.md` section 10 is a ready-made format for such a record.

### II.2.5 Compiled mode only

Running under Cling imposed a whole class of constraints: `std::format` limited to what Cling accepts,
exceptions that cannot be caught in some modules, headers that are only checked when something loads them (the first
two were ROOT 6.36's and went with 6.40, `CLAUDE.md`, *Cling constraints*). I would keep ROOT as a library inside a
compiled executable, and keep macros for quick
plots only. The cost is losing the interactive loop, which the incremental CMake build mostly replaces.

### II.2.6 Tests with a known truth

I found no test suite (only `Macros/TestProjections.C`). I would add closure tests on toys and MC
(`RooFitKnowledge/12-purity-bias-toys.md` is effectively a prototype), numerical regression tests against a
reference (as the bit-for-bit reproduction of the archived purities), unit tests for the binning utilities,
and a CI job that runs them.

### II.2.7 A configuration validated by a schema

A JSON schema instead of key-by-key checks in the code; the fully resolved configuration (with `inherits`
expanded) written to every output; per-bin overrides keyed by interval rather than by bin index (today the
K0S overrides `mult*_pt4`/`mult*_pt5` hit different pT ranges in the analysis and in the source binning,
`RooFitKnowledge/09-...` section 1.1); physics choices kept apart from plumbing.

### II.2.8 Systematics as first-class citizens

Variations declared in the configuration and run as separate processes (RooFit does not survive threads,
`RooFitKnowledge/06-...` and `10-...`), producing the same records and manifests as the nominal run.

---

## II.3 Tasks, classes and structs

**How it is today.** Every task implements `IAnalysisTask` (`Init(json, settings)` → `Run()` → `Terminate()`)
and does everything itself: reads its JSON, opens and closes files, computes and often draws.
`CorrelationTaskBase` (1312 lines) is specialised by two subclasses through virtual hooks (`GetTriggerSignal`,
`TriggerAxes`, `GetPurityHist` whose default returns `nullptr`). The config managers derive from
`BaseConfigManager` and resolve defaults and overrides on every call. `AnalysisDataStructures.h` mixes three
roles: configurations (`FitConfig`, `ExtrapConfig`), loaded data (`LoadedMC`, `LoadedPurity`) and results
(`ExtrapolationResult`). There are purely static classes (`EfficiencyCalculator`). Plotting is `CanvasManager`
(981 lines), called from inside the tasks.

### II.3.1 Three layers

- **Configuration**: the JSON is read and validated once at start-up and becomes typed, immutable structs.
  Tasks never see a `rapidjson::Value`; they receive a `PurityConfig` already checked.
- **Computation**: pure functions in namespaces, input → result, no files, no global state, no plots. Purity,
  efficiency, correlation and extrapolation become testable with hand-built histograms.
- **Orchestration and I/O**: thin tasks that load inputs, call the computation and write outputs.

### II.3.2 Tasks that declare their inputs and outputs

Instead of the `Init`/`Run`/`Terminate` lifecycle, each task declares what it reads and what it produces and
has a single `Execute`. This is what the pipeline of 2.2 needs, and it makes explicit the dependencies between
tasks that today live in file names and in the order of the configuration.

### II.3.3 Composition instead of inheritance for the correlations

The virtual hooks of `CorrelationTaskBase` are strategies: where the trigger signal comes from, where the
purity comes from, which trigger axes apply. As small components (`TriggerSource`, `PuritySource`) passed to a
single correlation task, `CorrelationTask` and `CorrelationWPDGTask` become two configurations of one task, and
a default such as "purity = `nullptr`" becomes a visible choice instead of a method that was not overridden.
Compatible with the split of section 1 (containers → spectra, spectra → results): the split
cuts the task by stage, this cuts it by source; both can be done.

### II.3.4 Data structures by role

Configuration types next to their parser, loaded data next to their loader, results next to their
computation, each in the namespace of its domain (`Fit::Config`, `Fit::Result`, `Purity::Input`, ...), instead
of one global header. This answers the question left open about `AnalysisDataStructures.h` (whether a common
header of structs, outside any namespace, is good practice): I would not keep it.

### II.3.5 Config managers as functions that return values

`ParseFitConfig(json) → FitConfigTable`, resolving defaults and overrides once, with cells keyed by interval.
No `BaseConfigManager` hierarchy, no questions to the configuration on every cell. Purely static classes become
namespaces (already in Part I).

### II.3.6 Fitting separated from drawing

`Fit(hist, config) → FitRecord` (2.4) and a plotting module that draws from the record, rebuilding the model
from the stored parameters. `CanvasManager` becomes a plotting stage that reads outputs, instead of being called
from inside the tasks.

### II.3.7 Explicit ownership

No raw `TFile*` (there is one in `ParticleTask`): a writer object that closes its file when it goes out of
scope. `TH1::AddDirectory(false)` set once at start-up, so that no object lands in `gDirectory` by accident —
the same mechanism behind the xRooFit bug found on 15 October (`RooFitKnowledge/11-...`: `xRooFit::minimize`
caches fits in `gDirectory`, which inside `DataCorrectionTask` is the output file).

---

## II.4 Suggested order, if any of this is taken up

1. **3.1 and 3.5** (typed configuration, pure computation): they make the rest testable.
2. **2.4 / 3.6** (fit record, drawing apart): it fits the revision of `DoFit` that the RooFit research calls
   for anyway.
3. **2.3** (contract with O2Physics): small and isolated, and it closes real holes.
4. **3.3 and 2.1** (correlations by composition, results by interval): when `CorrelationTaskBase` is opened.
5. **2.2, 2.6, 2.7** (pipeline, tests, schema): they grow with the above.

---

## II.5 Five days later (20 October 2026)

Still opinions, not decisions. What moved since these notes were written, and what I would now say
differently.

**Drawing apart from computing (3.6, 2.4), made concrete.** There are two kinds of plot, and they leave the
tasks at different times:

- **Summaries**, derivable from what the files hold: spectra overlaid per multiplicity, trends, ratios,
  extrapolated over measured. They need no state of the run, so they can leave the tasks now. Made inside the
  run they cost a full chain run to restyle, scatter the style over four tasks, fill the files (about 70
  canvases in a spectra file), and couple the tasks internally (a summary canvas created in one place and
  found by name in another).
- **Diagnostics** that need state existing only during the run: a mass fit of one cell with its model curve,
  the purity fits, the fit of an extrapolation. They stay in the tasks, optional (`do_more_qa` exists), until
  2.4 gives the fit a persistent record; then they too are drawn from files, and the tasks stop drawing.

The plotting stage of 3.6 is no longer an idea: `phiplot` (branch `plot-on-demand`, `PLOTTING.md`) reads
`PhiAssocSpectra` by meaning, resolves intervals through the stamps and refuses divisions between series
that disagree. The path I would take:

1. An inventory of the canvases of every task, each marked diagnostic or summary. No code.
2. The catalog of `phiplot` extended to the other files (corrections, purities, phi fits), and a set of
   standard specifications that remakes in one command the summaries the tasks make today, so that nobody
   loses the canvases they open in a TBrowser.
3. The summaries removed from the tasks one family at a time, the data checked identical each time; after
   `phiplot` is on main, not before.
4. The diagnostics made optional and, where an object can be saved instead of a canvas (the `TF1` of an
   extrapolation fit, the parameters of a fit), saved as data.

**What else moved:**

- **2.1 (by interval, not by index).** The names are still indices, but they are built in one place now
  (`IONames`, on main), so the day they become intervals one file changes; and `phiplot` already reads
  by interval, through the stamp, never through the index.
- **2.7 (configuration by schema).** The plot specification is a working prototype of the pattern: one table
  of keys (type, required, allowed values, the kinds a key belongs to) from which both the checks and the
  JSON schema are built. The task blocks could follow it.
- **2.6 (tests).** The exact before/after comparisons of every output, and the ten requests the model front end
  of `phiplot` is measured on, are regression tests in all but name: still run by hand, with no CI.
- **2.5 (compiled mode only).** It is the practice: in this environment the interpreted mode does not start
  (`CLAUDE.md`), and `phiplot` is compiled only.
- **Names shared by every file** (the binning stamps, the provenance directory) are now `RootIO`'s, and the
  provenance functions find their directory themselves: a small step towards the explicit layout 2.2 and 3.2
  would need.

**The order of section 4, revised.** The summaries leaving the tasks (steps 1-3 above) go up, next to 2.4 /
3.6 and not after: the tool exists, and what remains is the inventory and the catalog. The rest of the order
stands.

---

## II.6 Where each opinion stands (2 December 2026)

Checked against the code of main (`22c1b35`) and the branch `plots`. *Taken*: done as proposed or in substance;
*in part*: the part named is done; *decided otherwise*: the owner chose differently, with the reason where it is written;
*open*: nothing done.

| Item | State |
|---|---|
| 1 What to keep | Kept. The raw `TFile*` in `ParticleTask` (3.7) is gone. |
| 2.1 By interval, not by index | *In part.* Names and per-cell overrides by interval since 23 October (section 4). One multidimensional container per quantity: open. |
| 2.2 Pipeline with manifests | *In part.* Every output carries its provenance (the merged block, commit, fingerprint), the inputs their train records (`TrainConfig`), and each block records the files it opens (`OpenRecord`). Hashes of the inputs and rerunning only what changed: open; the modes stay separate runs on purpose (section 10, *A result does not record which maps and purities it was made with*). |
| 2.3 Contract with O2Physics | *Taken*, as idea 1 of section 12: the train records, with the online corrections, mass windows and pion selection checked. The histogram paths are still per configuration block, not in one place. |
| 2.4 The fit as a record | *In part.* `FitQualityRecorder` writes status, covQual, EDM, NLL, the parameters at a limit and the flags, per fit. The parameters and the covariance are not stored, so a fit cannot be redrawn from its record: open. |
| 2.5 Compiled mode only | *Taken in practice*: the interpreted mode does not start in this environment (`CLAUDE.md`); to be checked again with ROOT 6.40. |
| 2.6 Tests with a known truth | *In part.* Before/after comparisons of every output for each change (`CompareRootFiles`, the canvas comparison), small compiled tests of headers kept outside the repository. No test suite in the repository, no CI. |
| 2.7 Configuration by schema | *In part.* Closed blocks refuse unknown keys (`RequireKnownKeys`), the merged block is in every output, overrides are keyed by interval. The plot specification on `plots` is built from one table of keys, the pattern proposed here. A schema for the task blocks: open (the key-recording reader of section 5 is the agreed direction). |
| 2.8 Systematics | *Open* (section 6, *Systematics*). |
| 3.1 Three layers | *Open.* |
| 3.2 Tasks that declare inputs and outputs | *In part*: `OpenRecord` records what each block opens and refuses a block that reads a file before its writer ran; the lifecycle is unchanged. |
| 3.3 Composition for the correlations | *Open*, to be weighed with the split of section 1. |
| 3.4 Data structures by role | *Decided otherwise* for now: `AnalysisStructures.h` (renamed, with its namespace) stays one header of physics vocabulary (section 10). It has grown from 346 to 519 lines, the signal named there. |
| 3.5 Config managers as functions | *Open.* |
| 3.6 Fitting apart from drawing | *In part*, in main since 15 December: the summaries are drawn from the files by `PlotSummaries`; the mass-fit diagnostics stay in the tasks until 2.4 is done. |
| 3.7 Explicit ownership | *In part*: no raw `TFile*`, files opened through `RootIO::OpenOrThrow`. `TH1::AddDirectory(false)` is not set; objects are detached one by one (`SetDirectory(0)`). |
| 5 The path for the plots | *Superseded*: the inventory was made (section 1), then the plots were built as components on `plots` rather than by extending `phiplot`, which was deleted on 4 November. They come to main one piece at a time (section 1, *Where it stands*). |

---

# Part III. Fit and RooFit: what is left after the research

Written on 15 October 2026 from the conclusions of `RooFitKnowledge/00-summary.md` (sections 1-3) and of the final notes 09, 11 and 12;
every item points to the note with the evidence ("note 09" is `RooFitKnowledge/09-*.md`). **Reviewed item by item on 27 October 2026** against the code of `main`
(bf3437a), the configurations and the files produced, and **again on 2 December 2026** (`22c1b35`), when it was translated
into English. Items done are removed (listed below, with where their reasoning is); the others are in two groups, by
whether they need code or choices.

**Removed because done**, and where the reasoning is:

- corrections read as `TH1` (was 0.1): `DESIGN_HISTORY.md`, *Corrections read as TH1, not TH1F*;
- the fit status and a record per cell (1.1, 1.5): *Fit quality recorded, ...*, and README *Fit quality*;
- the K0S overrides by index that hit different cells in the two binnings (2.4): solved at the root by *Objects and
  overrides named by interval*;
- `Offset("bin")`, refit, the starts `config`/`yields`/`staged`, the outcome per cell (3.1, 3.2, 3.6 and part of 3.4):
  *Several starts per fit*; the rest of phase 3 is A10-A11;
- the extrapolation of the pions (4.3): *A second fit for the high side, and the blast-wave for the π* (blast-wave over
  0.2-3.0 GeV/c);
- the model parser kept by hand, polynomials by order, `Bernstein<n>` (phase 5): *Fit quality: which limit; polynomials
  by order*;
- the observable range of the Xi (2.2): kept at [1.29, 1.36];
- a tolerant `snap_to_bin` (was A9, 2.6): the option was removed on 30 October 2026 (*snap_to_bin removed*): the signal
  and background integrals are integrals of the pdfs and need no bin edges, and widening the window to a bin takes it
  away from the train's;
- the model-study fit configuration in the repository (was B1): superseded on 9 November 2026 by one fit configuration
  per dataset, chosen on its own data (`fitConfig_<dataset>_<production>.json`; *One fit configuration per period, selected on its own
  data*);
- `apply_purity` (was B2): `true` in `correlation_base_settings` since the chain run of 9 November 2026.


## III.A Code is needed (or CMake)

None of these changes the physics, except where said (A10-A11).

### Bugs and visibility

**A1. The count of `RooFitMessages`** (was 0.2): RooFit's "(remaining N suppressed)" is off by 2 (note 08, 8.12).
`RooFitMessages.h` exists only on the branch `wip/roofit-messages`, not on `main`, under the owner's review.

**A2. The end-of-run summary does not count ROOT's and RooFit's messages** (was 0.3): it says "No warnings" with tens of
thousands of RooFit lines in the log (note 11). Also in section 5, *ROOT's own warnings are not in the
end-of-run summary*.

**A3. An empty purity cell gets an invented value** (was 0.4, reopened on 27 October). The October NaN is gone, but in its
place is a number that does not come from the data: in the 2026 purity of the production of 22 October the three empty
`pi_tof` cells of the analysis binning (pT 0.2-0.3 GeV/c, multiplicity 0-1, 40-50, 50-70) all read 0.967232 ± 0, and the
same value with zero error is in 14 cells of the source binning. The fit is flagged (`empty` in `FitQuality` and in the
summary), the value is not. Today it enters no result: the correlations use `pi_tpc` (`purity_key` of the π in `associated_particles`), and
`uploadToCCDB.py` uploads no purities. To do: write for an empty cell a value that cannot be taken for a purity and that a
reader refuses, not what the minimiser leaves with no data. Not re-checked on 2 December.

**A4. A finiteness check downstream** (was 0.6). A NaN purity error ended up as a NaN bin error in the pion spectra, and
neither ROOT's fit nor `SpectrumExtrapolator` discarded it: it was the main cause of the pion "amplification" (note 11,
sections 8-9). On 27 October no purity or final-results file (2024 and 2026) had a non-finite bin, but only because the
NaNs went upstream: `CorrelationTaskBase` and `SpectrumExtrapolator` still have no check (2 December), and the next NaN
would pass as the first one did.

**A5. Paths and stderr** (was 0.5). The paths of the configurations are relative to the working directory:
`runAnalysis.sh` moves into its own, so the script works, the binary started from another directory does not. The
`TGaxis` errors on stderr were not checked again.

**A6. A model validator before `fitTo`** (was 1.2): limits, a start value inside them, a pdf finite and non-negative at
the start values. About 30 lines, code in note 10 section 6. Today there are only two particular checks: the threshold of
the models with roots or powers of (M - threshold), and the Bernstein coefficients.

**A7. Goodness of fit** (was 1.3): Pearson's χ² over every bin, ndf = bins - free parameters (calibrated on the toys,
note 05). The files hold no χ² of the mass fits.

**A8. The pull axis** (rest of 1.4): fixed at ±5 (`DynamicRooFitter.h`, `FormatBottomPadAxes`). The normalisation of the
components equal to that of the total is done (`RelativeExpected`).

### The fit procedure

**A10-A11. Random starts, a start from the neighbouring cells, an acceptance test, escalation to xRooFit** (rest of
3.3, 3.4, 3.5). **Left out on purpose on 23 October** (`DESIGN_HISTORY.md`, *Several starts per fit*, "Left out, on
purpose"): against the best minima of the model study the three current starts were enough (above the best by more than 1
in 13 K0S fits of 653, 36 Xi of 844, 110 Omega of 2155, 9 pi_tpc of 460, 21 pi_tof of 698), and each of the others has a
cost: the random ones a seed and a number per family to declare, the one from the neighbouring cells a dependence on the
order of the loop, xRooFit a library (`RooFitXRooFit` in CMake, absent today) and a null `gDirectory` around the call
(otherwise it returns the fit of another cell, note 11). They come back **if a measurement asks for them**. What could:
- the toys of note 12 (sections 6-7, 40 cells of the families at risk, 200 toys each), where a single start stays in a
  wrong minimum: K0S pT 3.0-4.2 5.2 %, K0S pT 4.2-6.4 38.8 % (up to 84 % in one cell), Xi pT 1.2-1.6 25 %, Xi pT 1.6-2.0
  78 %; they gave 2-4 random starts for K0S, pi_tpc and pi_tof, 4 for Xi pT 1.2-1.6, and for Xi pT 1.6-2.0 (and Xi 2026
  pT 2.0-3.0) the median of the other multiplicity classes plus 8 random ones. Measured with the procedure of the time,
  not with today's three starts: redoing them with these is the way to decide;
- on the real cells, 20 starts left 17 source cells of 2620 above the best of 50 (Xi 2026 high pT, S -1.1/-1.4 %,
  note 09 9.11).
The test `covQual()==3 && edm()<0.01` (note 09 section 2; status 3 alone is not a criterion) decides when to escalate:
without escalation it has no use. Measured cost: the purity step from 6-13 s to about 18 s with today's three starts;
with 2 random starts everywhere and 8 for Xi pT 1.2-2.0 the procedure of 15 October went from 11.7 to 48.9 s.

**A12. `IntegrateBins` as a systematic variation, not as the default.** On the toys it removes the bin-centre bias (Xi
high statistics from +2.6σ to +0.07σ, pi_tpc from +11.7σ to +0.05σ). A single IB fit without refit converges in 91-92 %
of the toys with correct errors, at 14-30 times the CPU; with the refit it ends with status ≠ 0 in 77-88 % of the toys.
On the real cells S moves little (median +0.012 %, p90 0.43 %, above 1 % only in 2 Xi 2026 cells at high pT, note 09
9.11.4). `obs->setBins(n)` equal to the histogram's bins in the range. Waits for the systematics driver.

**A13. A fit range apart from the plot range** (section 3): today they coincide.


## III.B Choices of physics are needed, or bringing into the repository what is in a sandbox

**B3. The φ errors with the efficiency applied online** (was 2.5, note 05). Measured on 24 October 2026 on the φ of the
online wagon (production of 22 October, mult 15-20 %): errors²/contents 56, 44, 14 at pT 0.4-0.8, 1.4-2, 6-10, so errors
expected about 7.5, 6.7, 3.8 times the current ones. `SumW2Error(true)` gives x45.6, x7.9, x3.9, with covQual 2 in 41
cells of 70, off precisely at low pT; `AsymptoticError(true)` gives x7.0, x6.5, x3.8 with covQual 3, but RooFit warns that
it is not meant for binned data. To choose: one of the two, or fit the unweighted counts and apply the efficiency after,
as the offline wagon does. It matters for the online-efficiency consumers, which the data trains of December include.

**B4. Regenerate the purities in the repository** (was 4.1): the per-period purities are made by the chain (`data_correction_task`
blocks `_updated`, union of the classes included) in the sandboxes; the repository's `DataFile/pp/DeltaY/Purities/` holds
only the files of August (checked 2 December). To compare cell by cell with the archive (the harness of note 11 does it).

**B5. Look by hand at the cells still flagged** (was 4.4, 00-summary section 3, point 3). Done for every period in the fit
study per dataset (9 November, `FitModelSelection/`); the cells flagged after it are in each period's `FitQuality`.

**B6. Approaches not studied yet** (note 13, section A): simultaneous fits or constraints on the shape parameters across
multiplicity classes (for the multimodal Xi cells and the limits that decide the result), sPlot, 2D fits of the pair
masses, a template background for the φ. Each is tried in a research note before entering here. The Bernstein is already
in the parser, as an alternative for the systematics.


## III.C Not to do (shown not to help, or not to work)

- Fits in several threads (crash, `RooLinkedList::_pool`), `NumCPU` with the `cpu` backend, `Parallelize` (throws), codegen
  with gradient (does not handle `RooCrystalBall`).
- `Strategy(2)`, `RecoverFromUndefinedRegions`, `Optimize`, `Hesse(true)`: not needed.
- Status 3 alone as a criterion.
- Trusting "converged": the acceptance test passes in wrong minima too (note 12).
- HS3 as the input format of the models (note 10).
