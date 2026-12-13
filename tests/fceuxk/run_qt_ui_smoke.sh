#!/bin/bash
# FCEUXK Qt UI smoke test (X11 / XWayland / WSLg): window title, Netplay menu, chat hotkey (T),
# chat prompt typing with hotkeys suppressed, chat drawn on screen and recorded in the fm2,
# SDL.Fk* options in fceux.cfg.
# Usage: run_qt_ui_smoke.sh [path/to/fceux] [outdir]
# Needs: DISPLAY, xdotool, ImageMagick (import, compare), python3. Screenshots are left in outdir.
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
EXE=${1:-$HERE/../../build/src/fceux}
OUT=${2:-${TMPDIR:-/tmp}/fceuxk-qt-ui}
export QT_QPA_PLATFORM=${QT_QPA_PLATFORM:-xcb}
fails=0
check() { if eval "$2"; then echo "PASS: $1"; else echo "FAIL: $1"; fails=$((fails+1)); fi; }

rm -rf "$OUT"; mkdir -p "$OUT/cfg"
python3 "$HERE/make_fixtures.py" "$OUT" || exit 2
export FCEUX_CONFIG_DIR="$OUT/cfg"

start() {
	"$EXE" "$@" >>"$OUT/stdout.log" 2>&1 &
	PID=$!
	WID=""
	for i in $(seq 1 60); do
		WID=$(xdotool search --pid $PID --onlyvisible --name FCEUXK 2>/dev/null | head -1)
		[ -n "$WID" ] && break
		sleep 0.25
	done
}
stop() {
	[ -n "$WID" ] && xdotool windowclose $WID 2>/dev/null
	for i in $(seq 1 40); do kill -0 $PID 2>/dev/null || break; sleep 0.25; done
	kill -9 $PID 2>/dev/null; wait $PID 2>/dev/null
}
shot() { import -window "$WID" "$OUT/$1.png" 2>/dev/null; }
# windowactivate needs a window manager (WSLg has one); windowfocus covers bare servers such as Xvfb.
focus() { xdotool windowactivate --sync "$1" >/dev/null 2>&1 || xdotool windowfocus --sync "$1" >/dev/null 2>&1; }
keys() { focus $WID; xdotool key --delay 60 "$@" 2>/dev/null; }

# 1. First start creates fceux.cfg with the defaults.
start
check "main window appears" '[ -n "$WID" ]'
TITLE=$(xdotool getwindowname "$WID" 2>/dev/null)
echo "  title: $TITLE"
check "window title is FCEUXK 0.1 core 2.8.1" '[[ "$TITLE" == "FCEUXK 0.1 core 2.8.1"* ]]'
stop
CFG="$OUT/cfg/fceux.cfg"
check "fceux.cfg has the FCEUXK options" 'grep -q "^SDL.FkAutoMovieOffline = 0" "$CFG" && grep -q "^SDL.FkShowChat = 1" "$CFG" && grep -q "^SDL.FkMatterbridgeUrl = " "$CFG"'
check "chat hotkey defaults to T" 'grep -q "^SDL.Hotkeys.FkChat = T$" "$CFG"'

# 2. Offline automatic movie on (so chat goes into the movie), movies in $OUT/movies.
sed -i -e 's/^SDL.FkAutoMovieOffline = .*/SDL.FkAutoMovieOffline = 1/' -e "s|^SDL.FkAutoMovieDir = .*|SDL.FkAutoMovieDir = $OUT/movies|" "$CFG"
start "$OUT/fixture.nes"
sleep 2
shot 01-game
# Netplay menu (Alt+P opens Net&play).
keys alt+p; sleep 0.7; import -window root "$OUT/02-netplay-menu.png" 2>/dev/null; keys Escape; sleep 0.3
# Chat: T opens the prompt; the typed letters i, p, q are FCEUX hotkeys (save state, load state,
# movie read-only) and must go to the prompt instead.
keys t; sleep 0.4
keys h e l l o space q t space i p; sleep 0.5
shot 03-prompt
keys Return; sleep 0.8
shot 04-chat-line
sleep 2.5   # the movie file is rewritten 2 s after the last chat line
MOVIE=$(ls "$OUT"/movies/*.fm2 2>/dev/null | head -1)
check "automatic offline movie recorded" '[ -n "$MOVIE" ]'
check "chat line stored as an fm2 subtitle" 'grep -Eq "^subtitle [0-9]+ hello qt ip$" "$MOVIE"'
check "hotkey letter not typed into the message" '! grep -q "subtitle [0-9]* thello" "$MOVIE"'
check "typed i did not save a state" '[ -z "$(ls "$OUT"/cfg/fcs 2>/dev/null)" ]'
D1=$(compare -metric AE "$OUT/01-game.png" "$OUT/03-prompt.png" null: 2>&1 | cut -d' ' -f1)
D2=$(compare -metric AE "$OUT/01-game.png" "$OUT/04-chat-line.png" null: 2>&1 | cut -d' ' -f1)
echo "  changed pixels: prompt $D1, chat line $D2"
check "prompt drawn on the game screen" '[ "${D1%.*}" -gt 50 ] 2>/dev/null'
check "chat line drawn on the game screen" '[ "${D2%.*}" -gt 50 ] 2>/dev/null'
# Escape cancels without sending.
keys t; sleep 0.3; keys x y z Escape; sleep 0.5
stop
check "Escape cancels the prompt" '! grep -q "xyz" "$MOVIE"'

# 3. Kaillera dialog (native n02 client): open it from the Netplay menu, host a peer-to-peer game
#    with the first title of the ROM list, and let a command-line client (test_kaillera_p2p) join,
#    select Ready and start the game.
CLIENT=${FK_KAILLERA_CLIENT:-$OUT/test_kaillera_p2p}
if [ ! -x "$CLIENT" ]; then
	K=$HERE/../../src/fceuxk/kaillera
	${CXX:-g++} -std=c++11 -O1 -pthread -o "$CLIENT" "$HERE/test_kaillera_p2p.cpp" "$K/native.cpp" \
		"$K/n02/common/k_socket.cpp" "$K/n02/core/p2p_core.cpp" "$K/n02/core/p2p_instruction.cpp" \
		"$K/n02/kcore/kaillera_core.cpp" 2>/dev/null
fi
export FCEUX_ROM_PATH="$OUT/roms"
GAME="Other Game [60115A6E]"   # first title of the fixture ROM list (sorted)
start "$OUT/fixture.nes"
sleep 1.5
keys alt+p; sleep 0.5; keys k; sleep 1.5
KW=$(xdotool search --pid $PID --onlyvisible --name '^Kaillera$' 2>/dev/null | grep -vx "$WID" | head -1)
check "Kaillera dialog opens from the Netplay menu" '[ -n "$KW" ]'
if [ -n "$KW" ]; then
	import -window "$KW" "$OUT/05-kaillera-servers.png" 2>/dev/null
	focus $KW
	xdotool key alt+p 2>/dev/null; sleep 2.5   # Peer-to-Peer tab; the ROM folder scan fills the game list
	import -window "$KW" "$OUT/06-kaillera-p2p.png" 2>/dev/null
	xdotool key alt+h 2>/dev/null; sleep 0.8   # Host
	"$CLIENT" joinonly 127.0.0.1 27886 "$GAME" >"$OUT/kaillera-client.log" 2>&1 &
	CP=$!
	sleep 3
	import -window "$KW" "$OUT/07-kaillera-room.png" 2>/dev/null
	focus $KW
	xdotool key alt+r 2>/dev/null              # Ready
	for i in $(seq 1 80); do kill -0 $CP 2>/dev/null || break; sleep 0.25; done
	wait $CP; CC=$?
	sleep 0.5
	import -window root "$OUT/08-kaillera-started.png" 2>/dev/null
	cat "$OUT/kaillera-client.log"
	check "peer joined the dialog's game, both ready, game started with the ROM list title" '[ $CC -eq 0 ]'
	xdotool key Return 2>/dev/null
fi
stop

echo "Screenshots: $OUT/*.png"
echo "$([ $fails -eq 0 ] && echo 'ALL PASSED' || echo "FAILED: $fails")"
exit $fails
