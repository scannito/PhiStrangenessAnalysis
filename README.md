# Phi–Strangeness Correlation — offline analysis framework

Offline analysis chain for two-particle correlations between the φ(1020) meson and
strange hadrons (K⁰ₛ, Λ, Λ̄, Ξ, Ω) and pions in pp collisions, running on the output of the
ALICE O²Physics task `phiStrangeCorrelation` and of its candidate producers
(`phiStrangeCorrelator`). The configurations correlate K⁰ₛ, Ξ, Ω and π today. Λ has its MC
corrections, while its purity and correlations wait for the trains.

The framework takes the O² histograms (`THnSparse`/`TH3`) and turns them into
corrected per-trigger yields: it fits the φ invariant-mass peak to count triggers,
extracts the correlated signal per multiplicity and pT interval, applies efficiency,
signal-loss, event-loss and purity corrections, extrapolates the unmeasured low-pT region, and
writes spectra, multiplicity trends and yield ratios.

Everything is written as C++20 headers, and the whole chain is driven by JSON. It runs as a
native binary built with CMake (`--compile`, the mode to use) or interpreted by ROOT/Cling
(`--interpret`, the script's default). It needs ROOT 6.40, the first with which both modes run and
catch exceptions on macOS arm64 (`CLAUDE.md`, *Cling constraints*).

## A note on how this was written

Large parts of this code were written with heavy use of large language models —
Google Gemini and Anthropic Claude Opus — used as pair programmers rather than as
code generators: proposing structure, arguing about trade-offs, writing and
rewriting implementations under review.

The physics is not theirs. The observable, the corrections, the choice of what is
a check and what is a default, and every judgement about whether a number is right
belong to the author. What the models contributed is engineering: the layering of
the helpers, the error messages, the consistency checks that make a mismatch loud
instead of silent.

This is stated because it matters to anyone reading or reusing the code. Two
consequences in particular:

- **The comments explain reasoning, not just mechanics.** Where a comment says why
  something is done a certain way, it records a decision that was argued through,
  and is worth reading before changing the line under it.
- **Review it as you would any code.** Fluency is not correctness. The checks in
  this framework exist precisely because plausible-looking code that quietly does
  the wrong thing is the failure mode that costs the most, whoever wrote it.

---

## Repository layout

| Directory | Contents |
|---|---|
| `Codes/` | The framework. Header-only, plus the two entry points (`PhiStrangenessCorrelation.C`, `main.cpp`), the run script and the vendored `rapidjson/`. |
| `JSONConfigs/` | One configuration per mode and collision system (`globalConfigDatapp.json`, `globalConfigMCppref.json`, …), with the periods as groups inside; the shared `globalConfigBase<system>.json`; one fit configuration per dataset and data production (`fitConfig_<dataset>_<production>.json`, older ones without the production; `fitConfig.json` kept for bookkeeping) and `extrapConfig.json`. |
| `Macros/` | Standalone tools: Hyperloop download, CCDB upload, file comparison, diagnostics; independent of the chain. |
| `PlotSpecs/` | Plot specifications: the instructions and examples of the plots asked in words, and the recipes of the plots shown (`PLOTS.md`). |
| `HYConfigs/` | Hyperloop: the batches of train outputs `Macros/downloadHYOutput.py` downloads (`Trains/`), and what `Macros/uploadToCCDB.py` uploads (`CCDB/`). |
| `O2Workflow/` | How the O²Physics producer and task are run on a local AO2D: the run script and its configurations (`O2Workflow/README.md`). |
| `DataFile/` | Input `AnalysisResults*.root` from O² and the produced outputs, per collision system (`pp/`, `pp_ref/`). What every method shares at the top: `MC/` (the efficiency trains) and `Corrections/` (the maps made from them). What belongs to one method under its name, `DeltaY/` today: `Data/` (its trains), `MCClosure/`, `Purities/` (fitted on its `Data/`), `ProjData/`, `FinalResults/`. A second method gets its own directory next to `DeltaY/`. |
| `Logs/` | One log per run, named after the configuration; `build.log`; one `run_<config>_<time>/` per `--jobs` run; the lock. |
| `Figures/` | Plots and documents for the owner, one directory per date. Not tracked. |
| `FitModelSelection/` | How each `fitConfig_<dataset>_<production>.json` was chosen (its own README). |
| `RooFitKnowledge/` | Notes on RooFit behaviour measured for this analysis. |
| `OldComparison/` | The comparison with the pre-framework analysis (its own README); its `run.sh` needs `comparison_task`, retired, and waits for the plots. |
| `MCSimulations/` | Generator-level studies (EPOS, Thermal-FIST). |
| `CMakeLists.txt`, `build/` | The compiled build. |
| `OldCodes/`, `OldDataFile/` | Previous monolithic macros and retired headers (`YieldMean.h`, `FitPhiSignalAndBkg.h`, `ComparisonTask.h`), kept for reference. |
| `DESIGN_NOTES.md` | What is open: I decided but not done, and known issues; II opinions on the design (Claude); III what is left of the fit work after the RooFit research. |
| `DESIGN_HISTORY.md` | Resolved design items, with the reasoning behind them. |
| `PLOTS.md` | The plotting layer in detail: its components, the command `phistrangeplot`, the plots asked in words. |
| `QUESTIONS_FOR_EXPERTS.md` | Questions the author cannot answer alone, with the interim choice. |
| `CLAUDE.md` | How to work in the repository without breaking things — the invariants, not the features. |

---

## Running

```bash
cd Codes
./runAnalysis.sh <keyword> <system>
```

`<keyword>` selects the configuration file — `data`, `purity`, `mc`, `mcclosure`,
`mcclosurewpdg`, `mcclosuregen` — and `<system>` (`pp` or `ppref`) is appended
to the file name, so `./runAnalysis.sh mc pp` runs `JSONConfigs/globalConfigMCpp.json`, with
`globalConfigBase<system>.json` as its base. Anything else is taken as a configuration file
(`../JSONConfigs/<keyword><system>.json`, or the path itself if it ends in `.json`) and run
without the base. Output is teed to `Logs/log_output_<config>.log`. The script exits with the
status of ROOT or of the binary, and with `--jobs` with 1 if any group failed.

`--compile` (`-c`) runs the native binary `build/phistrangeanalysis`, rebuilt only when CMake
says it is stale, and `build/` is recreated when the ROOT in the environment is not the one it was
configured with. The build goes to `Logs/build.log`; a failed build is shown and the analysis is
not launched. `--interpret` (`-i`) is the default. Both need ROOT in the environment
(6.40, `CLAUDE.md`, *How to run it*), and the compiled one needs CMake. To build without running:
`Codes/build.sh` (or `Codes/build.sh <target>`), which the run uses too. **The two modes write the same output files**, and
`mc` writes the `Corrections/` that the data runs read back: copy the outputs before comparing
the modes. A run ends with every distinct warning and its count, then one verdict.

Paths inside the configurations are relative to `Codes/`, and the script `cd`s there
itself, so it can be invoked from anywhere.

One run at a time per checkout: a second `runAnalysis.sh` started while one is going stops
and says which one holds the lock (`Logs/.runAnalysis.lock`, a kernel lock released when the
first run's process ends, however it ends).

**Groups and parallel runs.** `active_tasks` is divided into named groups (below).
`--group <name>` runs one group, with the log `Logs/log_output_<config>_<group>.log`.
`--jobs N` (`-j N`, compiled) runs every group, N processes at a time, from one binary built
once and copied into `Logs/run_<config>_<time>/`, which also holds each group's log, the files it
opened and its warnings. The run ends with one table (group, exit code, first `[FATAL]`), the
warnings of all groups with their counts, and one verdict, also in `summary.txt` there. It
fails if a file written by one group was opened by another: that file's content depends on
which process got there first, and it has to be regenerated. Ctrl-C stops every group. Modes
still run one at a time, `mc` and `purity` before `data`. The run directories are not removed.

```bash
./runAnalysis.sh data pp -j 4                         # the eight periods, four at a time
./runAnalysis.sh data pp --compile --group 2026_lowIRad   # one period
```

---

## Anatomy of a configuration

A configuration file has two parts: a `workflow` block — the binning and the list of
tasks to run — and one block per task.

```jsonc
{
  "workflow": {
    "global_binning": { ... },      // pT and multiplicity intervals
    "active_tasks": { "<group>": [ ... ] }
  },
  "mc_base_settings": { ... },      // a block others inherit from
  "mc_correction_task_2024": { "inherits": "mc_base_settings", ... }
}
```

The top level is a flat namespace of task blocks, and `global_binning` is not one:
it is read once and handed to every task. Keeping it inside `workflow`, next to the
list of tasks that will receive it, is what says so — at the top level it read as a
block that some task might claim.

### `workflow.global_binning`

```jsonc
"global_binning": {
  "binning_name": "MoreFullDifferential", // names the output subdirectory; optional, default NewFullDifferential
  "multiplicity_binning": [0, 1, 5, 10, ...],   // optional
  "pt_binning": {
    "Phi": [0.4, 0.6, ...],
    "K0S": [0.0, 0.3, ...]
  }
}
```

`binning_name` is not decorative: every output file is organised under a directory
with that name, so several binning schemes can coexist in the same ROOT file without
overwriting each other.

**The declared binning does not define the analysis binning — it verifies it.** The
intervals actually used are read from the axes of the input histograms; what you write
here is compared against them, edge by edge, and a mismatch stops the run with the
index and the two values:

```
[FATAL] AnalysisSettings: pT binning mismatch for 'K0S' (…/h3K0SMCGen in '…root'):
  - edge 31: configuration = 6.5, input file = 6.4
```

Declaring nothing is legal — the binning is then taken from the file without checks,
and a warning says so. Values may be written as numbers or as strings (`6.4` or
`"6.4"`); both are parsed.

### `workflow.active_tasks`

Named groups, each an ordered list of block names to execute. Order matters, because tasks
communicate through files: `phi_fit_task` writes the trigger-yield matrices that
`correlation_task` reads. Without `--group`, every group runs, in the order written.

```jsonc
"active_tasks": {
  "2024": ["phi_fit_task_2024", "correlation_task_2024"]
}
```

Within one run a file has one writing block, listed before every block that reads it: a
block that writes a file another block of the run has already opened stops the run
(`OpenRecord.h`). A group is what runs in a process of its own with `--jobs`, so the
blocks that share a file belong to one group; `data` and `purity` have one group per period,
the other modes a single group `all`. A block listed twice, in one group or in two, stops the
run.

A block name is matched against the task registry **by prefix**, so
`correlation_task_online_efficiency_2026` is served by `correlation_task`. This is what
lets the same task run several times in one workflow with different settings. The
registry is checked longest-name-first, so `correlation_wpdg_task` is not swallowed by
`correlation_task`.

Five task types are registered: `data_correction_task`, `mc_correction_task`, `phi_fit_task`,
`correlation_wpdg_task`, `correlation_task`. An unknown prefix is a
fatal error that lists the ones that exist.

### `workflow.inactive_tasks` and `inactive_task_blocks`

The blocks of the file that are no longer run, kept instead of deleted so that the
configuration of an older production stays readable. Their names are listed in
`workflow.inactive_tasks`, a recap at the top of the file; the blocks themselves are in the
top-level object `inactive_task_blocks`, where `WorkflowManager`, which looks a block up by
name among the top-level keys, does not see them (7 November 2026, the owner's choice). A
task is retired by moving its name from `active_tasks` to `inactive_tasks` and its block
into `inactive_task_blocks`, and brought back the same way. A name made active while its
block is still parked stops the run (block not found); for the same reason a parked block
cannot be the parent (`inherits`) of an active one. Bookkeeping only: **nothing reads the
list or the parked blocks**, so nothing checks that they agree (a misspelled name, or a
name in both lists, goes unnoticed). The check that would close that is described in
`DESIGN_NOTES.md`, section 10.

### `inherits`

A block may inherit from another and override individual keys:

```jsonc
"mc_base_settings": {
  "mc_base_path": "phi-strange-correlation/phiStrangenessCorrelation/",
  "output_dir": "../DataFile/pp/MC/",
  "mc_particles": [{"name": "Phi"}, {"name": "K0S"}]
},
"mc_correction_task_2024": {
  "inherits": "mc_base_settings",
  "input_mc_file": "../DataFile/.../AnalysisResultsMC_2024.root",
  "output_prefix": "2024_"
}
```

Resolution is recursive and the child always wins. The task never sees `inherits`
itself — it receives the merged block. Note that a key that looks absent in a block may
well be inherited, so read a configuration through the chain, not block by block.

The merge is top-level only. An object or an array in the child replaces the parent's whole:
a child that lists two `associated_particles` gets two, not two plus the parent's. And a
child cannot remove a key its parent sets, so switching something off is a value, never an
absence (`"corrections": null`).

A second configuration file can be passed as the macro's second argument: blocks are then
looked up in the main file first and in the base file as a fallback, which is how the modes
share one set of base settings. Every named keyword of `runAnalysis.sh` passes
`globalConfigBase<system>.json`; a configuration given by path, or by a keyword the script does
not know, runs alone, with no base.

### Values that are names, not numbers

Ten settings are enumerations and are written as strings. An unrecognised value is a
fatal error that lists the accepted ones — the message is built from the same table
the value is matched against, so it cannot go stale.

| Key | Task | Values | Default |
|---|---|---|---|
| `projection_axis` | correlation | `delta_y`, `delta_phi` (Δφ refused at `Init` for now: the spectra in Δφ are not defined yet, `DESIGN_NOTES.md` section 6) | none: required |
| `particle_correction_mode` | `mc_correction_task` | `efficiency_only`, `signal_loss_only`, `combined` | none: required |
| `run_mode` | `correlation_task` | `legacy`, `optimized` | none: required |
| `projection_cache` | correlation | `rebuild`, `projections`, `signals` | none: required |
| `me_normalization` | correlation | `bins_at_zero_corrected`, `bins_at_zero`, `fit`, `area` | none: required |
| `on_invalid_correction_bin` | correlation | `warn`, `stop` | none: required when `corrections` is not null |
| `me_mult` | correlation, per associated particle | `binned`, `integrated` | none: required |
| `mult` | correlation, `corrections.particles.<X>.acceptance_efficiency`, `corrections.particles.Pi.window_efficiency` | `binned`, `integrated` | none: required |
| `source` | correlation, `corrections.particles.Pi.window_efficiency` | `mc`, `data` | none: required |

### Per-cell overrides in `fitConfig.json` and `extrapConfig.json`

A section's `default` applies to every cell; an entry of its `bins` changes one cell, and
carries only what it changes. The key is the cell's intervals, written as in the object
names: `"mult10-15_pt1.2-1.6"` in `fitConfig.json` (`"mult0-100_..."` for a
multiplicity-integrated fit), `"mult10-15"` in `extrapConfig.json`. An override therefore
means one cell whatever binning the task runs with: `DataCorrectionTask` fits both the analysis and
the source binning, and a key for 0.7-0.8 GeV/c applies only where a cell is 0.7-0.8. The key
is also the suffix of the fit's canvas (`cFit_k0s_mult0-1_pt0.7-0.8`), so it can be copied from
the output. A key that names no cell of the binnings the task fits stops the run before any
fit, since it would never be applied; so a binning scheme with its own edges, sharing these
files with another, needs its own `fit_config_file` and `extrapolation_config_file`.

### The fit configuration (`fitConfig_<dataset>_<production>.json`)

A fit model is chosen on the data it fits, so the file is named after the dataset and the production of the data
file it was chosen on, the date in that file's name (`fitConfig_2026_LowIRae_02dicembre.json` for
`AnalysisResults_136_2026_LowIRae_PtMod_02dicembre.root`; one date for a series of trains run over two days).
A new production gets a new file and the blocks of the older one keep theirs: overwriting would change the fits of
blocks still in `active_tasks` without a word. The files made before 11 December 2026 carry no production.

One section per fitted species, named by the `purity_key` of `data_correction_task` (`k0s`, `xi`, `omega`, `pi_tpc`, …),
plus `phi` for `phi_fit_task`. A section the task asks for and the file does not have stops the run: there is no
sensible model to invent. Every block has a closed set of keys, so a misspelled one stops the run instead of being
skipped.

```jsonc
"phi": {
  "observable": { "name": "mass", "title": "M(K^{+}K^{-}) (GeV/c^{2})", "min": 0.995, "max": 1.1 },
  "fit_setup": {
    "default": {
      "sig_model": "RelBWKK",
      "bkg_model": "BkgMattia",
      "integration_range": [1.0, 1.05],           // the phi only
      "sideband": { "range": [1.06, 1.08], "from_fit": false },
      "params": {
        "mean_sig": [1.019, 1.01, 1.03],           // [value, min, max]: free
        "width_sig": 0.00426,                      // one number: fixed
        "nsig": [1000, 0, 1e9], "nbkg": [1000, 0, 1e9], ...
      }
    },
    "bins": { "mult0-1_pt0.4-0.8": { "sig_model": "Voigtian" } }
  }
}
```

- **`observable`** (required): `name`, `min`, `max` (required), `title` (optional). The range is the fit range, and
  it is the same for every cell: it cannot be overridden.
- **`fit_setup.default`** applies to every cell, and **`fit_setup.bins`** overrides it per cell (previous section).
  An override carries only what it changes; the rest comes from the default.
- **The keys of a node**, all optional so that an override can carry one of them:
  - `sig_model`, `bkg_model`;
  - `integration_range` `[low, high]`, the signal window of the φ, where it is required. A purity is always integrated in
    the window its pairs were counted in, read from the train: in mass (fixed, or n widths of the peak: chosen in the
    wagon, not here), or in nσ for the π (`pidTPCMax`, `pidTOFMax`). There the key stops the run, and so does a train that
    does not say its window;
  - `sideband` `{range, from_fit}`, which needs its `range` once default and override are merged;
  - `params`.
- **A parameter** is `[value, min, max]` to float, with min < max and the value between them, or one number to
  fix it. Numbers may be written as strings. Its name is the model's parameter plus the role: `mean_sig`,
  `sigma_sig`, `c1_bkg`. The yields are `nsig` and `nbkg`. A parameter the model needs and the configuration does
  not set stops the run, naming the fit and the model.
- **Signal models:** `DSCB` (`mean`, `sigma`, `alpha1`, `n1`, `alpha2`, `n2`), `Gaussian` (`mean`, `sigma`),
  `Voigtian` (`mean`, `width`, `sigma`), `RelBWKK` (`mean`, `width`, `sigma`, `radius`: a P-wave Breit-Wigner for
  φ → K⁺K⁻, convolved with the resolution).
- **Background models:** `Chebychev<n>` (`c1`…`cn`), `Bernstein<n>` (`b0`…`bn`), `Exponential` (`slope`), `ErfStep` (`edge`, `width`),
  `BkgSourav1`, `BkgSourav2`, `BkgMattia`.
- **Combining models:**
  - `A+B` is a sum; its components take the suffixes `_sig_0`, `_sig_1`, … and the fractions `frac_sig_0`, …;
  - `A*B` is a product.
- **The φ section, when the pairs' input has a train record:** its `integration_range` and `sideband.range` must
  equal the windows the pairs were split with online, or the run stops.

Which model each dataset uses, and why, is in `FitModelSelection/README.md`. The models of `extrapConfig.json`
are `LevyTsallis`, `BoseEinstein`, `BlastWave`, `MtExponential` and `PtExponential`.

### Keys per task

Required keys stop the run when missing. Optional keys fall back to a default, but a
key that is present with the **wrong type** is always an error rather than being
silently ignored.

**`mc_correction_task`** — builds efficiency and signal-loss maps from MC.

| Key | | Notes |
|---|---|---|
| `input_mc_file` | required | Task-level default; a particle may override it. The event-loss histograms (`event/hGen*MultiplicityPercent`) always come from this file, whatever the particles read. |
| `mc_base_path` | required | Directory prefix inside the ROOT file. |
| `output_dir` | required | Writes `{output_dir}{output_prefix}Corrections.root`, the file `corrections_file` points to, and one CCDB-ready map per particle under `output_dir/<binning_name>/`. |
| `mc_particles` | required | Array of `{"name": …}`. |
| `output_prefix` | optional | Prefix for the output file names. |
| `particle_correction_mode` | required | `efficiency_only`, `signal_loss_only` or `combined`: what the CCDB map holds. No default, since it changes every number of the maps and goes into their CCDB metadata. |
| ↳ `dir_name` | optional | Per particle. Defaults to the lowercased name; override when species share a directory (Λ and anti-Λ). |
| ↳ `input_mc_file` | optional | Per particle, when species live in different productions. |
| ↳ `rebinning_pt` | optional | Per particle. Merges counts *before* dividing. |
| ↳ `producer_path` | required with `nsigma_window`, `primary_fraction` or `feed_down` | π, Λ and anti-Λ only: where the histograms these three are counted from are in the input. For the Λ and anti-Λ the directory of `h2LambdaFromChargedXi`; for the π, read by both of its keys: `pion-track-producer/pionTracks/`, or, for a train whose correlation task selects its candidates itself (processes `…InTask`), the `pi/` directory of that task, e.g. `phi-strange-correlation/phiStrangenessCorrelation/pi/`. With the train record, a device that did not select the candidates of the pairs stops the run. |
| ↳ `nsigma_window` | optional | π only: `{"tpc_max", "tof_max"}`. Computes the window efficiency ε_win^MC, the fraction of true pions inside \|nσ_TPC\| < `tpc_max` and \|nσ_TOF\| < `tof_max` where the producer uses the TOF, from the producer's histograms under `producer_path`. Needs the train record, for the producer's TOF rule. |
| ↳ `primary_fraction` | optional | π only: `true` or `false`. Computes the fraction of primary π among the true ones the pion producer selects, multiplicity-integrated, from its `h3RecMCDCAxy{PrimPi,SecWeakDecayPi,SecMaterialPi}` (`h2…` before O2Physics #19402) under `producer_path`; stamped with the producer's selection (TOF rule; track cuts: DCA, clusters, rapidity) from the train record (unstamped, with a warning, without one). |
| ↳ `feed_down` | optional | Λ and anti-Λ only: `true` or `false`. Writes the Λ reconstructed per generated Ξ, from charged and from neutral mothers, and the generated Ξ, for the `feed_down` of the correlation tasks. Needs an MC with O2Physics #19402, both species in `activeCorrelationTypes` and an efficiency without a mass window (`DESIGN_NOTES.md` section 13, *The Λ feed-down*). |

When the input has its train record, the pion map is stamped with the selection it was counted with (the nσ
window, and the producer's TOF rule and track cuts), which the correlation tasks compare with that of their pairs. The
window efficiency, at the pT binning of the pion map, is stamped with its own window and the producer's selection
(DESIGN_NOTES.md section 13, "The ε_win design").

**`data_correction_task`** — the corrections measured on the data. It fits candidate-mass distributions to get purity
per pT and multiplicity class, and of the union of the classes (`mult0-100`), fitted on its own merged distribution; the
union is not in the CCDB map. With `pion_window` it also fits the pion's nσ distributions, for the purity and the window
efficiency ε_win of the pion as the pairs count it.

| Key | | Notes |
|---|---|---|
| `input_data_file`, `fit_config_file`, `output_dir` | required | |
| `purity_particles` | required | Array of `{name, purity_key, hist_name}`, `hist_name` the full path in the input file: under the producer, or, with the candidates selected in the task (`...InTask`, O2Physics #19402), under the correlation device whose pairs are to be corrected (`phi-strange-correlation/phiStrangenessCorrelation/k0s/h3K0sCandidatesMass`). A device whose candidates are in no pair of the train stops the run. All of them go into one file, `{output_prefix}Purity.root` (`IONames::kPurityFile`), the fits of each under `{binning_name}/Fits/{purity_key}`. |
| `output_prefix` | optional | |
| ↳ `rebinning_pt` | optional | Per particle. Fits the merged sample, not merged fits. |
| `pion_window` | required, `null` for none | `{producer_path, rebinning_pt}`: the pion's purity `pi` and ε_win from the data, with the selection of the pairs read from the input's train record (`DESIGN_NOTES.md` section 13, "The ε_win design"). |

It also writes, under `output_dir/<binning_name>/`, one CCDB-ready purity map per particle (`h2PurityMap<key>.root`) and, for
each species cut in mass online, one of its fitted peak (`h2PeakMap<key>.root`: pT × {centre, effective width}, at the
analysis binning, integrated over multiplicity).

**`phi_fit_task`** — fits the φ peak per (multiplicity, pT) cell and writes the trigger matrices.

| Key | | Notes |
|---|---|---|
| `input_data_file`, `base_path_data` | required | |
| `fit_config_file` | required | Per-cell fit model: one file per dataset and data production, `JSONConfigs/fitConfig_<dataset>_<production>.json`, chosen as `FitModelSelection/README.md` describes. |
| `projections_dir` | required | The directory of the trigger file this task writes (`…PhiDataHistograms.root`), the same key the correlation tasks read it from. |
| `output_prefix` | optional | |

**`correlation_task`** — the main chain: signal extraction, corrections, spectra, trends, ratios.

| Key | | Notes |
|---|---|---|
| `apply_mixed_events`, `apply_extrapolation`, `apply_purity` | required | |
| `projection_cache` | required | `rebuild`, `projections` or `signals`: what the projection files give the run. See *Cache and provenance* below. It replaced `use_projection_cache` and `use_signal_cache` on 27 November 2026. |
| `use_2d_engine` | required | The engine: `true` builds the 2D one (SE/ME projected on (Δφ, Δy), divided bin by bin), but only in `correlation_task` with `run_mode: "optimized"`; with `legacy` or in `correlation_wpdg_task`, which always build the 1D engine, `true` is refused at `Init`. The engine also chooses the output section, `Extract2D` or `Extract1D`. |
| `me_normalization` | required | How the mixed event is normalised, in either engine: `bins_at_zero_corrected`, its value at Δy = 0, from the mean of the bins there divided by what that mean is of it (0.95 with two bins of 0.1 and \|y\| < 0.5, computed from the bins); `fit`, the value at zero of a fit; `area`, its integral, that of the acceptance of two particles flat in \|y\|; `bins_at_zero`, the mean of the bins as it is, which makes every yield 5% low: only to repeat the results made before 2 January 2027, with a warning. `bins_at_zero_corrected` and `area` need the rapidity cut, read from the train record: where it is not known the run stops. The base configurations say `bins_at_zero_corrected`. See `DESIGN_NOTES.md` section 6. The 2D engine always used `fit` before 18 October 2026. |
| `projections_dir` | required | Where the trigger file of `phi_fit_task` is read and the projection caches are written. |
| `output_dir_final` | required | |
| `input_dir_purity` | required | When `apply_purity` is true. |
| `input_data_file`, `base_path_data` | required | Always, even when the projection cache is read: the train record next to the file (`X.train.json`) is read and checked from them. |
| `input_me_file`, `base_path_me` | required | Only when mixed events are on. |
| `corrections` | required | Object, or `null` for none. See below. |
| `corrections_file` | required | Only where a map is read from it: an `acceptance_efficiency`, a `feed_down`, or a `window_efficiency` or `primary_fraction` with `"source": "mc"`. The `Corrections` file of the MC without trigger, read for everything but the signal and event loss; a NoPhi block that applies only those two needs none. |
| `wtrigger_corrections_file` | required | Only where `signal_loss` or `event_loss` is applied (the NoPhi blocks): the `Corrections` file of the `WTrigger` MC, from which those two are read. Each of the two files is checked to be of its kind of MC, which `mc_correction_task` stamps from its train record (`eventSelectionType`); a file written before 9 December 2026, or from an MC without a record, gives a warning instead. |
| `on_invalid_correction_bin` | required | Only when `corrections` is not `null`: `warn` or `stop`, what a bin at or below zero (or not a number) in a map that is applied does. See below. The base configurations say `warn`. |
| `extrapolation_config_file` | required | Only when extrapolation is on. |
| `associated_particles` | required | Array of `{name, dir_name, me_mult, purity_key}`. `purity_key`, optional, only in `correlation_task`: the key of the species' purity in `{purity_prefix}Purity.root` in `input_dir_purity`, read when `apply_purity` is true; by default the name in lower case (`k0s`, `lambda`, `pi`), the key `data_correction_task` is given for the species, and for the π the pion as the pairs count it (`pion_window`). The bases before `_epswin` set `"pi_tpc"` on the π. With `apply_purity` every species gets its purity, so none can be left out; when the input has a train record, each is checked against the mass window its species was kept in online (*Train records* below). `me_mult`, required: `binned` or `integrated`, each multiplicity class divided by its own mixed event, or all of them by the mixed event of the union of the classes (summed, then normalised), named after the union (`mult0-100`) in the projection cache. Per species: the shape of the mixed event in Δy depends on multiplicity by 2-5 % for the π and K0S, whose per-class mixed event has enough statistics, while for the Ξ and Ω the per-class one is too sparse (`DESIGN_NOTES.md` section 6). The base configurations say `binned` for the π and K0S, `integrated` for the Ξ and Ω; `binned` everywhere is what the analysis did before 26 November 2026. `integrated` is refused with the 2D engine, where it has not been checked. Required also with `apply_mixed_events: false`, as `me_normalization` is. A projection cache (one file per species) holds its last build only, so after a change of `me_mult` a run with the cache on stops at the missing mixed event: rebuild it once with `projection_cache: "rebuild"`. |
| `delta_y_limits` | required | The \|Δy\| windows the spectra are integrated over; each must fall on a bin edge of the Δy axis. |
| `yield_ratios` | optional | Array of `{numerator, denominator, factor, label?}`, one ratio of multiplicity trends each, measured and, where a side is extrapolated, extrapolated. `numerator` and `denominator`: a species or an array of species, whose trends are summed, errors in quadrature (`["Lambda", "AntiLambda"]`), named in the output by their names one after the other (`Ratio_LambdaAntiLambda_Pi_Meas_dy0_50`). The extrapolated ratio is made only when every species of both sides is extrapolated, otherwise the ratio is measured only, with a warning at start. `factor`, required: the ratio is multiplied by it, `2` for one K0S against π⁺ + π⁻, `0.5` for (Λ + anti-Λ) against 2 K0S (until 12 December 2026 the code doubled every K0S yield in a ratio, unwritten). A ratio with a species the block does not have is skipped, with a warning at start. |
| `do_more_qa` | optional | |
| `run_mode`, `projection_axis` | required | See enumerations above. |
| `purity_prefix`, `trigger_prefix`, `output_prefix` | required | The prefixes of the files read and written; `""` for none. The WPDG task reads `output_prefix` alone. |

**The `corrections` block** says, per particle, which corrections are applied here, in this
framework (the efficiency can instead be applied online by the O2Physics task, never both for
one particle: see `DESIGN_NOTES.md` section 13; when the input has its train configuration, `X.train.json` next to
it, a particle corrected in both places stops the run). A particle that is not listed is not corrected.

```jsonc
"corrections_file": "../DataFile/pp/Corrections/2024_Corrections.root",
"corrections": {
  "event_loss": true,                                   // required; per event, not per particle
  "particles": {                                        // required; "Phi" or one of associated_particles, {} for none
    "Phi": { "acceptance_efficiency": { "mult": "integrated" }, "signal_loss": true },
    "K0S": { "acceptance_efficiency": { "mult": "binned" } }
  }
}
// none at all:
"corrections": null
```

| Key, per particle | | Notes |
|---|---|---|
| `acceptance_efficiency` | optional | Object with `mult`, required: `binned` (per multiplicity class) or `integrated`. |
| `signal_loss` | optional | `true`; always per multiplicity class. |
| `window_efficiency` | optional | π only, reconstructed pairs only. Object with `source` and `mult`, both required. `source`: `mc` (ε_win^MC of `mc_correction_task`, written with `nsigma_window`) or `data` (ε_win from the data, written by `data_correction_task` with `pion_window`). The spectrum is divided by it cell by cell, like the purity, so its error enters the bin. The window of the pairs must be corrected exactly once, by the π map or by this key, and the run stops otherwise (below). |
| `primary_fraction` | optional | π only, pairs that can hold secondaries (not the WPDG task). Object with `source` and `mult`, both required; only `mc` and `integrated` exist yet, the others stop the run. The fraction of primary π among those the producer selects, from `mc_correction_task` with `primary_fraction`; the spectrum is multiplied by it, like the purity. Read from `corrections_file`, also in the NoPhi blocks. The selection of its producer (TOF rule; track cuts: DCA, clusters, rapidity), stamped, must be that of the pairs' producer. |
| `feed_down` | optional | Λ and anti-Λ only, pairs that can hold secondaries (not the WPDG task). Object with `neutral_xi` and `xi_shape`, both required. The Λ from Ξ decays, made from the corrected Ξ spectrum of the same cell, are subtracted from the corrected spectrum. `neutral_xi`: `mc` (the Λ from the neutral Ξ as in the MC) or `twice_charged` (as many as from the charged one). `xi_shape`: `fit` (the Ξ of a wide pT bin spread as the function fitted to their spectrum) or `mc`. Read from `corrections_file`, also in the NoPhi blocks. Needs the Ξ among `associated_particles`, extrapolated, and the efficiencies of the Ξ and the Λ applied, here or online. See `DESIGN_NOTES.md` section 13, *The Λ feed-down*. |

**The π's n σ window is corrected exactly once.** When the π pairs were counted in the n σ window (the train record
says so), either the π map holds the window or `window_efficiency` is applied, never both and never neither; when they
were not, neither. Checked for every block that analyses reconstructed π, `"corrections": null` included:
- a π map applied here: its stamp, written by `mc_correction_task`, says whether it was counted with the window;
- a π map applied online: its CCDB path says it. Every map under `Users/s/scannito/Efficiencies/` was counted in
  |nσ| < 3; under `Users/s/scannito/EffMaps/`, where only `Macros/uploadToCCDB.py` writes, it was counted without the
  window (the script refuses a π map with the window or without the stamp); any other path stops the run, as not
  known. Its producer's selection (TOF rule and track cuts) cannot be compared with the pairs' (a warning);
- `window_efficiency`: its stamp must hold the window of the pairs and the selection of their producer (TOF rule and
  track cuts).

`particles` is required: `{}` when only the event loss is applied here, since an absent key could
equally be a block that replaced `corrections` and forgot its particles.
Every entry applies at least one correction, and the block as a whole at least one; an
unknown key in a particle entry (a misspelled `signal_loss`, say) stops the run instead of
being ignored.

No number is right in a bin of a correction map at or below zero, so `on_invalid_correction_bin` only
chooses what the run does about it. `warn` applies the map as it is and warns once per map, naming its
bins, in the end-of-run summary, and records the same in the provenance of the results: the cells an
efficiency or signal-loss map divides give no result (with the φ map, every particle of the classes it
applies to), and a multiplicity class with an event loss at zero is left without that correction. `stop`
stops the run at loading. It sits next to `corrections_file`, not in the block, so that it is set once in
the base settings. `"corrections": null` is how a
block that inherits corrections switches them off, since `inherits` cannot remove a key
(`CLAUDE.md`, *Configuration*). The file is a separate key so that a block for one year can
change it without repeating the corrections of its mode. A configuration still written with the keys
this block replaced (`apply_efficiency`, `active_corrections`, `apply_efficiency_to`,
`use_integrated_efficiency`, `input_efficiency_file`) stops at the missing `corrections`.

**The correction consumers.** The data blocks come in three kinds, all run with `eventSelectionType` 0 (sideband
subtraction) online:
- *offline efficiency*: φ and associated species corrected here, with the maps of the MC without trigger;
- *online efficiency*: the same maps applied online by the O2Physics task, `"corrections": null` here;
- *online efficiency NoPhi*: associated species only, efficiency online, signal loss and event loss here, from the
  `WTrigger` MC (`eventSelectionType` 1, events with a φ).

Only NoPhi applies signal loss and event loss. The table is in `DESIGN_NOTES.md` section 13, *Where the two sides
touch*.

**`correlation_wpdg_task`** — MC-closure variant reading PDG-matched pairs. The keys of `correlation_task` without
the purity stage (`apply_purity`, `input_dir_purity`, `purity_prefix`, `purity_key` in `associated_particles`), without `trigger_prefix`,
`run_mode` and `do_more_qa`, plus `is_pure_gen` (required). The triggers come from its own input (`phi/h3PhiData`, or
`phi/h3PhiMCClosureGen` with `is_pure_gen`), not from `phi_fit_task`; `projections_dir` is where it writes its
projection caches. It always builds the 1D engine, so `use_2d_engine: true` and `projection_cache: "signals"` are
refused at `Init`.

**Comparing two productions** — there is no task for it. The same quantity produced apart (the efficiency from
the general-purpose MC against the strangeness-injected one, two periods, 2023 against 2026) is divided by the
plots, on any two files and without re-running anything: the checked specifications
`PlotSpecs/examples/species_ratio_two_files_ratio.json` and `trend_two_files_ratio.json`, drawn as

```bash
build/phistrangeplot render PlotSpecs/examples/trend_two_files_ratio.json --file A.root --file B.root --out <base> [--table <file>]
```

(`PLOTS.md`). Before dividing, the two series are checked for comparability: the stamps of the directories they were
read from and their X axes (`PlotSeries::Compare`); the plot's `.root` keeps the ratio and the provenance of both
inputs. Until 7 November 2026 this was `comparison_task`, retired because the plots did the same with the same
check (`DESIGN_HISTORY.md`, *comparison_task retired*).

### The extrapolated yield

The extrapolated trends (and the species ratios built on them) take, per multiplicity
interval, the yield `SpectrumExtrapolator` computes: the **measured bins**, plus the fitted
model **only where there are no data**, below the first measured edge and above the last one,
as far as the `domain_range` of the species in the extrapolation configuration (widened, if
needed, to cover its `fit_range` and that of `high`). Its error is
the RMS of the toy ensemble, an error on that total. The model never replaces a measured bin;
a measured bin with a content but a non-positive error is left out of the yield, with a
warning that gives the amount. What changes the number between configurations is therefore the
extent of `domain_range` (with `[0, 10]`, the K0S and π yields include a model tail up to 10 GeV/c),
and the binning that decides where the data stop.

One fit serves both sides unless the node of the species has a `high` block: `model`, `fit_range` and
`params`, as in the node itself, all three required. The part above the last measured edge then comes
from that fit, and the main one serves the part below the first edge only. It is replaced whole by a
`bins` override, and `"high": null` there switches it off for that interval. The two sides are
constrained by different data, and one function fitted to both compromises between them: a Lévy-Tsallis
fitted to the π spectra describes neither end. The π default is therefore a blast-wave over all the
data (0.2-3.0 GeV/c), which does, with the two-fit configuration as the alternative (`DESIGN_NOTES.md`
section 6, where both are compared):

```json
"model": "LevyTsallis", "fit_range": [0.2, 1.0],
"params": {"n": [5.0, 2.0, 20.0], "T": [0.3, 0.05, 0.8], "norm": [1.5, 0.0, 1000.0]},
"high": {"model": "LevyTsallis", "fit_range": [1.0, 3.0],
         "params": {"n": [5.0, 2.0, 20.0], "T": [0.3, 0.05, 0.8], "norm": [1.5, 0.0, 1000.0]}}
```

Both curves are attached to the `_extended` spectrum, each drawn on its side of where the high fit
starts, the high one dashed.

### Cache and provenance

`projection_cache` says what the projection files (one per associated particle) give the run:

- `rebuild` reads the `THnSparse`, empties the section of the cache (`Extract1D` or `Extract2D`) and writes it again:
  the projections of every cell and, with `run_mode: "optimized"`, the final signals. The cache then holds exactly its
  last build. The section carries its own binning stamps and provenance, so another binning under the same
  `binning_name` replaces that section (`Extract1D` or `Extract2D`) and leaves the other as it was.
- `projections` reuses the projections instead of re-projecting the `THnSparse`, and runs the calculator. The cached
  histograms are named by interval, and each cache section also carries a *binning stamp* — an empty histogram whose axis is
  the binning it was built with. On reuse the stamp is compared with the current run and a mismatch is fatal before
  anything is read, naming the edge that differs.
- `signals` (`correlation_task` with `run_mode: "optimized"` only) goes further: it reads back the final signals of
  every cell and skips the calculator. Those signals already carry the mixed-event normalisation and the corrections,
  and nothing yet records which settings produced them: a run that changes `me_normalization`, `me_mult`,
  `apply_mixed_events` or `corrections` and reads them gets the previous run's numbers, with no error. Run once with
  `rebuild` and `run_mode: "optimized"` after changing any of them (`DESIGN_NOTES.md` section 5): `projections` opens
  the files read-only and does not write the signals. The same for signals cached before 2 January 2027, all made with
  `bins_at_zero` or `fit`.

### Train records

`Macros/downloadHYOutput.py` saves the configuration of each Hyperloop train next to its output
(`X.root` → `X.train.json`); a summed file gets a record listing its parts, which must have run alike and
share no runs. When an input has one, the framework checks it against what the block does:

- every device read ran in the Δy-vs-Δφ mode;
- a particle whose efficiency is applied online is not corrected here as well;
- the φ of the triggers was weighted online as the pairs were (`PhiWeightedOnline`, written by `phi_fit_task`);
- the φ fit integrated in the windows the pairs were split with;
- each purity was integrated in the window its species was kept in (`data_correction_task` takes the window from the record);
- the pion map was counted with the selection of the pion pairs;
- the φ and the associated particles were selected with one rapidity cut, which the correlation tasks take from the record
  to normalise the mixed event.

A mismatch stops the run. An input with no record is a warning, and none of this is checked for it. Two cases stop:
`data_correction_task`, since without the record the window of the pairs is not known, and the correlation tasks with
mixed events and `me_normalization` `bins_at_zero_corrected` or `area`, since the rapidity cut is not known. Each
record goes into the provenance of the results.

### Fit quality

`PhiFitTask` and `DataCorrectionTask` record every fit they run in a `TTree`, `{binning_name}/FitQuality` of their output
file, one row per fit: the cell (`section`, `binning` analysis or source, the intervals `multLow`/`multHigh` and
`ptLow`/`ptHigh`, the `fit_setup.bins` override that applied, the models it used, `sigModel` and `bkgModel`) and what the fit's result says (`counts` the likelihood saw, `status`,
`covQual`, `edm`, `minNll`, `numInvalidNLL`, `numFloating` (the parameters the fit floated, the k of an information
criterion: AIC = 2k + 2 `minNll` compares two models of one cell), `atLowerLimit` and `atUpperLimit`, the floating parameters within
1e-5 of their range from that limit, a yield at its lower one below one count, and `upperIsShape` and `lowerIsShape`,
the parameters whose model calls that limit a shape: a DSCB tail n at its upper limit is a tail as steep as an
exponential, a Bernstein coefficient at 0 a background that touches zero). `DoFit` fits every cell from several starts and keeps the best (`DESIGN_HISTORY.md`, *Several starts
per fit*): `start` is the one that won (`config`, `yields`, `staged`), `minNll` its likelihood without offset, and
`nllConfig` the one the `config` start reached, the fit as it was made before there were several starts. Raw facts,
from what the fit already records: recording them refits nothing and changes no number. A program that reads the
table back does it with `FitQualityRecorder::Read`, which binds the same list of columns the task writes
(`FitModelSelection/dump.cpp`).

```cpp
TFile f("Data_2024_Purity.root");
auto t = (TTree*)f.Get("MoreFullDifferential/FitQuality");
t->Scan("section:binning:ptLow:ptHigh:covQual:numInvalidNLL", "covQual<3 || numInvalidNLL>0");
t->Scan("section:multLow:ptLow:atLowerLimit", "section==\"xi\"");   // one line per parameter at its lower limit
```

`atLowerLimit` and `atUpperLimit` are lists, and `Scan` shows one line per element: a row with no parameter at a
limit has none and does not appear in a `Scan` that asks for that column. Leave it out to see every row, or ask for
`@atLowerLimit.size()`, one value per row.

The end-of-run summary gets one warning per section and binning that has flagged fits, with the count per flag:
an empty cell, `covQual < 3`, invalid likelihood evaluations, a parameter at its lower or upper limit (by name),
except at a limit its model calls a shape (`upperIsShape`, `lowerIsShape`). The `status` is
recorded and not flagged: with the fit as it is today most cells end with status 3, good and bad alike
(RooFitKnowledge, note 09).

---

## Map of `Codes/`

The headers are layered: nothing in a lower layer includes anything from a higher one.

### Foundation

| File | |
|---|---|
| `BinningUtils.h` | Bin edges, comparison and diff reports, mapping a target binning onto source bins. Depends only on `TAxis`, so diagnostic macros can share it. |
| `AnalysisConstants.h` | PDG masses and `GetMass`. |
| `AnalysisStructures.h` | The structs passed between tasks and calculators, in namespace `AnalysisStructures` (`LoadedMC`, `LoadedAssocData`, `FitConfig`, `ExtrapolationResult`, …). |
| `AnalysisSettings.h` | Global settings and binning resolution: reads the binning from an axis and verifies it against what the JSON declares. |

### Helpers

| File | |
|---|---|
| `RootIOHelpers.h` | `namespace RootIO` — opening files, fetching objects as `unique_ptr`, navigating and clearing directories, reading and writing binning stamps (and their names, one spelling for every file) and provenance (the functions find its directory themselves, below the directory they are given, usually the binning_name). |
| `RunEnvironment.h` | `namespace RunEnvironment` — timestamp, git commit, header fingerprint. Includes no ROOT, like `Logger.h` and `OpenRecord.h`, so it can be tested with a plain compiler. |
| `JsonConfigHelpers.h` | `namespace JsonConfig` — `Require*` and `Optional*` accessors, including `OptionalEnum`, whose table doubles as the error message; `RequireObjectOrNull` (null for "none") and `RequireKnownKeys`. |
| `HistogramUtils.h` | `namespace HistogramUtils` — integrals with errors, `THnSparse` projections, spectrum and trend construction, ratios, rebinning with compatibility checks. |
| `Logger.h` | `namespace Logger`: levels, one line format, and a summary of the run's warnings printed at the end. No dependencies. Every task and helper logs through it; the banners of `WorkflowManager` and `RunAnalysisChain` are the only direct output left. |
| `CanvasManager.h` | Canvas ownership and unique naming, ratio and grid layouts, ALICE styling, path-aware writing into the output files. Owned by tasks, never by data structures. |
| `IONames.h` | `namespace IONames` — every name one task writes and another looks up: the shared file names, the layout of `PhiAssocSpectra` (object names, directories, section names, the rule that recognises a species directory), the correction maps, trigger matrices and purity spectra, and the cell tags (`MultTag`, `CellTag`) they are built from, which are also the keys of the per-cell overrides. |
| `TrainConfig.h` | `namespace TrainConfig` — reads the train record next to an input and turns its options into the facts the checks use (*Train records*). |
| `OpenRecord.h` | `namespace OpenRecord` — the files each block opens, so that a block reading a file before its writer ran, or two groups of `--jobs` sharing one, stops the run. No ROOT. |

### Fitting and extrapolation

| File | |
|---|---|
| `DynamicRooFitter.h` | The only fitter, used by `PhiFitTask` and `DataCorrectionTask`. RooFit engine driven entirely by JSON: builds signal and background PDFs from names (`BkgSourav1/2`, `BkgMattia`, `Chebychev<n>`, `Bernstein<n>`, `RelBWKK`, `ErfStep`, …), owns every `RooAbsArg` it creates. |
| `SpectrumExtrapolator.h` | Extrapolates the unmeasured parts of a spectrum, below and above the measured bins within `domain_range`, and propagates the uncertainty (*The extrapolated yield*). Replaced the ALICE-standard `YieldMean` (now in `OldCodes/`) after reproducing it number for number. |
| `ExtrapolationModelFactory.h` | Builds the `TF1` model (Lévy–Tsallis, …) with its initial parameters. |
| `FitQualityRecorder.h` | The `FitQuality` tree of the two fit tasks and the one rule that flags a fit (*Fit quality*). |

### Configuration managers

| File | |
|---|---|
| `BaseConfigManager.h` | Loads a JSON document and holds the shared parameter parsing. |
| `FitConfigManager.h` | Per-particle, per-cell fit configuration. |
| `ExtrapConfigManager.h` | Per-particle extrapolation configuration, with per-bin overrides. |

### Calculators

| File | |
|---|---|
| `EfficiencyCalculator.h` | Efficiency, signal loss and their combination, as static methods over `LoadedMC`. Merges counts before dividing when a rebinning is requested. |
| `CorrelationCalculator.h` | Signal extraction from the sparses, by one of two engines (1D, or 2D with a bin-by-bin division): sideband subtraction, mixed-event normalisation (`bins_at_zero` or `fit`, in either engine), projection onto Δy, or Δφ with the 2D engine only. The projection cache is read and written here. |

### Tasks

| File | |
|---|---|
| `IAnalysisTask.h` | The interface: `GetName`, `Init`, `Run`, `Terminate`. |
| `WorkflowManager.h` | Reads the configuration, resolves `inherits`, matches names to the registry, runs and destroys each task in turn. |
| `MCCorrectionTask.h` | Corrections from MC. |
| `DataCorrectionTask.h` | Corrections from the data: purities from candidate-mass fits, the pion's ε_win. |
| `PhiFitTask.h` | Trigger yields from the φ peak. |
| `CorrelationTaskBase.h` | Everything shared by the two correlation tasks: corrections loading, binning resolution, spectra, trends, ratios, `Terminate`. |
| `CorrelationTask.h` | Correlations on data. |
| `CorrelationWPDGTask.h` | Correlations on PDG-matched MC, for closure. |

### Entry point

| File | |
|---|---|
| `RunAnalysisChain.h` | Builds and runs the workflow and returns a status. Shared by both entry points; free of ROOT globals. |
| `PhiStrangenessCorrelation.C` | Entry point for the ROOT interpreter. Translates the status into an exit code. |
| `main.cpp` | Entry point of the compiled binary (`../CMakeLists.txt`). Sets ROOT to batch mode. |
| `runAnalysis.sh` | Maps a keyword to a configuration, runs ROOT or the binary (`--compile`, rebuilding it if stale), one group (`--group`) or all of them in parallel (`--jobs`), logs, propagates the exit code. One run per checkout at a time. |

### Plots

They read the files the chain wrote; nothing in the chain depends on them except the summaries, which the tasks draw
through `PlotSummaries` at the end of `Terminate`. `PLOTS.md` explains each.

| File | |
|---|---|
| `PlotSeries.h` | `namespace PlotSeries` — a series found by meaning (spectrum, trend, species ratio, purity, correction map, or a foreign object) and the mass-fit canvases (`PhiFit`, `PurityFit`), with their origins and facts; the comparability check; the operations (`Ratio`, `Sum`, `Scale`, `Relative`); drawing, describing and saving a plot with its provenance; the catalog of a file. |
| `PlotDesigns.h` | `namespace PlotDesigns` — the recurring layouts (`Overlay`, `Grid`, `CompareWithRatio`, `JoinedPads`, `WithReference`, `FitGrid`), `Table`, `Run`, and the looks taken from facts (`ColourBy`, `ShapeBy`, `FillBy`). |
| `PlotSummaries.h` | `namespace PlotSummaries` — the summaries of `MCCorrectionTask`, `DataCorrectionTask` and the correlation tasks, drawn from a file of their kind. |
| `PlotSpec.h` | `namespace PlotSpec` — a plot as JSON: the schema, built from the tables that read it, and the reading of a specification into the components. |
| `phistrangeplot.cpp` | The command `build/phistrangeplot`: `summaries`, `list`, `schema`, `describe`, `render`. |

---

## Macros

Standalone, run with `root -l -b -q 'Macros/Name.C(args)'`. They are not part of the
chain and no task depends on them.

| File | |
|---|---|
| `CompareAxes.C` | Axis diagnostic: reports where two inputs disagree, edge by edge. |
| `ShowProvenance.C` | What produced the files in a directory — reads back the provenance records. |
| `CompareRootFiles.cpp` | Before/after check of a change that must not move any number: two ROOT files compared object by object, exactly (histograms, sparse, graphs, trees branch by branch, strings, plain `TNamed`; two NaN count as equal). What it cannot compare it lists as NOT COMPARED, and that fails the check. A compiled program, not a macro (build line in its header), so it does not need Cling. |
| `convertGraphHist.C` | `TGraphErrors` ↔ `TH1`, in either direction. Turns a pre-framework result into a histogram a comparison can divide by. |
| `copyTFileContent.C` | Recursive copy of a ROOT file, excluding chosen directories. |
| `TestProjections.C`, `esporta_fit.C` | Ad-hoc checks. |
| `uploadToCCDB.py` | Uploads to the CCDB the efficiency maps, as `HYConfigs/CCDB/h2EffMapsUpload.yaml` declares, and the mass peak maps, as `h2PeakMapsUpload.yaml` does, each with metadata saying where it comes from. The efficiencies go only under `Users/s/scannito/EffMaps/`, where the framework reads a π map as without the n σ window, and a π map counted with the window, or not saying, is refused. A mass peak map with a pT bin without a peak, or with pT edges other than those declared, is refused too: the task would stop on it. Dry run unless `--upload`. Needs PyROOT (on macOS: `export DYLD_LIBRARY_PATH=$ROOTSYS/lib`, then `python3 Macros/uploadToCCDB.py ...`). |
| `downloadHYOutput.py` | Downloads train outputs from Hyperloop with their train records (`.train.json`), and makes the summed files declared in a batch (`sum` entries) with theirs. |
| `exampleEffCalculator.py` | External reference: an ALICE tool that computes an efficiency and uploads it to the CCDB. Not used by the chain. |
| `runplot.sh` | Compiles a plot written in C++ on `PlotSeries.h` and `PlotDesigns.h` and runs it (`PLOTS.md`, section 11). |
| `plot_ask.py`, `plot_ask_test.py` | A plot asked in words: a local model (Ollama or llama.cpp) writes the specification, `phistrangeplot` checks and draws it; and the requests it is measured on (`PLOTS.md`, section 12). |
| `run_systematics.py` | Skeleton of the systematics driver — generates varied configurations and runs them. **Not usable as it stands**; see the Systematics note in `DESIGN_NOTES.md`. |

`convertGraphHist.C` deserves a note, because the assumption it carries is not
recoverable from the file. The graph's abscissa is generally a *different quantity* from
the histogram's axis — a mean multiplicity where the other has a percentile, or a bare
index — so which point belongs to which bin cannot be worked out from the numbers. It is
passed in as `binForPoint`, the target binning is copied from the new result, and the
table of what went where is printed on every run. A converter that guessed would be the
worst outcome available: it would place the points somewhere plausible, and the axis
check downstream would then be verifying a correspondence the converter had invented.

---

## Plots

A plot is composed from the components above, never written from scratch (`CLAUDE.md`, *Plots*): a task's
summaries redrawn from its file, a plot written as a specification, or asked in words to a local model. How, with
every command, is in `PLOTS.md` (the command `phistrangeplot`: section 9).

---

## Conventions

Histogram paths inside the O² output follow
`<base_path>/<dir_name>/h3<Name>MCGen`, `h4<Name>MCReco`, `h5Phi<Name>DataSignal` and
so on: the directory identifies the *pair* or the species, the histogram name carries
the species. That is why `dir_name` and `name` are separate keys.

Output files are organised as `<file>/<binning_name>/<section>/`, where the section is
`Fits`, `Summary`, `Extract1D` or `Extract2D` depending on what produced it. Inside a
correlation section the spectra file is laid out per species:

```
PhiAssocSpectra.root
└── MoreFullDifferential/
    ├── Extract1D/
    │   ├── Provenance/             config block, timestamp, git commit, header fingerprint, the train record of
    │   │                           each input, the fit/extrapolation configuration as it was read (the section's:
    │   │                           Extract1D and Extract2D are two runs; in the scheme before 15 December 2026)
    │   ├── K0S/
    │   │   ├── binning_ptAssoc     stamp: the associated-pT binning these objects mean
    │   │   ├── Applied/purity      what was applied to these spectra: the purity key, or "none"
    │   │   ├── Spectra/            one corrected spectrum per multiplicity interval
    │   │   └── Trends/             yields against multiplicity, measured and extrapolated
    │   ├── Xi/ …
    │   ├── Ratios/                 trends of one species over another
    │   └── h1NormalisationRelError relative uncertainty of the per-trigger normalisation, per multiplicity interval
    ├── binning_mult                stamp: the multiplicity binning
    └── binning_ptPhi               stamp: the trigger pT binning
```

The errors of the trends are statistical only. `h1NormalisationRelError` holds, per multiplicity
interval, the relative uncertainty of what every spectrum of that interval is divided by: the trigger
count from the φ fits (the trigger-pT bins in quadrature, the whole fit error: `QUESTIONS_FOR_EXPERTS.md`)
and the event-loss correction, in quadrature. Not the φ efficiency, which divides the pairs of each
trigger-pT bin as well and largely cancels. It is kept apart because it is common to everything with the
same triggers: it cancels in the ratios between species, and in a division of two files that share
the triggers, so it is added once, by whoever builds a total error.

Everything that carries a cell in its name names it by its **interval**, never by its
index: `_mult10-15`, `_ptPhi0.8-1`, `_pt1.2-1.6` (`BinningUtils::BinLabel`). A reader with
another binning then does not find the object, where an index would find it and read
another interval. The stamps stop such a run earlier and better: before anything is read,
naming the edge that differs and both values. They sit at the level whose binning they describe —
multiplicity and trigger pT are common to the scheme, the associated pT belongs to the
species — to be read by the plots, which compare two productions (branch `plots`); until they are on
main, nothing reads them.

The correlation tasks open this file `UPDATE` and clear only the subtree they own, since
another binning scheme or the other `Extract1D`/`Extract2D` may be sitting beside it. The
rule and its two alternatives are in `CLAUDE.md`.
