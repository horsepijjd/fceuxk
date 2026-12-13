#!/bin/bash
# FCEUXK Matterbridge on the Qt build (libcurl) against a fake Matterbridge API
# (fake_matterbridge.py); the Linux counterpart of run_matterbridge.ps1.
#  Offline: Netplay > Matterbridge... is filled in through the UI test driver (FCEUXK_NETUI_SCRIPT)
#           with URL, gateway and token; a message from another bridge is shown on screen and
#           recorded in the automatic offline movie as "[Matterbridge] user: text"; a line typed at
#           the >_ prompt goes to the bridge with the netplay nickname and into the movie as the
#           bare message; other gateways, join events and the API's copy of the own line are ignored.
#           Netplay > Chat Window shows the bridge line, and a line sent from it goes to the bridge
#           and into the movie like a prompt line.
#  Netplay: a self-test host (FCEUXK_NETTEST_*) enables the bridge through the dialog before the
#           guest joins; the host relays both players' chat once, a bridge message reaches both
#           peers at the same frame and every movie, nothing from the bridge is sent back. The
#           host's Chat window shows the bridge line and both players' chat.
#  Both: the fake rejects requests without the token; fceux.cfg keeps URL and gateway but not
#        the token or the enabled state; no file the emulator wrote contains the token.
# Usage: run_matterbridge_qt.sh [path/to/fceux] [outdir]
# Runs on a private Xvfb display unless FK_USE_DISPLAY=1. Needs python3 and curl.
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
EXE=${1:-$HERE/../../build/src/fceux}
OUT=${2:-${TMPDIR:-/tmp}/fceuxk-qt-matterbridge}
if [ "${FK_USE_DISPLAY:-0}" != 1 ] && [ -z "${FK_MB_INNER:-}" ]; then
	unset WAYLAND_DISPLAY
	FK_MB_INNER=1 exec xvfb-run -a -s "-screen 0 1280x1024x24" bash "$0" "$EXE" "$OUT"
fi
export QT_QPA_PLATFORM=${QT_QPA_PLATFORM:-xcb}
export SDL_AUDIODRIVER=${SDL_AUDIODRIVER:-dummy}
fails=0
check() { if eval "$2"; then echo "PASS: $1"; else echo "FAIL: $1"; fails=$((fails+1)); fi; }
rm -rf "$OUT"; mkdir -p "$OUT/logs"
BPORT=${FK_MB_PORT:-4262}
NPORT=$((BPORT + 3))
API=http://127.0.0.1:$BPORT
GW=fkgw
TOKEN=tok-$(head -c 12 /dev/urandom | od -An -tx1 | tr -d ' \n')

peer() {   # peer <dir> [extra cfg lines]: storage directory with fceux.cfg, ROM and movie folder
	mkdir -p "$1/cfg" "$1/roms" "$1/movies"
	printf 'SDL.Sound = 0\nSDL.FkAutoMovieDir = %s\nSDL.FkRecordChat = 1\n%s' "$1/movies" "${2:-}" >"$1/cfg/fceux.cfg"
	python3 -c "import sys; sys.path.insert(0, '$HERE'); import netplay_qt_e2e as m; open(sys.argv[1], 'wb').write(m.ROM)" "$1/roms/netplay-test.nes"
}
launch() {   # launch <dir> <name> [script]; extra environment from the caller; PID in LAST
	FCEUX_CONFIG_DIR="$1/cfg" FCEUX_ROM_PATH="$1/roms" FCEUXK_NETUI_SCRIPT="${3:-}" FCEUXK_NETUI_LOG="$OUT/logs/$2-ui.log" \
		"$EXE" "$1/roms/netplay-test.nes" >"$OUT/logs/$2-stdout.log" 2>&1 &
	LAST=$!
}
finish() {   # finish <pid> <seconds>
	for i in $(seq 1 $(($2 * 4))); do kill -0 $1 2>/dev/null || break; sleep 0.25; done
	kill -0 $1 2>/dev/null && { echo "  (pid $1 hung: thread backtraces in its stdout log)"; kill -USR1 $1; sleep 1.5; }
	kill -9 $1 2>/dev/null; wait $1 2>/dev/null
}
bridge_start() {
	python3 "$HERE/fake_matterbridge.py" $BPORT "$TOKEN" $GW >"$OUT/logs/bridge-$1.log" 2>&1 &
	BRIDGE=$!
	for i in $(seq 1 50); do curl -s "$API/test/stats" >/dev/null && return; sleep 0.2; done
}
bridge_stop() { curl -s -X POST "$API/test/stop" >/dev/null; wait $BRIDGE 2>/dev/null; }
gets() { curl -s "$API/test/stats" | python3 -c 'import json,sys; print(json.load(sys.stdin)["gets"])'; }
stat() { curl -s "$API/test/stats" | python3 -c "import json,sys; print(json.load(sys.stdin)['$1'])"; }
wait_gets() { for i in $(seq 1 $(($2 * 4))); do [ "$(gets)" -ge "$1" ] && return 0; sleep 0.25; done; return 1; }
inject() { curl -s -X POST -H 'Content-Type: application/json' -d "$1" "$API/test/inject" >/dev/null; }
received() { curl -s "$API/test/received" | python3 -c 'import json,sys; [print("%s: %s [%s]" % (m["username"], m["text"], m["gateway"])) for m in json.load(sys.stdin)]'; }
subtitles() { cat "$1"/movies/*.fm2 2>/dev/null | sed -n 's/^subtitle [0-9]* //p' | tr -d '\r'; }
no_token() { ! grep -rlaF -- "$TOKEN" "$1" >/dev/null; }
bridge_dialog() {   # UI script lines that enable the bridge
	cat <<EOF
menu matterbridge
wait fkMbUrl 15
set fkMbUrl $API
set fkMbGateway $GW
set fkMbToken $TOKEN
set fkMbEnable 1
click fkMbOk
EOF
}

# ---- offline ------------------------------------------------------------------------------------
echo "== offline"
A=$OUT/offline
peer "$A" "SDL.FkAutoMovieOffline = 1
SDL.FkNetplayNickname = Solo
"
bridge_start offline
{ echo "sleep 2000"; bridge_dialog; cat <<EOF
sleep 7000
shot main $OUT/qt-offline-chat.png
menu chat
sleep 300
type hi from qt
key Return
sleep 500
menu chatwindow
wait fkChatLog 15 \[Matterbridge\] Remote1: hello offline
set fkChatInput hi from window
enter fkChatInput
wait fkChatLog 10 ^(.|\n)*hi from qt(.|\n)*hi from window
log fkChatLog
shot fkChatWindow $OUT/qt-offline-chatwindow.png
sleep 4000
quit
EOF
} >"$OUT/logs/offline-script.txt"
launch "$A" offline "$OUT/logs/offline-script.txt"; PA=$LAST
wait_gets 2 30; check "the emulator polls the API with the token" '[ "$(gets)" -ge 2 ] && [ "$(stat unauthorized)" = 0 ]'
inject '{"username":"Remote1","text":"hello offline","protocol":"irc","account":"irc.libera"}'
inject '{"username":"Other","text":"other gateway","protocol":"irc","account":"irc.libera","gateway":"elsewhere"}'
inject '{"username":"Remote2","text":"joined","protocol":"irc","account":"irc.libera","event":"join"}'
finish $PA 60
grep -E '^FAIL' "$OUT/logs/offline-ui.log" | sed 's/^/  [offline] /'
R=$(received)
check "the >_ prompt line and the Chat window line went to the bridge ($(echo "$R" | tr '\n' ';'))" '[ "$R" = "$(printf "Solo: hi from qt [$GW]\nSolo: hi from window [$GW]")" ]'
check "the Chat window shows the bridge line and both sent lines" 'grep -q "^OK wait fkChatLog 15" "$OUT/logs/offline-ui.log" && grep -q "^OK wait fkChatLog 10" "$OUT/logs/offline-ui.log"'
S=$(subtitles "$A")
check "the offline movie records all three lines ($(echo "$S" | tr '\n' '|'))" 'echo "$S" | grep -qxF "[Matterbridge] Remote1: hello offline" && echo "$S" | grep -qxF "hi from qt" && echo "$S" | grep -qxF "hi from window"'
check "other gateways, join events and the API copy are ignored" '! echo "$S" | grep -Eq "other gateway|joined|\[Matterbridge\] Solo"'
check "the chat screenshot was taken ($OUT/qt-offline-chat.png)" '[ -s "$OUT/qt-offline-chat.png" ]'
C=$A/cfg/fceux.cfg
check "fceux.cfg keeps URL and gateway, not the enabled state" 'grep -qx "SDL.FkMatterbridgeUrl = $API" "$C" && grep -qx "SDL.FkMatterbridgeGateway = $GW" "$C" && grep -qx "SDL.FkMatterbridgeEnabled = 0" "$C"'
check "no file the emulator wrote contains the token" 'no_token "$A"'
bridge_stop

# ---- native netplay host ------------------------------------------------------------------------
echo "== netplay host"
H=$OUT/net-host; G=$OUT/net-guest
peer "$H"; peer "$G"
bridge_start netplay
{ echo "sleep 1500"; bridge_dialog; cat <<EOF
menu chatwindow
wait fkChatLog 90 \[Matterbridge\] Remote1: hello players
wait fkChatLog 30 Bob: hello from P2
log fkChatLog
EOF
} >"$OUT/logs/host-script.txt"
FCEUXK_NETTEST=$H/netplay.log FCEUXK_NETTEST_ROLE=host FCEUXK_NETTEST_NICK=Alice FCEUXK_NETTEST_PORT=$NPORT FCEUXK_NETTEST_FRAMES=900 \
	launch "$H" host "$OUT/logs/host-script.txt"; PH=$LAST
wait_gets 1 30
FCEUXK_NETTEST=$G/netplay.log FCEUXK_NETTEST_ROLE=guest FCEUXK_NETTEST_NICK=Bob FCEUXK_NETTEST_ADDRESS=127.0.0.1:$NPORT FCEUXK_NETTEST_FRAMES=900 \
	launch "$G" guest; PG=$LAST
for i in $(seq 1 240); do grep -q '^F 200 ' "$H/netplay.log" 2>/dev/null && break; sleep 0.25; done
N=$(gets); wait_gets $((N + 2)) 10
inject '{"username":"Remote1","text":"hello players","protocol":"irc","account":"irc.libera"}'
inject '{"username":"Remote2","text":"left","protocol":"irc","account":"irc.libera","event":"leave"}'
finish $PH 120; finish $PG 30
HC=$(grep -a '^CHAT .*\[Matterbridge\]' "$H/netplay.log"); GC=$(grep -a '^CHAT .*\[Matterbridge\]' "$G/netplay.log")
check "both peers finished the game (DONE)" 'grep -q "^DONE" "$H/netplay.log" && grep -q "^DONE" "$G/netplay.log" && grep -q "^EXIT 0" "$H/netplay.log" && grep -q "^EXIT 0" "$G/netplay.log"'
check "game in sync (identical F lines)" '[ "$(grep "^F " "$H/netplay.log" | md5sum)" = "$(grep "^F " "$G/netplay.log" | md5sum)" ]'
check "the bridge message reached both peers at the same frame ($HC)" 'echo "$HC" | grep -Eqx "CHAT [0-9]+ Alice: \[Matterbridge\] Remote1: hello players" && [ "$HC" = "$GC" ]'
R=$(received)
check "the host relayed both players' chat once ($(echo "$R" | tr '\n' ';'))" '[ "$(echo "$R" | sort)" = "$(printf "Alice: hello from P1 [$GW]\nBob: hello from P2 [$GW]" | sort)" ]'
for P in "$H" "$G"; do
	S=$(subtitles "$P")
	check "$(basename $P) movie: $(echo "$S" | tr '\n' '|')" 'echo "$S" | grep -qxF "[Matterbridge] Remote1: hello players" && echo "$S" | grep -qxF "Alice: hello from P1" && echo "$S" | grep -qxF "Bob: hello from P2" && ! echo "$S" | grep -q left'
done
check "the host's Chat window shows the bridge line and the players' chat" 'grep -q "^OK wait fkChatLog 90" "$OUT/logs/host-ui.log" && grep -q "^OK wait fkChatLog 30" "$OUT/logs/host-ui.log"'
check "every request carried the token" '[ "$(stat unauthorized)" = 0 ]'
check "the host wrote the token to no file" 'no_token "$H"'
bridge_stop

echo "$([ $fails -eq 0 ] && echo 'ALL PASSED' || echo "FAILED: $fails")"
exit $fails
