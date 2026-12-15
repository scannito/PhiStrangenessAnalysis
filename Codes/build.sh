#!/bin/bash
# Builds the framework's binaries (CMakeLists.txt) in ../build, all of them or one target: build.sh [target].
# runAnalysis.sh --compile, OldComparison/run.sh and whoever needs phistrangeplot build through here, so that what a
# bare 'cmake --build' does not do is done every time:
# - a ROOT in the environment other than the one ../build was configured with: cmake keeps the one in its cache and
#   reuses it, so ../build is recreated (a full rebuild is a few seconds);
# - two builds at once in ../build: the second waits for the first (the build lock, lock.sh);
# - a run of runAnalysis.sh going on in this checkout, whose binary, ../build/phistrangeanalysis, a build of it or a
#   recreated ../build would change under it (on 9 November 2026 several --compile runs started together, each
#   rebuilding, and some crashed at startup): then this stops instead of building, during any run, an interpreted one
#   too (the lock does not say which mode holds it). A build of another target (the plot command) touches nothing a
#   run uses, and goes on during a run.
# cmake is the staleness detector: it knows the exact dependencies of every file, so the build is a no-op when nothing
# changed and recompiles when a header was edited. The output goes to ../Logs/build.log; the screen gets one line, or
# the log when the build fails.

cd "$(dirname "${BASH_SOURCE[0]}")" || exit 1
if [ $# -gt 1 ] || [[ "$1" == -* ]]; then
    echo "Usage: build.sh [target]"
    exit 2
fi
TARGET="$1"
source ./lock.sh
hold_lock build wait "$@"

if ! command -v root-config > /dev/null; then
    echo "[ERROR] ROOT is not in the environment (CLAUDE.md, How to run it)."
    exit 1
fi
RECREATE=""
if [ -f ../build/CMakeCache.txt ]; then
    CACHED_ROOT=$(sed -n 's/^ROOT_DIR:[A-Z]*=//p' ../build/CMakeCache.txt)
    CURRENT_ROOT="$(root-config --prefix)/cmake"
    [ "$CACHED_ROOT" = "$CURRENT_ROOT" ] || RECREATE="$CACHED_ROOT -> $CURRENT_ROOT"
fi
if [ -z "$TARGET" ] || [ "$TARGET" = phistrangeanalysis ] || [ -n "$RECREATE" ]; then
    hold_lock runAnalysis stop "$@"
fi

BUILD_LOG="../Logs/build.log"
mkdir -p "$(dirname "$BUILD_LOG")"
: > "$BUILD_LOG"
if [ -n "$RECREATE" ]; then
    echo "Build          : ROOT changed ($RECREATE), recreating ../build"
    rm -rf ../build
fi
if [ ! -f ../build/CMakeCache.txt ]; then
    cmake -B ../build -S .. >> "$BUILD_LOG" 2>&1 || { cat "$BUILD_LOG"; echo "[ERROR] cmake configuration failed (log: $BUILD_LOG)"; exit 1; }
fi
cmake --build ../build ${TARGET:+--target "$TARGET"} >> "$BUILD_LOG" 2>&1 || { cat "$BUILD_LOG"; echo "[ERROR] Build failed (log: $BUILD_LOG)"; exit 1; }

if grep -q "Building CXX" "$BUILD_LOG"; then
    echo "Build          : sources changed, ${TARGET:-the binaries} rebuilt where stale ($(grep -c 'warning:' "$BUILD_LOG") warnings, log: $BUILD_LOG)"
else
    echo "Build          : ${TARGET:-every binary} up to date"
fi
