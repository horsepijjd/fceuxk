#!/bin/bash
# Runs the FCEUXK in-emulator self-test (src/fceuxk/selftest.cpp) with a Linux/macOS Qt build.
# Usage: run_selftest_qt.sh [path/to/fceux] [outdir]
# Uses an isolated storage directory (FCEUX_CONFIG_DIR) so the user's fceux.cfg, saves and movies
# are not touched. Needs python3 (fixture ROMs) and a display; set QT_QPA_PLATFORM=offscreen to run
# without one. Exit code 0 = all checks passed.
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
EXE=${1:-$HERE/../../build/src/fceux}
OUT=${2:-${TMPDIR:-/tmp}/fceuxk-selftest-qt}
TIMEOUT=${FK_TIMEOUT:-180}

rm -rf "$OUT"
mkdir -p "$OUT/cfg"
python3 "$HERE/make_fixtures.py" "$OUT" || exit 2

export FCEUX_CONFIG_DIR="$OUT/cfg"
export FCEUXK_SELFTEST="$OUT/selftest.log"
export FCEUXK_SELFTEST_ROMDIR="$OUT/roms"
export FCEUXK_SELFTEST_MOVIEDIR="$OUT/movies"
cd "$OUT"
timeout "$TIMEOUT" "$EXE" "$OUT/fixture.nes" >"$OUT/stdout.log" 2>&1
code=$?
if [ -f "$OUT/selftest.log" ]; then cat "$OUT/selftest.log"; else echo "No log written."; tail -20 "$OUT/stdout.log"; fi
[ $code -eq 124 ] && echo "Self-test timed out after $TIMEOUT s"
echo "Exit code: $code"
exit $code
