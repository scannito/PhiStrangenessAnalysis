---
name: plots
description: Make a plot of this framework's outputs on request (spectra, trends, species ratios, purities, correction maps, fit canvases; overlaid, compared with a ratio, in grids or joined pads, against a preliminary), redraw a task's summaries, or draw a recipe again on a new production. Use when the user asks for a plot, an overlay or a comparison of results.
---

# Plots on request

The rule is in CLAUDE.md, *Plots*: a plot is composed from the components, never written from scratch. What is read,
compared and computed is the components'; you choose the series, the layout and the look. Everything is in `PLOTS.md`;
the command is its section 9. Run from the repository root: the paths of the specifications are relative to it.

1. **Build**: `Codes/build.sh phistrangeplot` (ROOT in the environment, CLAUDE.md, *How to run it*); it rebuilds only
   what is stale. The binary refuses to run older than any file of `Codes/`: rebuild, do not touch it.
2. **What the files hold:** `build/phistrangeplot list <file>...`. Ask for nothing it does not list. Something asked
   that is not there (a species, a |dy|, a class, a scheme): draw no substitute, say what is missing and what there is.
   A file it refuses ("holds no binning scheme", no record) was written before the records: name the task to re-run.
3. **A plot already shown is a recipe** (`PlotSpecs/recipes/`, PLOTS.md section 10): draw it again on the new
   production with `--file`, as in step 6. The particle or the purity key is changed in a copy of the recipe.
4. **A standard summary of a task** (the canvases a task draws): `build/phistrangeplot summaries <file> --out <dir>`.
5. **Anything else, as a specification** (`build/phistrangeplot schema` says every design, every key and when it
   applies; PLOTS.md section 7 and `PlotSpecs/examples/` show the forms): write `<out>.spec.json`, then
   `build/phistrangeplot describe <spec>`. If it refuses, the message names the key and what is allowed; correct and
   describe again. Show the user the description before drawing: it says what each series is, where it comes from, and
   what the series disagree on (DIFFERS, NOT checked); a DIFFERS is said to the user, not drawn over. Then
   `build/phistrangeplot render <spec> --out <base>`, and show the PNG. `--table <file>` writes the values drawn, bin
   by bin, when numbers are asked for.
   - Productions that differ in what was applied to them (the purity, `Applied/purity`) show it as a DIFFERS, and a
     ratio of them is drawn with a warning (it measures the correction): say it, and whether that was the point. Where a
     mix is never meant, the specification says `"same_applied": true` and a difference stops.
   - A division's option is stated, never guessed: `""` for independent samples (two productions, two years, a
     preliminary), `"B"` only for a closure; ask if unsure.
   - The ALICE label only with the status and the system the user gives (`--alice`, `--system`).
   - Plots for the user go to `Figures/<date>/` (not in git); a delivered file is never overwritten, a new one gets a
     new name.
6. **A specification on other files:** `describe` and then `render` `<spec> --file <f>...` (the files it names
   replaced in order, its labels and titles left out, PLOTS.md *WithFiles*), as in step 5. This is how two productions
   are compared.
7. **What a specification cannot say** (a layout, an operation, a legend the components lack): a C++ composition on
   `PlotSeries.h` and `PlotDesigns.h`, run with `Macros/runplot.sh <composition.cpp>`, out of the repository unless the
   design recurs (PLOTS.md section 11). If even the components lack it, propose adding it to them first (CLAUDE.md,
   *Plots*): never a ROOT macro that reads the files itself.

`Macros/plot_ask.py` is the same path for a local model (PLOTS.md section 12); it is not needed here, where you write
the specification yourself. The exit codes: PLOTS.md section 9.
