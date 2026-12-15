#!/bin/bash
# Remakes the 2024 preliminary K0S/pi ratio from its own inputs and draws the framework's 2024 ratios against it, with
# the ratio of each to it below (OldComparison/README.md). Needs ROOT in the environment and the three 2024 correlation
# tasks run on data pp. The framework's files are named in preliminary.json, the plot's specification, and only there.
set -e -o pipefail
here="$(cd "$(dirname "$0")" && pwd)"
repo="$(dirname "$here")"
spec="$here/preliminary.json"
out="$here/output"

command -v root-config > /dev/null || { echo "[ERROR] ROOT is not in the environment (README.md)."; exit 1; }
[ -f "$here/data/ResultsData2.root" ] || { echo "[ERROR] the old inputs are not in $here/data (README.md)."; exit 1; }

fail() { grep -h "FATAL" "$1" || true; echo "[ERROR] $2 failed: see $1"; exit 1; }
mkdir -p "$out"

# The macro writes next to its inputs (and overwrites one systematics file), so it runs on a copy;
# ResultsData2/ is where it saves its per-species canvases.
work="$out/work"
rm -rf "${work:?}"
mkdir -p "$work/ResultsData2"
cp -cR "$here/data/." "$work/" 2> /dev/null || cp -R "$here/data/." "$work/"

echo "== the old ratio, remade (output/export.log)"
(cd "$work" && root -l -b -q "$here/macro/ratioK0SPiCorrectedUpdated_export.C(0)") > "$out/export.log" 2>&1 \
  || fail "$out/export.log" "the old macro"
mv "$work/oldK0SPiRatio.root" "$out/"

# The plot command, rebuilt if a file of Codes/ is newer than it or ROOT changed (Codes/build.sh; phistrangeplot
# refuses to run otherwise).
"$repo/Codes/build.sh" phistrangeplot || exit 1

# The plot (output/overlay.pdf, .png, .root, the specification and the inputs' provenance kept in the .root) and the
# values it drew, bin by bin, the ratios included (output/overlay.txt). From the repository root, where the paths of
# the specification start. On the screen: what each series is, where it comes from and when and from which commit
# each 2024 file was produced (the comparison is only as current as they are), the summary of the warnings (the
# preliminary is not a file of the framework and has no binning stamp: only the axes are compared), and the values.
echo "== the plot (output/overlay.png) and its values (output/overlay.txt)"
(cd "$repo" && build/phistrangeplot render "$spec" --out "$out/overlay" --table "$out/overlay.txt") > "$out/plot.log" 2>&1 \
  || fail "$out/plot.log" "phistrangeplot render"
grep -v '^\[INFO\]\|^\[DEBUG\]\|^\[WARNING\]\|^Info in' "$out/plot.log" || true
cat "$out/overlay.txt"
