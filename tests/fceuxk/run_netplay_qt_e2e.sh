#!/bin/bash
# FCEUXK Qt native netplay end-to-end test (netplay_qt_e2e.py): 2-4 Qt instances plus spectators
# on 127.0.0.1, TCP and UDP, delay-based and rollback, ROM transfer, Data/All encryption, host
# state load. Linux/macOS port of run_netplay_e2e.ps1.
# Usage: run_netplay_qt_e2e.sh [path/to/fceux] [outdir] [scenario ...]
# Runs on a private Xvfb display (xvfb-run) unless FK_USE_DISPLAY=1 (then $DISPLAY, e.g. WSLg).
# Needs python3. Exit code 0 = passed.
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
EXE=${1:-$HERE/../../build/src/fceux}
OUT=${2:-${TMPDIR:-/tmp}/fceuxk-netplay-qt-e2e}
shift 2 2>/dev/null
mkdir -p "$OUT"
export QT_QPA_PLATFORM=${QT_QPA_PLATFORM:-xcb}
export SDL_AUDIODRIVER=${SDL_AUDIODRIVER:-dummy}
if [ "${FK_USE_DISPLAY:-0}" = 1 ]; then
	python3 "$HERE/netplay_qt_e2e.py" "$EXE" "$OUT" "$@"
else
	unset WAYLAND_DISPLAY
	xvfb-run -a -s "-screen 0 1600x1200x24" python3 "$HERE/netplay_qt_e2e.py" "$EXE" "$OUT" "$@"
fi