#!/bin/bash
# FCEUXK Qt Kaillera end-to-end test (kaillera_qt_e2e.py): 2-4 Qt instances play one game with
# the native n02 client, peer-to-peer and through the scripted server kaillera_test_server.py.
# Usage: run_kaillera_qt_e2e.sh [path/to/fceux] [outdir] [scenario ...]
#   scenarios: p2p server2 server3 server4 (default: all)
# Runs on a private Xvfb display (xvfb-run) unless FK_USE_DISPLAY=1 (then $DISPLAY, e.g. WSLg).
# Needs python3, xdotool and ImageMagick (screenshot of the chat line). Exit code 0 = passed.
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
EXE=${1:-$HERE/../../build/src/fceux}
OUT=${2:-${TMPDIR:-/tmp}/fceuxk-kaillera-qt-e2e}
shift 2 2>/dev/null
mkdir -p "$OUT"
export QT_QPA_PLATFORM=${QT_QPA_PLATFORM:-xcb}
if [ "${FK_USE_DISPLAY:-0}" = 1 ]; then
	python3 "$HERE/kaillera_qt_e2e.py" "$EXE" "$OUT" "$@"
else
	unset WAYLAND_DISPLAY
	xvfb-run -a -s "-screen 0 2600x1200x24" python3 "$HERE/kaillera_qt_e2e.py" "$EXE" "$OUT" "$@"
fi
