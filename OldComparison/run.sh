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

# The plot command, from the repository root, where the paths of the specification start. CMake rebuilds it only if a
# file of Codes/ is newer than it (phistrangeplot refuses to run otherwise).
echo "== phistrangeplot (output/build.log)"
(cd "$repo" && cmake -B build -S . && cmake --build build --target phistrangeplot) > "$out/build.log" 2>&1 \
  || { tail -20 "$out/build.log"; echo "[ERROR] phistrangeplot does not build: see $out/build.log"; exit 1; }

# When and from which commit each 2024 file was produced: the comparison is only as current as they are. Read by
# 'list', which also refuses a file written before the records (an output of the chain older than its current layout).
echo "== the 2024 files"
files=$(python3 -I -c '
import json, sys
print("\n".join(s["file"] for s in json.load(open(sys.argv[1]))["series"]))' "$spec")
# shellcheck disable=SC2086 # one path per line, none with spaces (the specification names them)
catalog=$(cd "$repo" && build/phistrangeplot list $files 2> "$out/list.log") || fail "$out/list.log" "phistrangeplot list"
python3 -I -c '
import json, sys
for f in json.load(sys.stdin):
    for s in f["schemes"]:
        print("{} ({}): produced {}, commit {}".format(f["file"], s["scheme"], s["produced_at"], s["git_commit"]))' <<< "$catalog"

# The plot (output/overlay.pdf, .png, .root, the specification and the inputs' provenance kept in the .root) and the
# values it drew, bin by bin, the ratios included (output/overlay.txt). What each series is and where it comes from is
# printed first, with what could not be checked: the preliminary is not a file of the framework and has no binning
# stamp, so only the axes are compared, which the series' own warnings repeat once per pair; those are counted here,
# and left in the log.
echo "== the plot (output/overlay.png) and its values (output/overlay.txt)"
(cd "$repo" && build/phistrangeplot render "$spec" --out "$out/overlay" --table "$out/overlay.txt") > "$out/plot.log" 2>&1 \
  || fail "$out/plot.log" "phistrangeplot render"
grep -v '^\[\|^Info in' "$out/plot.log" || true
warnings=$(grep -c '^\[WARNING\]\|^\[ERROR\]\|^Error in\|^Warning in' "$out/plot.log" || true)
[ "$warnings" -eq 0 ] || echo "   $warnings warning/error lines, in $out/plot.log"
cat "$out/overlay.txt"
