# Working on this repository

Offline analysis chain for φ–strangeness correlations in ALICE. Read `README.md`
for what it does and how it is laid out, and `DESIGN_NOTES.md` for what is decided
but not done. This file is only about how to work in it without breaking things.

## How to run it

```bash
cd Codes
./runAnalysis.sh mc pp               # default: interpreted, through ROOT/Cling
./runAnalysis.sh mc pp --compile     # compiled: the native binary build/phistrangeanalysis
./runAnalysis.sh mc pp --interpret   # the default, spelled out (-c and -i are the short forms)
```

`active_tasks` is divided into named groups (one per period in `data` and `purity`): `--group <name>` runs one,
`--jobs N` (`-j`, compiled) runs them all, N processes at a time, with everything of the run in
`Logs/run_<config>_<time>/` and one verdict at the end (README, *Groups and parallel runs*). **One run at a time per
checkout**: a second `runAnalysis.sh` stops while one is going (`lockf` on `Logs/.runAnalysis.lock`), so a second
terminal on the same checkout has to wait; use another sandbox.

Both modes run the same chain (`RunAnalysisChain.h`) and differ only in the entry
point: `PhiStrangenessCorrelation.C` for Cling, `main.cpp` for the binary. Either
needs ROOT 6.40 in the environment; the compiled one needs it for CMake too. Until alidist's
PR #6332 is merged that ROOT is built alone in `~/alice/sw640`:
`alienv -w ~/alice/sw640 enter ROOT/latest-o2` (*Cling constraints* for why 6.40).

- **Interpreted** has no build step. Its drawback is the one this file used to state
  as "the only compiler this project has": a header is checked only when a run loads
  it, so one that nobody has run since it was edited can hide errors until then (see
  *Cling constraints*).
- **Compiled** is the real compiler. Use it after changing headers: it checks every
  line, not just the ones a run happens to reach. The script builds through
  `Codes/build.sh`, which asks CMake whether the binary is stale and rebuilds only if
  it is. If the ROOT in the environment is not the one `build/` was configured with,
  it recreates `build/` first, which CMake would not do on its own. Two builds wait for
  each other, and a build of the analysis binary stops while a run, compiled or
  interpreted, is going on in the checkout (`Codes/lock.sh`). The build output goes to `Logs/build.log` and the
  screen gets one line; if the build fails it is shown and the analysis is not
  launched. To build without running: `Codes/build.sh`, or
  `Codes/build.sh phistrangeplot` for one target. Not a bare `cmake --build`, which
  does neither.

**The two modes write to the same files.** Output paths come from the JSON, not from
the mode, and so does `Logs/log_output_<config>.log`. Running one after the other
overwrites the first, and `mc` writes `Corrections/`, which the data runs read back.
Copy the output directory before comparing the modes.

Process-wide ROOT state (`gROOT->SetBatch`, `gSystem->Exit`) belongs to the two entry
points, not to `RunAnalysisChain.h`, which stays free of ROOT globals. The compiled
binary is not started with `-b` the way the macro is, so `main()` sets batch itself.

## The rule the whole framework is built on

**Binnings are read from the input files, never taken from the configuration.**
What the JSON declares is compared against what the file contains, and a mismatch
stops the run with the index and both values. `AnalysisSettings::ResolvePtBinning`
and `ResolveMultBinning` do both steps in one call.

This exists because objects are looked up by name across task boundaries, and a
name that carries a bin index means whatever the producer's binning said:
`..._multBin3`, as every name was until 23 October 2026, is found by a consumer
with a different binning, which then reads the wrong interval. Names now carry the
interval (`IONames::MultTag`, `CellTag`), so such an object is missing instead;
what is still addressed by index is the bins of the containers themselves (the
projections of the `THnSparse` and `TH3`, the trigger matrices). Every check in the
codebase is a version of closing that hole:

- `BinningUtils::RequireSameAxis` between containers that get divided
- binning stamps (`RootIO::WriteBinningStamp`) in files whose objects another task
  looks up, verified by `RequireMatchingBinningStamp` before anything is read
- `CorrelationTaskBase::VerifyTriggerAxes` between the trigger matrices and the
  associated-particle data
- real bin edges on the axes of anything that crosses a task boundary, instead of
  0..N counters — this is what makes the checks above possible at all

When you add something that crosses a task boundary, ask what happens if the two
sides disagree. If the answer is "wrong numbers, no error", that is the bug.

## Checks versus documentation

Two categories, deliberately different:

- **Checks throw.** Binning mismatches, incompatible axes, unknown enum values,
  missing required keys. They stop the run and the message says what to do about it
  (which key, which file, which production to re-run).
- **Provenance never throws.** `RootIO::WriteProvenance` records the merged config
  block, timestamp, git commit and a fingerprint of the headers. A path that moved
  is not a reason to fail a run that is otherwise fine.

Do not turn one into the other.

A third category sits between them: **diagnostics that must not stop the run but must
not be lost either**. `Logger::Warn` (`Logger.h`) prints the line and also counts it, and
`RunAnalysisChain` prints every distinct warning once, with its count, just before
the verdict. A warning that only scrolls past in a log of a million bytes is
effectively silent, which is the failure this framework is built against. Every task
and helper logs through it, so **new output goes through `Logger::`, not `std::cout` or
`std::cerr`**; the banners of `WorkflowManager` and `RunAnalysisChain` are the only
exception, being layout and not log lines. Choose the level by what the line means:
`Info` for progress, `Warn` for something that did not stop the run but that someone
should know (a default applied, a check weakened, an input missing), `Debug` for what only
whoever is investigating wants, `Error` for a failure the run goes on after. A line that
says the run is doing something other than what was asked is a `Warn` even when it is
printed calmly: that is what the end-of-run summary is for. Text that is not a literal
goes in as an argument (`Logger::Warn("{}", msg)`), never as the format string. The
format string is a `std::format_string`, checked against the arguments when the code is
compiled, in Cling as well: a `{:g}` on an integer does not build. Printing a `double` as
`cout` did needs `{:g}`: plain `{}` gives the shortest round-trip form and the digits change.

## Configuration

`JsonConfigHelpers.h` — never read a key with `HasMember` + `operator[]`. Three
layers, and the right one depends on what you already hold:

| | |
|---|---|
| `ToNumber`, `ToArray`, `ToString` | you have the value; interpret it and name it if it is wrong |
| `RequireMember`, `OptionalMember` | navigate by key, no opinion on the type |
| `Require*`, `Optional*`, `Try*` | key and type together, which is what tasks use |

The third layer differs only in what absence means: `Require*` is fatal, `Optional*`
takes the fallback you pass, `Try*` returns an empty optional and lets you decide.
Arrays and objects have no `Optional*` form — their views are not values, so there
is no fallback to hand over.

**Present with the wrong type is always fatal**, in every one of them, because
"silently ignored" is how a configuration lies to you.

Two more worth knowing: `ReadNumberArray` accepts `6.4` and `"6.4"` alike, because
both spellings appear in the configurations and a value copied from one key to
another must not change meaning; and `RequireEnum`/`OptionalEnum`/`ResolveEnum` build the
"Available: ..." message from the same table they match against, so it cannot go
stale.

Two for the cases the layers above do not cover, added with the `corrections` block
(`DESIGN_HISTORY.md`, *The corrections block*):

| | |
|---|---|
| `RequireObjectOrNull` | a feature a child block must be able to switch off: the key is required, `null` means none (see `inherits` below for why absence cannot). `ToObjectOrNull` is the same test on a value in hand, where absence means something else (`high` in a bin override of `extrapConfig.json`: absent keeps the default's) |
| `RequireKnownKeys` | a block whose whole set of keys is known: a misspelled key stops the run instead of being skipped |

Unknown keys are not rejected in general (`DESIGN_NOTES.md` section 5); `RequireKnownKeys`
closes that hole where it can. `RequireKnownKeys` is on every block whose set of keys is closed
**and has optional keys** (the nodes of `fitConfig.json` and `extrapConfig.json`, the entries
of the arrays of objects, `global_binning`, the entries of `corrections.particles`): a
misspelled optional key reads as "not written" and only a check of every key present
catches it. A new block of that kind gets it too. Where every key is required it adds
nothing, a typo already stops as a missing key, so it is left out (the top of `corrections`,
`acceptance_efficiency`). It does not fit where the keys are names
(`params`, `pt_binning`) nor the task blocks themselves. When you replace or rename a key, make the new one
required: a configuration that was not migrated then stops at the missing key, by name. Do not
add a check per old key (one was tried with the `corrections` block and removed): every rename
would leave one behind for ever. An old key left next to the new ones is the general case of an
unknown key, to be closed once by the key-recording reader of `DESIGN_NOTES.md` section 5.

Blocks resolve `inherits` recursively in `WorkflowManager::MergeTaskConfiguration`;
a key that looks absent in a block may well be inherited, so read a configuration
through the chain and not block by block.

The merge works at the top level only, and that has two consequences to design around:

- **A child can replace a key, never remove it.** The parent's keys are copied first and
  the child's overwrite them by name; there is no way to say "this key of my parent does
  not apply to me". So "off" must be a value, not an absence: `"corrections": null`
  (`JsonConfig::RequireObjectOrNull`).
  A design where switching something off means leaving a key out breaks the moment a
  parent declares it, and the child then silently does what the parent does.
- **A value is replaced whole.** An object or an array in the child replaces the
  parent's entirely; nothing is merged inside it. Good for a set that must be declared as
  a unit (a child that lists two particles gets two, not two plus the parent's), and the
  reason to keep apart, as separate top-level keys, what changes on different axes: a
  file that changes per year, next to settings that change per mode, lets the year block
  set the file alone.

**A key that changes a number is declared even when it equals the default.**
Provenance records `JsonConfig::Serialize(taskConfig)` — the merged block, so only
the keys the JSON actually contains. A run that leans on a C++ default leaves no
trace of which value was in force, and changing that default later silently
reinterprets every file already produced. `projection_axis` was spelled out in
`correlation_base_settings` for exactly this reason, at its default value, before it became required (30 October 2026);
`do_more_qa`, which changes no number, keeps its default.

One exception, the owner's (11 December 2026), so that the question is not reopened at every review: a default
derived from another declared value by a naming rule (the `dir_name` and `purity_key` of a species, from its `name`)
need not be written, provided a wrong value stops the run (a `dir_name` that is not in the file) or the task logs
the value it used (`purity_key`: `pi`, `pi_tpc` and `pi_tof` are all in one purity file). The rule above is for defaults that are choices (a
number, a method, a window), whose change would silently reinterpret the files already produced.

The converse holds too, and it is why the `dir_name` entries came out, and the
`trend_composition` key with them (its two values computed the same yield): a key that
changes no number is better absent, because it is one more copy of a rule to keep
aligned. The test is not "is it obvious" but "would a reader of the output need to
know it".

**The histogram paths follow O2Physics, and O2Physics has renamed some of them.**
The directories of the single-particle producers inside `AnalysisResults_*.root`
come from the online processing, and some of them have changed, so a path in a
configuration can be right for older files and wrong for newer ones. When a run or
a test stops because a histogram or directory is not found, do not guess the new
name and do not edit the configuration to fit: ask the owner for the current
strings.

## Physics that the code depends on

- **Efficiency and purity are ratios.** A coarser binning is obtained by merging
  the *counts* before dividing (`EfficiencyCalculator::RebinCountsIfRequested`), or
  by fitting the *merged* mass distribution (`DataCorrectionTask::CreatePuritySpectrum`).
  Never by rebinning the ratio: that sums efficiencies.
- Both ratios use `"B"` in `TH1::Divide` because the numerator counts a subset of
  the denominator.
- The normalisation uncertainty is 100% correlated across the bins of a spectrum,
  so it belongs at trend level, not per bin.
- **The uncertainty of an efficiency map is correlated in the same way.** Every entry
  that reads a map bin reads the same number, so the error of that bin moves all of them
  together: it adds linearly, not in quadrature. Summed per entry it is underestimated by
  √N (with ε = 0.50 ± 0.05 and 100 entries, 2 instead of 20 on a content of 200), and it
  is correlated across the Δφ/Δy bins it feeds. The O2Physics task still sums it per
  entry by default, as a temporary choice; see `DESIGN_NOTES.md` section 13.
- **An efficiency is applied online or here, never both, for a given particle.** The
  O2Physics task `phiStrangeCorrelation` can weight the pairs with the efficiency
  (`applyEfficiency`, `applyPhiEfficiency`); the framework applies it per pT cell
  (`acceptance_efficiency`). Different particles can be split between the two, because
  the pair weight factorises into 1/(ε_φ · ε_assoc). Checked when the input has its train
  configuration (`TrainConfig.h`, `CorrelationTaskBase::CheckOnlineCorrections`): both for one
  particle stops the run. The two are not equivalent even for one
  particle (online per candidate in multiplicity, pT and y; here an average per pT cell).
- **The correction consumers** (the owner, 28-29 November 2026; table in `DESIGN_NOTES.md` section 13, *Where the
  two sides touch*). Every data consumer of the correlation runs with `eventSelectionType` 0, the sideband
  subtraction. `eventSelectionType` 1 is only for the `WTrigger` MC trains, which measure signal loss and event loss
  in events with a φ; those are applied here, never online. The MC consumer without trigger gives the efficiencies.
  The three data consumers:
  - *offline efficiency*: efficiency here, for φ and associates;
  - *online efficiency*: efficiency online, for φ and associates;
  - *online efficiency NoPhi*: associates only, with the efficiency online from the same maps (never from `WTrigger`)
    and signal loss and event loss here from `WTrigger`.

  Only NoPhi applies signal loss and event loss. Confused twice in one day: do not reason it out again, read the table.
  In the configuration `corrections_file` is always the MC without trigger, and the `WTrigger` file is
  `wtrigger_corrections_file`, read for signal loss and event loss alone (9 December 2026).
- **A correction that cannot be computed is not a correction of 1.** A zero efficiency
  or a zero event-loss bin replaced by 1, or skipped, gives a number that is wrong and
  says nothing. At the very least it is counted and goes through `Logger::Warn`.

## Conventions

- Comments explain **why**, not what. Where one records a decision, it was argued
  through — read it before changing the line under it.
- A task names itself with `GetName()`, in log lines and in the context it passes to
  `RootIO` and `JsonConfig`, never with its class name written by hand: two spellings of
  one task in one log, and a shared base reporting the wrong derived task, are what that
  produced. A helper that is not a task names itself. `GetName()` returns the task's `kName`, the one spelling of its
  name, which is also its prefix in the registry of `WorkflowManager`.
- Exceptions start with `[FATAL]` (one `grep` finds them all); a detached histogram is
  `SetDirectory(0)`, ROOT's own idiom, the one its documentation and tutorials use (the
  user's choice, 18 October; everywhere else a null pointer is `nullptr`). An object read with
  `TDirectory::Get` is cast with `dynamic_cast` or read through `RootIO::GetUniqueOrThrow`,
  never `static_cast`: with the wrong class under the name, a `static_cast` gives a pointer
  that passes the null check and fails on first use.
- **A bin index says what it indexes and from where it counts.** The 0-based index of a binning is `multBin`,
  `ptPhiBin`, `ptAssocBin` (`ptBin` where the particle is generic), in loops as in signatures, and a loop over a
  binning is `for (int multBin : BinningUtils::BinIndices(multBinning))`. A ROOT bin, 1-based, is `bin` (`binX`,
  `binY`). The step from one to the other is written once, `BinningUtils::RootBin`, and taken through it:
  `BinRange::Single`, `AxisToCut::Bin`, `HistogramUtils::GetBinValueAndError` / `SetBinValueAndError`, or `RootBin` in
  a ROOT call. A bare `+ 1` on an index is the bug this rule was written against (agreed with the owner,
  28-29 October 2026); a `+ 1` on an edge index (`edges[index + 1]`, the upper edge) is not a bin.
- **An integral and its error come as a pair, from `HistogramUtils`**: `IntegralAndErrorWholeBins` (the range must fall
  on bin edges), `IntegralAndErrorFractional` (a range that does not come from the binning, the cut bins by their
  fraction) or `IntegralAndErrorInBins` (a TH3 or TH2 region already in ROOT bins). `TH1::IntegralAndError`, with its error by reference, stays inside them, never in the code of a task or of
  another helper (the owner's choice, 30 October 2026).
- **An empty histogram on a binning is made with `HistogramUtils::MakeHistogram`** (one binning, or two for a TH2), not
  with ROOT's constructor: it takes the number of bins from the edges, so the two cannot disagree, detaches the histogram
  and stops on a binning of less than two edges. ROOT's constructor stays for uniform axes, and in
  `RootIO::WriteBinningStamp`, which has its own check (the owner, 25 December 2026).
- **The names and layout of `PhiAssocSpectra` come from `IONames`**, in the task that writes
  them and in every reader: object names, the `Spectra`/`Trends`/`Ratios`
  directories, the section names. So do the other names one task writes and another looks up (the
  correction maps, the purity spectra) and the cell tags (`MultTag`, `CellTag`), which are also the
  keys of the per-cell overrides of `fitConfig.json` and `extrapConfig.json`. The binning stamps' names, the same in every file that carries
  one, come from `RootIO` (`kStampMult`, `kStampPtPhi`, `kStampPtAssoc`), and its provenance
  functions find the provenance directory themselves. One spelled by hand anywhere is a second
  copy of the rule.
- **A record kept next to the results takes the shape of its data.** A set of named facts is one `TNamed` per fact
  (the provenance); a table of rows with the same typed fields is a `TTree`, detached (`SetDirectory(0)`),
  filled in memory and written like a histogram (`FitQualityRecorder`, at `{binning_name}/FitQuality`); a number per
  cell that another task reads is a histogram with real edges, which `RequireSameAxis` can check; a yes/no fact that
  another task reads is a `TParameter<bool>`, a typed value and not a spelled one (`PhiWeightedOnline`, 14 November 2026). A table stores
  raw facts, never verdicts: the rule that judges them is one function. Decided on 21 October 2026, with both review
  agents, against moving every record to one form. `Macros/CompareRootFiles.cpp` compares all of them, and says
  NOT COMPARED for anything else instead of passing it.
- Prefer deriving over storing: if a member follows from other members, a
  constructor or an accessor should produce it (`AssocParticleConfig::mass`,
  `PurityFit::AnalysisBinning`).
- One namespace per helper header, in `PascalCase` and named after the file, without
  `Helpers` when the file has it: `BinningUtils`, `RootIO` (`RootIOHelpers.h`),
  `JsonConfig` (`JsonConfigHelpers.h`), `HistogramUtils`, `RunEnvironment`, `Logger`, `IONames`, `AnalysisStructures`, `TrainConfig`, `OpenRecord`.
  What a namespace keeps to itself goes in a nested `Detail`, capitalised like the rest. One public nested namespace
  exists, `JsonConfig::Dpl`: the values as DPL writes a task's options ("0"/"1", `key._M_elems[i]`), kept apart so
  that a key of the framework's own configuration is never read with them.
  Dedicated managers: `WorkflowManager`,
  `CanvasManager`, `BaseConfigManager`, `FitConfigManager`, `ExtrapConfigManager`.
- Tasks communicate through ROOT files, never in memory. `WorkflowManager` destroys
  each task right after `Terminate()`.
- **Decouple data from presentation**: Data structures (`LoadedMC`, `PurityFit`)
  hold strictly physics inputs and binnings, never graphics or canvases. Tasks
  (`MCCorrectionTask`, `DataCorrectionTask`, `CorrelationTaskBase`) own the presentation lifecycle via `CanvasManager`.
  A histogram that is written carries no style: what is drawn is a styled copy (`CanvasManager::DrawStyledCopy`).
- **ROOT's global lists know nothing about `TDirectory`.** `TCanvas` registers in
  one: two canvases with the same name alive at once collide even in different
  directories, which caused a segfault, so keep canvas names unique. `CanvasManager`
  centralizes canvas lifecycle, unique naming, layout factories (ratio pads, grids),
  path-aware hierarchical IO (`WriteAll(file)`), and safe IO/export. `TF1` registers in
  `gROOT->GetListOfFunctions()` the same way — an undeleted fit model created once per
  spectrum piles up objects under one name, which was half of the `SpectrumExtrapolator`
  clone bug. The rule generalises: when a ROOT class keeps itself in a global list, a
  unique name and a clear owner are not style.

## How a task opens the file it writes

Two regimes, and the choice is about **ownership of the file**, not about taste.
Opening mode and clearing are two separate decisions:

| | when | who |
|---|---|---|
| `RECREATE` | the whole file is this task's | the per-particle maps |
| `UPDATE` + `RootIO::ClearPath` | the file is shared; the owned subtree is rewritten from scratch | `CorrelationTask`, `CorrelationWPDGTask` (`PhiAssocSpectra.root`, and the projection caches when `projection_cache` is `"rebuild"`), `MCCorrectionTask` (`Corrections.root`), `PhiFitTask` (`PhiDataHistograms.root`), `DataCorrectionTask` (`Purity.root`); the last three own `{binning_name}`, so that two schemes coexist in one file |

`UPDATE` says "this file may hold things that are not mine" - another
`binning_name`, the other `Extract1D`/`Extract2D`. `ClearPath` says "and what IS
mine I rewrite from nothing". Without the second, a task whose output has changed
shape leaves both generations in the file and nothing says which is current; with
`RECREATE` instead of the pair, the siblings are destroyed along with the stale
objects.

The projection caches are rebuilt only when asked (`projection_cache: "rebuild"`): the
section is emptied at the end of `Init` and stamped, with its own binnings and
provenance, when the build is complete (`DESIGN_HISTORY.md`, *The projection cache
stamped per section*, for why they no longer refuse another binning).

A new task that writes into a file somebody else also writes into belongs in row two.

"Somebody else" is another run, never another block of the same run. Within one run a file has one writing block,
listed before every block that reads it, and `OpenOrThrow` stops the run otherwise (`OpenRecord.h`, the record of
the files each block opens). The check is per file, so two engines (`Extract1D`, `Extract2D`) sharing one
`PhiAssocSpectra.root` have to be two runs.

## Cling constraints

The framework runs on ROOT 6.40 (LLVM 22) since 5 December 2026, which lifted three constraints of 6.36. What
6.40 does instead was measured on that day (`DESIGN_HISTORY.md`, *ROOT 6.40*):

- `std::format` takes any format spec in Cling (`{:g}`, `{:.2f}`, `{:016x}`), and the format string is checked
  against the arguments when the code is loaded, as the compiler does. The local time is still `strftime`
  (`RunEnvironment::TimestampNow`, `Logger`): `std::format` reaches it only through `std::chrono::zoned_time`,
  which Apple's libc++ does not have.
- A `throw` through Cling's JIT code is caught. With 6.36 on macOS arm64 it ended in `terminate` unless the module
  happened to have a static initialiser ([ROOT #7541](https://github.com/root-project/root/issues/7541),
  [LLVM #49036](https://github.com/llvm/llvm-project/issues/49036)); the write-up, `root-issue-cling-eh/`, is in
  the git history (`54cb763`).
- The interpreted mode starts. With 6.36.10 it stopped while loading (`Failed to materialize symbols` on libc++
  symbols): ROOT against the system libc++, not the code.

Two constraints remain:

- C++20 is required beyond `std::format`: `emplace_back` on aggregates uses
  parenthesised aggregate initialisation (P0960). CMake takes the standard from
  ROOT (`ROOT_CXX_STANDARD`), so the binary and the headers agree with ROOT's.
- **Cling is not more lenient than the compiler, here.** Do not assume it is. The
  first compiled build found 14 errors in `CanvasManager.h`, and loading the previous
  version of that header in Cling reports the same two kinds: a nested struct with
  default member initialisers used as a default argument of a member of its
  enclosing class (`= YRangeOptions{}`, now `CanvasInfo::PadMargins` and
  `CanvasInfo::YRangeOptions`), and member overloads differing only in `static`. The
  header had simply not been run since it was edited. What the compiled build adds is
  that it checks everything, whether or not a run goes through it.

## Plots

A plot is composed from the components, never written from scratch (the owner, 3 November 2026, after 45 macros that
read no stamp, divided across binnings, skipped missing objects and drew NaN as 0). `PlotSeries.h` decides what is
read and how it is combined: a series is found by meaning (`Spectrum`, `Trend`, `SpeciesRatio`, `Purity`,
`CorrectionMap`; `Object` for a foreign file; `PhiFit` and `PurityFit` for the mass-fit canvases), with the names of
`IONames` and the binning stamps, and the operations are a closed list (`Ratio`, `Sum`, `Scale`, `Relative`) that
check comparability (the binning stamps, the axes) before they combine. Two productions are compared there too: there
is no comparison task (retired 7 November 2026). `PlotDesigns.h` holds the recurring layouts (`Overlay`, `Grid`,
`CompareWithRatio`, `JoinedPads`, `WithReference`, `FitGrid`) and `Table`. A composition chooses series, layout and
look (colours, markers, ranges, text, legend corners) and nothing else: as a specification (`PlotSpec.h`, drawn by
`build/phistrangeplot render`) or, for what a specification cannot say, in C++, compiled and run with
`Macros/runplot.sh`. `PlotSeries::Save` keeps the canvas with the series and their provenance.

When a request needs what the components do not provide (a new kind of series, an operation, a layout, a legend),
it is added to them first, with its check, review and verification, and only then used. Occasional compositions stay
out of the repository; a plot shown again and again becomes a recipe (`PlotSpecs/recipes/`), a design asked for again
and again a function of `PlotDesigns`.

`PLOTS.md` describes every component, the specification and the command `phistrangeplot`. The skill `plots`
(`.claude/skills/plots/SKILL.md`) is the procedure for a plot asked in a session.

## Do not touch without asking

- `OldCodes/YieldMean.h` — ALICE-standard code kept as received, no longer in the
  chain: `SpectrumExtrapolator` replaced it after reproducing it number for number.
  It stays because it is the only reference to repeat that comparison against. Its
  four known defects have been fixed and `DESIGN_HISTORY.md` records what they
  were, because syncing this file from upstream would bring them all back. Anything
  else in it stays as received.
- `BkgMattia` in `DynamicRooFitter.h` — an alternative background model that the
  current `fitConfig.json` does not select, not dead code.
- The commented-out lines that survived the cleanup are parked switches, not
  leftovers: the CCDB object naming in `MCCorrectionTask`, the debug canvas in
  `CorrelationTaskBase`. The old parameter limits of `ExtrapolationModelFactory` are a
  note above `ConfigureTF1` since their functions, without callers, were removed.

## Verify, do not assume

Where behaviour matters, it was measured and the measurement is in the comment —
see `HistogramUtils::RebinToTargetBinning`, which records what ROOT actually does
with the bins outside the target range. Keep doing that: a number in a comment
outlives an assertion in a chat.

## How a change is reviewed

A code change of more than about ten lines (comments and documentation not counted) is reviewed before it
is committed, by two agents, a fresh one each time, read-only, in parallel: `analysis-reviewer`
(`.claude/agents/analysis-reviewer.md`), against the checklist below, and `analysis-simplifier`
(`.claude/agents/analysis-simplifier.md`), with one question: can it be written more simply or more directly. Agreed with the owner on 19 October 2026, after a series of changes whose problems they had to point
out by hand: the same rule in two places, checks that could never fire, patches that would pile up with every
change of the same kind, a value derived and taken apart again, a structure that hid what the code did, a helper
re-implemented by hand. The reviewer's checklist is those, plus the conventions above. The second agent came on
20 October, after the owner found twice in a day what a review had passed as correct: a `string_view` parameter
turned straight back into a `std::string`, and constants that made every caller write `std::string(...)`.

- The brief is the diff (or the range, or the sandbox path) and one line on what the change is for, nothing more:
  not the author's account of how it was done or what was checked, which anchors the reviewer to the author's
  reading. What was checked goes in the report to the owner. A specific question may be added, never instead of
  the open review. The reviews run while the before/after check runs: they cost no waiting.
- Every finding is either fixed or answered with the reason it does not apply; the report to the owner says
  which, next to what was checked by running.
- Below the threshold (a rename, a comment, a one-line fix) no review: it would cost more than it finds.
- **A change planned in several steps is reviewed once, when every step is done**, on the whole diff, not step by
  step (the owner, 9 December 2026): a review of each intermediate state is redone at the next step, and the change
  never moves forward.
- **A design that brings in something new** (a ROOT class the framework has not used, a new kind of output, a new
  file) is put to both agents **before any code is written**, with a neutral brief: purpose, readers, candidates,
  the question; not the author's preference. The existing idiom is one of the candidates and not the default: what
  a broader change would cost is weighed against what it gives (the owner, 21 October 2026, on the fit-quality
  record, after both agents had answered first "what the framework already does").
