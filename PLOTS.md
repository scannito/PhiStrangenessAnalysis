# Plots: what is there, and how to use it

The plotting layer of the framework: what each part does, how a plot is made with it, and why it is made that way.
The decision behind it is in `DESIGN_NOTES.md` (*Plots: deterministic components, composed*, 3 November 2026), the
rule that keeps it in `CLAUDE.md` (*Plots*), what is left open in `DESIGN_NOTES.md` section 15. It was written on
the branch `plots` (3-4 November 2026) and brought to `main` piece by piece between 2 and 15 December 2026
(section 13).

Contents:

1. [Why](#1-why)
2. [The pieces at a glance](#2-the-pieces-at-a-glance)
3. [PlotSeries: finding and combining series](#3-plotseries-finding-and-combining-series)
4. [PlotDesigns: the layouts and the look](#4-plotdesigns-the-layouts-and-the-look)
5. [PlotSummaries: the tasks' summaries, drawn from the files](#5-plotsummaries-the-tasks-summaries-drawn-from-the-files)
6. [What the files record about themselves](#6-what-the-files-record-about-themselves)
7. [PlotSpec: a plot as data](#7-plotspec-a-plot-as-data)
8. [How the schema is made](#8-how-the-schema-is-made)
9. [The command `phistrangeplot`](#9-the-command-phistrangeplot)
10. [Examples and recipes](#10-examples-and-recipes)
11. [C++ compositions and `runplot.sh`](#11-c-compositions-and-runplotsh)
12. [Plots asked in words: `plot_ask.py` and a local model](#12-plots-asked-in-words-plot_askpy-and-a-local-model)
13. [How it came to main, and how it was verified](#13-how-it-came-to-main-and-how-it-was-verified)
14. [When something stops](#14-when-something-stops)

---

## 1. Why

Before this work, a plot asked for in words was a new ROOT macro written by Claude each time: 45 of them in
`~/alice/claude-sandbox/plots`, 100-150 lines each. None read a binning stamp, used `IONames` or checked an axis
before dividing; a missing object was skipped and a non-finite bin was drawn as 0. Several drove decisions without a
review. The summaries the tasks drew were another path again: canvases created empty in `Init`, found again by name
while computing, filled one class at a time, written at the end.

The rule now: **deterministic components decide what is read, what may be compared and how anything is computed;
whoever asks for a plot (a person, Claude or a local model) only composes them and chooses the cosmetics** (colours,
markers, ranges, legend places, text). A request that needs something the components do not do (a new kind of series,
an operation, a layout) adds it to them first, with its check, review and verification.

## 2. The pieces at a glance

| Piece | File | What it is |
|---|---|---|
| Names | `Codes/IONames.h` | every object, canvas, directory and record name a plot looks up |
| Series | `Codes/PlotSeries.h` | a histogram found by meaning, with its origins and facts; the comparability rule; the closed list of operations; drawing a set of series; saving a plot; the catalog of a file |
| Layouts | `Codes/PlotDesigns.h` | the six layouts, the looks taken from facts, legends of the look, `Table`, `Run` |
| Summaries | `Codes/PlotSummaries.h` | what the tasks draw at the end of `Terminate`, redrawn from any file of their kind |
| Records | `RootIO::WriteTable`, `IONames::k*` | what a file holds, written by the task that made it |
| Specification | `Codes/PlotSpec.h` | a plot as JSON: one schema that both checks a specification and is given to a model, and the reader |
| Command | `Codes/phistrangeplot.cpp`, target `phistrangeplot` | `summaries`, `list`, `schema`, `describe`, `render` |
| Examples, recipes | `PlotSpecs/examples/`, `PlotSpecs/recipes/` | solved cases for the model; the plots actually shown |
| Compositions | `Macros/runplot.sh` | compiles and runs a plot written in C++ on the components |
| Front end | `Macros/plot_ask.py`, `PlotSpecs/instructions.txt` | a local model (Ollama or llama.cpp) writes the specification |
| Test of the model | `Macros/plot_ask_test.py` | requests with what each must give |

Layering: `PlotSeries` uses `IONames`, `RootIO`, `BinningUtils`, `HistogramUtils`, `CanvasManager`;
`PlotDesigns` uses `PlotSeries`; `PlotSummaries` uses `PlotSeries` (and is the one plot header the tasks include);
`PlotSpec` uses `PlotDesigns` and `PlotSeries`; `phistrangeplot` uses all of them. Nothing in the chain's calculation
depends on any of them: they only read files.

## 3. PlotSeries: finding and combining series

### A series

```cpp
struct Series {
  std::shared_ptr<TH1> hist;      // detached, as read: a non-finite bin stays non-finite
  std::vector<Origin> origins;    // one when read, both operands' after Ratio or Sum
  std::string label;              // the legend's text when given; made from the facts otherwise
  std::vector<std::string> notes; // the operations done to it
  Facts facts;                    // kind, species, dy, mult, binning, in words
  Look look;                      // colour, marker, marker size, when chosen
  std::optional<OnX> x;           // pT or multiplicity: what its X axis is; none for a foreign object
};
```

`NonFiniteBins(s)` counts the bins whose content or error is not finite, from the histogram, whatever was done to it
(a count kept beside it would go stale with the next operation that forgot to recount); `Read` warns about them once.

An `Origin` keeps the file open (the stamps and the provenance are read from it), the file name, the object's path,
and the directories whose stamps describe it **by name** (the scheme, the species directories), found again in the
file when compared: a series keeps no `TDirectory*`, which would outlive its file if it travelled without it.

### The finders

Each builds the object's name forward with `IONames`, locates the scheme and section (`Where{scheme, section}`, an
empty one meaning "the only one in the file"), checks what can be checked, and reads the histogram detached.

| Finder | Reads |
|---|---|
| `Spectrum(file, species, dy, mult, kind, where)` | the pT spectrum of one class; `SpectrumKind::Extended` the same extended to pT = 0, its fitted curve attached |
| `Trend(file, species, dy, kind, where)` | the yield against multiplicity: `TrendKind::Measured`, `Extrapolated`, `ExtrapOverMeas` |
| `SpeciesRatio(file, num, den, dy, kind, where)` | the ratio of two species' yields as the task wrote it; each side a list of species, summed (`{"Lambda", "AntiLambda"}`) |
| `Purity(file, key, mult, binning, scheme)` | the purity of a purity key in one class, or in the union of the classes (asked for by its interval) |
| `CorrectionMap(file, particle, map, mult, binning, scheme)` | a correction map (`PlotSeries::kCorrectionMaps`: efficiency, signal loss, signal loss over event loss, window efficiency, primary fraction) in one class or in the union; the pion's window efficiency from data is in the purity file, the same call on that file |
| `PhiFit(file, mult, pt, scheme)` | a mass-fit canvas of `PhiFitTask`, its cell checked against the stamps; not a series: a `FitCanvas{canvas, origin, tag}` |
| `PurityFit(file, key, mult, pt, binning, scheme)` | the same for a purity key of `DataCorrectionTask`, its pT checked against the axis of the key's purity spectrum |
| `Object(file, path)` | anything in a file the framework did not write (a preliminary); no stamp, no facts |

What they refuse: an object that is not there (`ObjectNotInFile`, a `NotInFiles`: exit code 3), an object of another
class, a multiplicity interval that is not one of the file's (by the stamp's edges), a missing stamp or record, a |dy|
the section does not record, a |dy| with more than two decimals (the names hold two) (all `NotInFiles`, exit code 3),
and an ambiguous scheme or section (more than one and none named: exit code 1, listing them, because naming one fixes
it). `ObjectNotInFile` is the narrowest: the file was found at its scheme, section and class and the object is not in
it, which for a family a task writes only when asked means "not produced" (section 5).

### What a file holds

`Resolve(file, where)` (the empty names made explicit), `Sections`, `SpeciesIn`, `DeltaYLimits`, `SpeciesRatios` (the
label of a ratio is the Y title the task gave it, not recorded twice), `CorrectionParticles`, `PurityKeys`,
`MultEdges` and `Intervals(edges)` (the classes), `KindOf(file, scheme)` (corrections, purity, spectra or phi fits, by
what the scheme records: the particles, the purity keys, the sections, the phi pT stamp; not by the directories of
fits, which a purity file has too), and `ReadCatalog(file)`, all of these together.

`kCorrectionMaps` is the correction maps in words, one row per map (`IONames` spells their names): the map's name in a
specification, its fact in a legend, the titles of its summary canvases, and what `MCCorrectionTask` writes of it (at
the analysis binning, at the source binning, of the union alone), which its summary requires (`Presence`: always,
every one or none by the first, each where it could be computed). Those last three restate the writer: a change to what
the task writes is a change there. The name in a specification is its own, not derived from the legend's words, so
that rewording a legend does not rename a key of the saved specifications.

### Comparing and combining

- `Compare(a, b)`: the stamps of the directories the two were read from (mult and ptPhi of the scheme, ptAssoc of each
  species they share, `RootIO::CompareBinningStamps`), what was applied to the spectra of each species they share (every
  fact of their `Applied` directories, by key, through every origin of a combined series, section 6), and their X
  axes. It only says: what differs, what was
  applied differently (`appliedDiffers`), and what could not be checked (a record absent from a file written before
  it, a foreign file). `ComparedToFirst(series)` does it for a set.
- `RequireOneQuantityOnX(series)`: a spectrum (pT) and a trend (multiplicity) on one plot, or in one ratio, stop.
- `RequireCombinable(a, b)`: the X quantity, then `Compare`: a difference of binning stops; a stamp not checked, and
  what was applied differently, are warned. The second is not stopped because a ratio of spectra with and without a
  correction, or with two of its methods (`pi_tpc` and `pi_tof`), is how that correction is measured.
- `RequireSameApplied(series)`: where a composition says that its series must not differ in what was applied to them
  (a specification's `same_applied`), each against the first: a difference stops. For a comparison where a mix is never
  meant (`OldComparison`: a mix would read the purity as a difference between the procedures). A record absent from a
  file stays a warning.
- The operations, a closed list: `Ratio(a, b, divideOption)` (the option stated, never guessed: `""` for independent
  samples, `"B"` when the numerator is a subset of the denominator), `Sum(a, b)`, `Scale(a, factor)`, `Relative(a)`
  (each bin 1, its error the relative one: a systematic band on a ratio pad; a bin of content 0 becomes non-finite).
  A ratio keeps both origins and its notes say what was divided by what; it is labelled "numerator / denominator"
  when the operands have labels.

### Drawing and keeping

- `Draw(series, option)`: each series as a styled copy, the first without SAME; what they disagree on warned once;
  a non-finite bin left empty in the copy (the series keeps it), and refused with an option that would draw it at 0
  (allowed: `E`, `E1`, `P`, and no option on a histogram with errors, which ROOT draws as `E`); no statistics box; a
  curve attached to a series drawn in the series' colour (the task writes the curve with its line style only, which
  says which fit it is).
- `Describe(series, inputs)`: each input that is not a series (a fit canvas), each series, where it comes from (with
  when and from which commit it was produced, from the nearest provenance above it, its section's for a spectra file
  written since 15 December 2026 and its scheme's otherwise: a plot says how current its inputs are), what was done to
  it, what the series disagree on.
- `AutoLabels(series)`: the legend from the facts: what the series share as a header, what tells each apart as its
  label, file names cut to the words that differ.
- `Save(canvas, outBase, series, inputs, recipe, facts)`: `outBase.pdf`, `.png` and `.root` with the canvas, a copy of
  each series as computed (`Objects/series<i>`) and the provenance: the recipe, when, the commit and the header
  fingerprint of the code that drew it, the input files' provenance per origin, and any facts given (a note).
  `RequireReplaceablePlot` refuses to replace a file the plots did not write, or one open as an input, and returns the
  previous plot open (the summaries read what they wrote last from it); `CreatePlotFile` writes the new one, and
  `OpenPlotFile` is the two together.

## 4. PlotDesigns: the layouts and the look

### The parameters

- `Frame`: width, height, font (pixel fonts, 43), text size in pixels, draw option, the legend's corners
  (`Corners{x1, y1, x2, y2, columns}`), and the ALICE label (status and collision system together, or none: the
  system is not in the files). The title, the notes and the ALICE label are written from the pad's top left corner, as
  long as they are; a legend (the automatic one or a key) whose box a line of them reaches into is moved down below that
  line, its size kept, and again below the next if it then covers it (`Detail::BelowText`), since only when both are
  drawn can the two be known to meet; a legend pushed under the frame is drawn there and warned about.
- `Panel`: the series; title, X and Y titles; Y range (`AnalysisStructures::Range`) or the rule for the automatic one (`zeroBaseline`, `headroom`);
  log Y; the automatic legend on or off, and its header (`legendHeader`, in place of what the series share);
  `keys` (legends of the look); `notes` (lines under the title); a `band` (a systematic uncertainty drawn behind the
  series).
- `Key{fact, shows, where, text}`: a legend that says what the colour (`Shows::Color`) or the filling
  (`Shows::Fill`) means, by one fact. Its entries are derived from the series as drawn: a value drawn in two colours,
  or a colour standing for two values, stops the plot instead of mislabelling it.
- `RatioPad{divideOption, range, title, grid}`: how the ratio pad of `CompareWithRatio` and `WithReference` divides
  and looks.

### The layouts

Each returns `Drawn{canvas, series, inputs}`: every series drawn (the ratios too), for `Save` and `Table`, and where
what is not a series was read (the fit canvases), so that `Save` records it too.

| Design | What it draws |
|---|---|
| `Overlay(canvases, name, panel, frame)` | every series on one pad |
| `Grid(canvases, name, panels, nCols, frame)` | panels in a grid, row by row |
| `CompareWithRatio(canvases, name, panel, reference, ratioPad, frame, ratioBand)` | the series on top, the ratio of each to the reference below |
| `JoinedPads(canvases, name, panels, yRange, frame)` | panels side by side, joined, one Y axis and one range (given, or the union of the pads' own); `CanvasManager::CreateJoinedPads` |
| `WithReference(canvases, name, panel, reference, systematic, ratioPad, frame)` | the series against a foreign reference, its systematic as a band, the ratios below with the systematic again, relative, around 1 |
| `FitGrid(canvases, name, pads, nCols, frame)` | mass-fit canvases already in a file (`FitPad{fit, label}`, the fits found by the caller with `PhiFit` or `PurityFit`: `PlotDesigns` reads no file) |

`Table(series)` gives the values bin by bin, the series on one X axis. `Run(body)` wraps a composition's `main`: batch
mode, the summary of the warnings at the end, done or failed (`Logger::PrintSummary`, as the chain prints it: every
distinct warning once, with its count; on the standard error, where the warning lines go, since the standard output of
`list` and `schema` is a document), and exit code 0 done, 1 refused or failed, 3 not in the files.

### Looks from facts

`ColourBy`, `ShapeBy` and `FillBy` give the series that share the value of a fact the same colour, shape or filling.
Each takes any range of series that can be gone through twice and changed in place (the concept `SeriesRange`: a vector,
or the series of several panels joined) or the panels of a design. Given the
panels, they number the values over all of them, so one value has one look in every pad and a
key drawn in one pad holds for the others. They do not depend on the order they are called in, refuse a look given by
hand (a colour; a marker outside the shapes, `PlotSeries::kShapes`), refuse more values than they can say (a palette
with fewer colours than values, more than seven shapes, more than two fillings), and draw diamonds larger.
`FactValues(series, fact)` is the one rule for "the values of a fact, in the order the series bring them", used by the
looks, by the keys and by a specification's key labels.

## 5. PlotSummaries: the tasks' summaries, drawn from the files

The canvases each task writes into its own file, drawn by library functions from that file:

| Function | Task | Canvases |
|---|---|---|
| `MCCorrections(canvases, file, scheme)` | `MCCorrectionTask` | per particle and map (`PlotSeries::kCorrectionMaps`), at the analysis and, with `rebinning_pt`, the source binning: the classes, then their union in black; the primary fraction has its union only |
| `DataCorrections(canvases, file, scheme)` | `DataCorrectionTask` | per purity key and binning, and the pion's window efficiency from data: the classes, then their union in black |
| `Correlations(canvases, file, scheme, section)` | the correlation tasks | per species: spectra per \|dy\| (log scale), extended spectra with their curves, measured and extrapolated trends and their ratio; the species ratios |

What must be in the file is said per family: a family the task always writes is required, so a wrong name stops; one
written only when asked (the source binning, the extrapolation) is looked up once and then required whole. Each task
calls, at the end of `Terminate`, after closing its file:

```cpp
PlotSummaries::WriteInto(fileName, GetName(), {globalCfgs.binningName});   // {scheme, section} for a correlation task
```

`OfFile(canvases, file, where)` draws whichever summaries a file has (by `KindOf`); `Save` keeps them for a reader
(`phistrangeplot summaries`).

## 6. What the files record about themselves

So that a file can be read with no configuration (by the summaries and by `list`), the tasks write what it holds, as
small tables (`RootIO::WriteTable`: a detached `TTree`, one row per entry and one typed branch per column, which
`CompareRootFiles` compares; an empty table means "none", an absent one "written before the record existed"):

| Record | Where | Written by | Columns |
|---|---|---|---|
| `particles` | `{scheme}` of the corrections file | `MCCorrectionTask` | particle |
| `purity_keys` | `{scheme}` of the purity file | `DataCorrectionTask` | purity_key |
| `deltaY_limits` | `{scheme}/{section}` of a spectra file | the correlation tasks | dy (a number) |
| `species_ratios` | `{scheme}/{section}` of a spectra file | the correlation tasks | numerator, denominator (each a list of species) |

And one record that is not a table, read by `Compare`: what was applied to the spectra of a species, a directory
`Applied` in each species directory of a spectra file (`{scheme}/{section}/{species}/Applied`, `IONames::kAppliedDir`),
one `TNamed` per correction (`RootIO::WriteFacts`). Today two: `purity`, the purity key the task multiplied the
spectra by, and `feed_down`, the two choices the Λ from Ξ decays were subtracted with; `none` where not applied. The key, not the production of `Purity.root`: two productions corrected with `pi_tpc` from two
fits compare equal (recording the production would make every comparison of two periods differ). Written by `CorrelationTaskBase` from the hook that applied it, so it says what was done and not
what the configuration asked; a further correction is one more fact there, and `Compare` reads every fact by key.
Files written before 15 December 2026 lack it: their comparison is not checked, and says so. The provenance of a
spectra file is its section's since that day (`{scheme}/{section}/Provenance`): the two sections are two runs.

Each table is one value in `IONames` (`Table<...>`), its descriptor carrying the types of its columns with its name,
its columns and the task to re-run when it is missing; `RootIO::WriteTable` and `ReadTable` take the descriptor. The
phi fit file has no table: it is told by its phi pT stamp, and its binnings are stamped (`binning_mult`, `binning_ptPhi`),
which gives `list` the cells of its fits. A file produced before these records is refused by `list` and `summaries`
with the task to re-run; nothing falls back to parsing names.

## 7. PlotSpec: a plot as data

A specification is a JSON object: one design and what it draws, in the same vocabulary as a C++ composition. Every
specification is checked against the schema (section 8) before it is read, and the same schema is given to a model.

### The designs

```json
{"design": "overlay", "series": [...], ...panel keys..., ...looks..., ...frame keys...}
{"design": "compare_with_ratio", "series": [two or more], "divide_option": "", "reference": 0, "ratio_range": [lo, hi], "ratio_title": "...", "ratio_grid": true}
{"design": "with_reference", "series": [...], "reference_object": {"file": "...", "path": "..."}, "systematic": {...}, "divide_option": ""}
{"design": "grid", "n_cols": 3, "panels": [{"series": [...], ...panel keys...}, ...]}
{"design": "joined_pads", "panels": [two or more], "y_range": [lo, hi]}
{"design": "fit_grid", "file": "...", "purity_key": "k0s", "n_cols": 3, "cells": [{"mult": [15, 20], "pt": [0.8, 1.2]}]}
```

Panel keys: `title`, `x_title`, `y_title`, `y_range` (not in a joined panel: the range is the design's), `log_y`,
`zero_baseline`, `headroom`, `legend`, `legend_header`, `keys`, `notes`. Looks (at the top of every design but the fit
grid, over all its panels): `color_by`, `shape_by`, `fill_by`, `colors`. Frame: `width`, `height`, `text_px`,
`draw_option`, `legend_box`, `legend_columns`. Checks: `same_applied` (`RequireSameApplied`; false when absent).
`fit_grid` without `purity_key` shows the phi's fits; a `binning` needs a
`purity_key` (the phi's fits have one binning).

### The series

```json
{"of": "spectrum", "file": "...", "species": "K0S", "dy": 1.0, "mult": [0, 1], "extended": false}
{"of": "trend", "file": "...", "species": "K0S", "dy": "all", "trend": "measured"}
{"of": "species_ratio", "file": "...", "numerator": ["Lambda", "AntiLambda"], "denominator": "Pi", "dy": [1.0, 0.5], "trend": "extrapolated"}
{"of": "purity", "file": "...", "purity_key": "omega", "mult": "all", "binning": "analysis"}
{"of": "correction_map", "file": "...", "particle": "K0S", "map": "efficiency", "mult": [0, 100]}
```

- A side of a species ratio is one species (`"Pi"`) or a list of species summed (`["Lambda", "AntiLambda"]`), as the
  catalog's `species_ratios` list them; `ReadSide` reads both spellings.
- `extended` is a boolean in the specification and `SpectrumKind` in C++: the measured spectrum, or the same extended
  to pT = 0 with its fitted curve.
- The union of the classes, which purity and corrections files hold, is asked for by its interval (`mult_union` in
  the catalog); `"all"` is the classes.
- Every series may also take `scheme`, `section` (spectra files), `label`, `color`, `marker`, `marker_size`.
- `dy` and `mult` take one value, a list, or `"all"` (every value the file records): one entry is then a set of series,
  classes outer and |dy| inner, and a label given to a set is followed by what tells each series apart.

### Looks and keys in a specification

```json
"color_by": "dy", "colors": [633, 601, 418], "shape_by": "dy", "fill_by": "trend",
"keys": [{"fact": "dy", "shows": "color", "box": [0.03, 0.79, 0.97, 0.86], "columns": 3, "labels": ["|#Deltay| < 1", "|#Deltay| < 0.5", "|#Deltay| < 0.1"]}]
```

A fact is named as `PlotSeries` names it (`kind`, `species`, `dy`, `mult`, `binning`) or by the series key that gives
it alone (`trend` and `map` give the kind, `purity_key` and `particle` the species): `"color_by": "trend"` and
`"color_by": "kind"` do the same. `labels` go by position: one per value, in the order the pad's series bring them; a
wrong count stops. `colors` needs `color_by`.

### How a specification is read and drawn

```json
{"design": "compare_with_ratio", "divide_option": "B",
 "series": [{"of": "correction_map", "file": "...Corrections.root", "particle": "Pi", "map": "efficiency", "mult": "all"}]}
```

1. `Parse` checks it against the schema.
2. `Draw` finds `compare_with_ratio` in `DesignForms` and calls its `draw`.
3. That calls `ReadPanels` → `ReadPanel` → `ReadSeries` for each entry. `ReadSeries` finds `correction_map` in
   `SeriesForms`; `MultValues` expands `"all"` into the file's classes, and for each the form's `read` calls
   `PlotSeries::CorrectionMap(...)`.
4. `ApplyLooks` and `ReadRatioPad` complete it, and `PlotDesigns::CompareWithRatio(...)` draws.

What the schema cannot say, the components refuse when the series are read and drawn (an object not in the file, a
mix of pT and multiplicity, a filling of three values).

### `WithFiles`

`PlotSpec::WithFiles(text, origin, files)` replaces the files a specification names (every `file` key, at any depth,
in the order they first appear) one for one; two keys naming one file take the same replacement. It leaves out the
words written for the files it named (the series' `label`, `title`, `ratio_title`, `notes`, `legend_header`), which
would describe the new files wrongly ("offline" on a file that is not), and says so; the legend then comes from
`AutoLabels`. What `--file` does (section 9).

## 8. How the schema is made

### What a JSON Schema is

A JSON Schema is a JSON document that says what another JSON document may contain: for each object, the keys it
takes, the type of each value, the values allowed, which keys are required. A small one:

```json
{"type": "object", "additionalProperties": false, "required": ["file", "species"],
 "properties": {"file": {"type": "string"},
                "species": {"type": "string"},
                "trend": {"enum": ["measured", "extrapolated", "extrap_over_meas"]},
                "series": {"type": "array", "minItems": 2}}}
```

- `required`: the keys that must be there;
- `enum`: the only values allowed;
- `additionalProperties: false`: any key not listed is refused, so a misspelled optional key (`"colour"`) stops
  instead of being skipped;
- `minItems`: the fewest entries an array may have;
- `oneOf`: the value must match exactly one of several alternatives;
- `$ref`: "the schema written under this name in the definitions", so that a rule shared by several objects is
  written once;
- `dependencies`: a key that needs another (`colors` needs `color_by`).

rapidjson's validator (`rapidjson/schema.h`, draft 04) checks a document against it.

### Generated, not written

The schema is **not a file**. `PlotSpec::Schema()` builds it in memory from the C++ tables the reader dispatches
through, once, at the first call:

- it is the output of `Schema()`;
- it is an input of the validator, with the specification, in `Parse`;
- it is what `phistrangeplot schema` prints, for whoever writes a specification, a person or a model.

A schema written by hand next to the code would be a second copy of the rules and would drift from the reader: it
would let through what the reader cannot read, or refuse what it can. Built from the tables the reader dispatches
through, the two cannot disagree. For the same reason every key is named once (the `k...` constants of `PlotSpec.h`),
for the schema, the reader and the catalog alike.

### The bricks

- **`KeySchema{name, schema}`**: a key and the schema of its value as JSON text, the brick the schema is built of.
  `{kPurityKey, R"({"type": "string"})"}` becomes `"purity_key": {"type": "string"}` among an object's properties.
- **`Ref(name)`**: a key whose rule is written once in the definitions, under its own name.
  `Ref(kMult)` is `{"mult", R"({"$ref": "#/definitions/mult"})"}`: the rule of `mult` (an interval, a list of them, or
  `"all"`) is in one place, though the spectrum, the purity and the correction map all take it. `Refs(keys)` does it
  for a list, `Joined(a, b)` concatenates two lists.
- **`EnumList(names)`**: a list of names as `"a", "b", "c"`, which `{"enum": [...]}` around it makes the values
  allowed. The values come from the tables (`kTrendKinds`, `kBinnings`, `Maps()`, `FactNames()`, ...), the same the
  reader resolves through (`Resolve`, by `JsonConfig::ResolveEnum`, whose "Available: ..." message is built from the
  same table): a value the schema allows is one the reader knows.
- **The tables**: `kTrendKinds`, `kBinnings`, `kDrawOptions`, `kDivideOptions`, `kShowsNames`; `Maps()` (the
  correction maps by their keys in `PlotSeries::kCorrectionMaps`, a view of name and map, so a new map needs no line
  here);
  `FactNames()` (`PlotSeries::kFacts` copied, then four aliases: `trend`, `map` for the kind, `purity_key`, `particle`
  for the species). The last two are built by a lambda called at once into a local static: a `const` table built once,
  at the first call.
- **`ObjectSchema(keys, required, dependencies)`**: an object of the schema, which refuses any key not listed. It stops
  **when it is built** if it requires, or names in a dependency, a key it does not take: such a schema would demand a
  key that `additionalProperties` refuses, no specification could pass, and nothing would say why.
- **`Form(discriminator, value, description, keys, required, dependencies)`**: one alternative of a `oneOf`, an
  `ObjectSchema` with one more key, the discriminator (`of` for a series, `design` for a design), which takes one value
  only. A form is a kind of object among several; an `ObjectSchema` is any object.
- **The keys of each level**: `SeriesValueKeys`, `PanelValueKeys`, `LookValueKeys`, `FrameValueKeys`,
  `RatioValueKeys`, with their defaults read from the structures that apply them (`Panel`, `Frame`, `RatioPad`), so
  that a description cannot state a default the code does not use. `SharedKeys()` is all of them, written once in the
  definitions.
- **`PanelKeys(minSeries, withYRange)`**: the keys of a panel: its `series`, at least `minSeries` of them
  (`compare_with_ratio` needs 2: one is divided by the other), the panel's own keys, and `y_range` unless the range is
  the design's (`joined_pads`).
- **`FormDefinitions()`**: the structural definitions, prefixed `form_` so that no key's name can take their place:
  `form_series` (the `oneOf` of the series forms), `form_panel`, `form_joined_panel`, `form_object`, `form_fact`,
  `form_key`. The `oneOf` of the designs is at the top of the schema (`Schema()`).

### One table for the schema and the reader

`SeriesForms()` has one row per form of series, `DesignForms()` one per design. Each row carries its keys for the
schema **and** how it is read or drawn: `SeriesForm::read`, `DesignForm::draw`. The reader finds the row by its `of` or
`design` and calls it (`form->read(object, file, where, dy, mult)`): no `switch` on the form, and a form the schema lets
through is one the reader handles.

`read` has the type `Read`, a pointer to a function, not a `std::function`: every form's reader is a lambda that
captures nothing, which converts to that pointer by itself, so there is no state to carry and nothing to allocate. Its
arguments: the series' object in the specification, its file, where in it (scheme and section), and the one |dy| and
the one class of the series when its form has them (`std::nullopt` when it has not: a purity has no |dy|, a trend no
class). A specification may give a set of either; the reader resolves the set and calls `read` once per value. An
argument a form does not use is left unnamed in its lambda.

### When a specification is refused: `Explain`

rapidjson's validator says only which keyword failed, where in the specification (a JSON pointer) and where in the
schema. `Explain` turns that into what to change:

| keyword | message |
|---|---|
| `additionalProperties` | `/series/0: unknown key 'trend'; the object takes of, file, ... ('trend' belongs to a series of: trend, species_ratio)` |
| `required` | `/series/0: missing mult` |
| `dependencies` | `/: 'colors' needs 'color_by'` |
| `enum` | `/series/0/trend: not one of ["measured","extrapolated","extrap_over_meas"]` |
| `minItems` | `/series: needs at least 2 entries` |
| `oneOf`, an object | explained by the form its `design` or `of` names (a misspelled key three levels down is reported there, not as "fails oneOf" at the top), or `matches none of the forms (design overlay, ...)` |
| `oneOf`, a key of several shapes | the key's own description (`/series/0/dy: The |Delta y| limit, ...`) |

`Parse(text, origin)` stops with `[FATAL] PlotSpec: '<origin>' is not a valid specification: <why>.`

## 9. The command `phistrangeplot`

Built with the chain, or alone: `Codes/build.sh phistrangeplot` (CLAUDE.md, *How to run it*). Run from the
repository root, so that the relative paths of the examples and recipes resolve. It refuses to run older than any file
of `Codes/` (it would record the tree's commit and fingerprint as its own).

```bash
# the standard summaries of a file, redrawn with no task (into summaries/<file stem>_<scheme>[_<section>]/)
build/phistrangeplot summaries DataFile/pp/DeltaY/Purities/Data_2026_LowIRae_epswin_Purity.root --out summaries

# what files hold (JSON, in the specification's keys; nothing else on the standard output)
build/phistrangeplot list DataFile/pp/DeltaY/FinalResults/Data_OfflineEff_2026_LowIRae_epswin_PhiAssocSpectra.root

# what a specification may say
build/phistrangeplot schema

# what a specification resolves to, without drawing (every verb ends with the summary of the warnings, on stderr)
build/phistrangeplot describe my.spec.json

# a recipe or an example on other files: the files it names, in the order they first appear, replaced one for one;
# the specification so made is the plot's recipe. This is how two productions are compared.
build/phistrangeplot render PlotSpecs/examples/trend_two_files_ratio.json --file A.root --file B.root --out Plots/a_vs_b

# the plot: my_plot.pdf, .png and .root, the specification as its recipe, the note as a fact of its own
build/phistrangeplot render my.spec.json --out Plots/my_plot --alice "Work in progress" --system "pp, #sqrt{#it{s}} = 13.6 TeV" --note "for the 15 Dec meeting"

# and the values it drew, bin by bin, the ratios included (the series must share their X axis)
build/phistrangeplot render my.spec.json --out Plots/my_plot --table Plots/my_plot.txt
```

Exit codes: 0 done, 1 refused or failed (the message says why), 2 wrong use, 3 not in the files.

## 10. Examples and recipes

Two directories of specifications, with different readers:

- **`PlotSpecs/examples/`** are for the model of `plot_ask.py` (section 12): the solved cases it is shown, next to the
  schema and the catalog, so that it writes a specification by imitation. They were chosen on the requests it got
  wrong while it was tuned (November 2026), not to cover every form: only spectra files, `overlay` and
  `compare_with_ratio`. Changing them changes what the model sees, and the model must be measured again
  (`plot_ask_test.py`), which describes every example first: an example the schema no longer accepts would teach the
  model a specification the program refuses.
- **`PlotSpecs/recipes/`** are the plots actually shown: each class of the efficiency, the window efficiency from data
  and from MC, the purity, the signal loss and the signal loss over event loss, against 0-100% with the ratio pad (the
  layout of the 2 and 15 December 2026 plots). The model does not read them. A recipe is drawn again on a new
  production with `--file`; the particle or the purity key is changed in the recipe itself.

Both name the 2026 _epswin productions by paths relative to the repository root, and were checked by rendering every
one of them from the sandbox `sb-puritykey`, whose `DataFile/` has the same layout.

One more specification lives outside `PlotSpecs/`, with what draws it: `OldComparison/preliminary.json`, the 2024 K0S/π
ratio of the three efficiency procedures against the 2024 preliminary (`with_reference`), drawn by
`OldComparison/run.sh` (its README).

## 11. C++ compositions and `runplot.sh`

What a specification cannot say (a table, a band outside `with_reference`, a key's words by value, a layout of its own)
is written as a short C++ program on the components, outside the repository unless the design recurs:

```cpp
#include "PlotDesigns.h"
using namespace PlotSeries;
int main()
{
  return PlotDesigns::Run([] {
    const std::string off = "DataFile/pp/DeltaY/FinalResults/Data_OfflineEff_2026_LowIRae_epswin_PhiAssocSpectra.root";
    std::vector<Series> s = {Trend(off, "K0S", 1.0), Trend(off, "K0S", 0.5), Trend(off, "K0S", 0.1)};
    PlotDesigns::ColourBy(s, &Facts::dy);
    CanvasManager canvases;
    PlotDesigns::Save(PlotDesigns::Overlay(canvases, "plot", {.series = s, .title = "K^{0}_{S} yield"}), "Plots/k0s_dy", "k0s_dy.cpp");
  });
}
```

`Macros/runplot.sh k0s_dy.cpp [arguments]` compiles it against `Codes/` and ROOT (ROOT's own C++ standard, C++20 at
least) in a temporary directory and runs it. Compiled: a composition is a program with its own `main()`, and the
compiler checks all of it and the headers. The three-procedure ratio pages of 15 December 2026 were such a composition
(`~/alice/claude-sandbox/plots/dec15/threemodes.cpp`).

## 12. Plots asked in words: `plot_ask.py` and a local model

```bash
python3 Macros/plot_ask.py "K0S trend offline against online, with the ratio" \
    --file DataFile/pp/DeltaY/FinalResults/Data_OfflineEff_2026_LowIRae_epswin_PhiAssocSpectra.root \
    --file DataFile/pp/DeltaY/FinalResults/Data_OnlineEff_2026_LowIRae_epswin_PhiAssocSpectra.root \
    --out Plots/k0s_off_on
```

What it does: it gives the model the instructions (`PlotSpecs/instructions.txt`), the schema, the examples and the
catalog of the files; it passes the answer to `phistrangeplot describe`; a refusal is handed back to the model with its
reason (`--retries`, 2 by default); "cannot" is accepted only at the first answer or after a "not in the files", never
after a malformed specification; the description is shown and confirmed before `render` (`--yes` skips the question);
the specification is kept as `<out>.spec.json` and in the plot's recipe, with the request and the model as a note.
**The model only translates**: what it writes goes through the same reader and checks as a specification written by
hand. What it cannot be trusted with is choosing the right thing among things that exist (section 12, *Measured*):
**read what `describe` prints before confirming**.

Engines (standard library only, no dependency):

| `--api` | Engine | Context |
|---|---|---|
| `ollama` (default) | Ollama, `http://localhost:11434` | sized from the prompt (Ollama's default 4096 silently cuts it), with a warning if filled |
| `llama` | llama.cpp's `llama-server`, `http://localhost:8080` | read from the server (`/props`); a prompt that does not fit is refused |
| `openai` | any OpenAI-compatible endpoint (`--endpoint`, key in `$PHISTRANGEPLOT_API_KEY`) | the catalog and the request leave the machine |

Other options: `--constraint json` (default: any JSON object, the schema in the prompt and the check after) or
`schema` (the schema as the answer's grammar; measured worse with Ollama); `--allow-binomial` (without it the model is
not offered `divide_option "B"`, right only for a closure, which the files cannot tell); `--alice` with `--system`. The
model actually served is recorded (Ollama's name and digest, llama-server's model file) and a warning is printed when it
is not the one measured.

### Measured

`Macros/plot_ask_test.py`, qwen2.5-coder:7b (Ollama digest `dae161e27b0e`), 15 December 2026, on the 2026 LowIRae
_epswin files: **11 of 17 right** (10 at the first attempt), 35 s per request on average.

| Requests | Right | The misses |
|---|---|---|
| one layout, possible (0-7, 10-12) | 9 of 11 | the omega purity drawn as the k0s one; the K0S efficiency integrated and at 0-1%, refused three times |
| impossible (8 \|Δy\| < 0.3, 9 protons) | 1 of 2 | pions drawn, titled protons |
| the other layouts (13 grid, 14 joined pads, 15 with reference, 16 fit grid) | 1 of 4 | the grid drawn with the wrong purities; joined pads and the reference refused three times each |

On the branch (4 November, on the files of then): 12 of the 13 one-layout requests and 1 of the 4 others, every miss a
refusal. Two things are new here and worse: two wrong plots that pass every check, because each draws something that
exists (a purity key the file holds, the pion spectrum), and the protons request, new (it replaced "Lambda at 0-1%",
possible since the Lambda came back), which the model answers with another species instead of "cannot". This is
what the warning above is for: a wrong plot from the model is still a plot the components can draw, and only reading
the description catches it.

## 13. How it came to main, and how it was verified

The branch `plots` was not merged: its 36 commits were rewritten as new commits on `main`, one function at a time,
least impactful first, adapting to what `main` had gained (the renamed tasks, `purity_key`, summed species ratios, the
window efficiency and primary fraction maps). In order:

| Piece | Commit | What |
|---|---|---|
| A | `518570a` | small `IONames` fixes; signal loss over event loss in its own directory |
| | `22c1b35` | `comparison_task` retired |
| 1 | `92e5eb7` | the palettes in `CanvasManager` |
| 2+3 | `eb766d0` | joined ratio pads; the ALICE label without an assumed system |
| 4a+4b | `b6577da` | the phi fit stamps; the four tables of what a file holds |
| 5a | `ab030e7` | `RootIO::ReadTable`, `ColumnBinding` |
| 5b | `f4f9ac3` | `PlotSeries`: the series and the correlation finders |
| | `9886197` | `HistogramUtils::CloneDetached` everywhere |
| 5c | `07befa4` | purity, corrections and fit finders |
| 5d | `f2fb01e`, `5298e60` | comparing and combining; drawing, describing, labelling, saving |
| 5e | `2dac1bf`, `83d015f`, `bac0fc6` | `PlotDesigns`: the looks; a panel, `Overlay`, `Grid`, `Table`; the keys and the looks over several panels |
| 5f | `2ecfeca`, `9f2520d`, `e6fb977` | the ratio layouts and the band; `JoinedPads`; `FitGrid` and `Run` |
| 5c2 | `a549d04` | what a file holds, and the catalog |
| 5g, 5h, 5i | `f877c0a`, `bc445a6`, `64081eb` | the summaries of the three kinds of task, drawn from their files |
| 5j | `c0a40d3` | `phistrangeplot summaries` |
| 6a-6d | `200eaea`, `1bc9f16`, `2f25833`, `443fe2d` | `PlotSpec`: names and tables, the schema, the reader and `Draw`, `Schema`/`Parse`/`Explain` |
| 7 | `9dd51b6` | `list`, `schema`, `describe`, `render` |
| 8a, 8b | `6250bf1`, `385f935` | examples and recipes; `plot_ask`, its test, `runplot.sh` |

How each was checked:

- **The chain's data**: one block of each kind (mc, purity, correlation) on LowIRae, before and after, compared
  object by object (`CompareRootFiles`): identical, apart from the new records.
- **The summaries**: the canvases the tasks wrote before and after, compared canvas by canvas (names, titles,
  histograms, colours, markers, ranges, fit curves, legends): identical for the corrections (44) and the purities, and
  for the correlations except the species-ratio Y range, now covering every |dy| (it was the first pair's, clipping
  the Ω error bars).
- **The components**: compiled unit tests in `~/alice/claude-sandbox/unit-tests` (`plotseries*_test.cpp`,
  `plotdesigns5*_test.cpp`, `plotspec6c_test.cpp`, `plotspec6d_test.cpp`), on the real files.
- **The command**: every subcommand and exit code tried by hand (`~/alice/claude-sandbox/t7`).
- **The model**: `Macros/plot_ask_test.py`, after any change to the prompt, the schema, the examples or the model.

## 14. When something stops

Every refusal starts with `[FATAL]` and names what it refused; the exit code says which kind (section 9).

| What you see | Why, and what to do |
|---|---|
| `... is not a multiplicity interval of '...'. Available: ...` (exit 3) | `mult` must be one of the file's classes, as `list` shows them. |
| `\|dy\| < ... is not a limit of section '...' of '...'. Available: ...` (exit 3) | the same for `dy`. |
| `... holds 2 binning schemes (...); name the one to read.` (exit 1) | give `scheme` (or `section`). |
| `... has no 'species_ratios' in '...': written before ... recorded it, or by another task.` (exit 3) | the file was written before the records of section 6: re-run the task the message names. |
| `... records none of what tells the task that wrote it: 'particles' (mc_correction_task), ...` (exit 3) | a corrections, purity or phi fit file written before its records (or a file of no task): re-run the task the message names for it. |
| `... is against multiplicity and '...' against pT` | a spectrum and a trend on one plot, or in one ratio: two plots. |
| `... cannot be combined, their binnings differ:` | a ratio or a sum of series whose stamps or X axes differ; the lines after it say which. |
| `... has N non-finite bin(s), which option '...' would draw at 0` | draw with `E`, `E1` or `P` (`draw_option`). |
| `... exists and is not a plot written here; it is not overwritten.` | `--out` points at a file the plots did not write: choose another. |
| `/series/0: unknown key '...'; the object takes ...` and the like | the specification does not follow the schema (section 8, *Explain*). |
| `'...' names 2 file(s) (...); 1 given.` | `--file` once per file the specification names, in the order they first appear. |
| `cannot read the specification '...'` (exit 1) | the path of the specification. |
| `[FATAL] phistrangeplot: Codes/... changed after this binary was built` | `Codes/build.sh phistrangeplot`. |
| `Error: the runAnalysis lock of this checkout is held by: ...` | from `Codes/build.sh`: a run is going (compiled or interpreted), and the build would change the analysis binary (no target, `phistrangeanalysis`, or `build/` recreated because ROOT changed): run it again when the run is over. |
| `[FATAL] plot_ask: cannot reach the model at ...` | the engine is not running: `ollama serve` (or `brew services start ollama`), or `llama-server -m ... -c 16384`. |
| `[plot_ask] WARNING: the prompt filled the whole context ...` | Ollama cut the prompt: fewer files in one request, or a larger `--num-ctx`. |
| `[plot_ask] WARNING: ... is not the model measured` | section 12's results do not apply to it: run `plot_ask_test.py` before relying on it. |
| `[FATAL] plot_ask: no acceptable specification after N attempts; the last is in ...` | correct the last one by hand and `render` it, or ask in other words. |
| `[FATAL] runplot: ROOT is not in the environment` | enter the ROOT 6.40 environment first (`CLAUDE.md`, *How to run it*). |
