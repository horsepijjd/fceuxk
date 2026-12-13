#!/bin/bash
# FCEUXK Qt netplay UI smoke test: drives the Network Play, Netplay Encryption, Advanced
# Encryption and Waiting Games dialogs of two Qt instances through the UI test driver
# (FCEUXK_NETUI_SCRIPT, src/drivers/Qt/FkNetplayDialog.cpp): widgets are set and clicked by
# object name, Netplay menu actions are triggered, results are logged and screenshots taken.
#  Round 1: the host lists its game on a local fake ZBattle II directory (fake_zbattle.py), the
#           guest (no ROM loaded; the ROM is in its ROM folder) finds it in Waiting Games and joins,
#           lobby chat, Start game, in-game chat, Netplay > Disconnect; fceux.cfg (SDL.FkNet*) and
#           the automatic movies are checked. Chat goes through the Chat windows (opened by
#           itself on the host, from Netplay > Chat Window on the guest); the Network Play dialog
#           has no chat widgets; letter keys sent to the guest's Chat window input do not press
#           buttons in its game, the same key sent to the game window does (control).
#  Round 2: Data encryption with a custom self-signed host certificate (openssl): the guest gets
#           the fingerprint trust prompt, accepts it, and the Encryption window shows TLS.
#  Round 3: fceuxk:// join links on the command line open Network Play in Join mode with the
#           address and transport filled in; a malformed link opens no session.
# Usage: run_qt_netplay_ui_smoke.sh [path/to/fceux] [outdir]
# Runs on a private Xvfb display unless FK_USE_DISPLAY=1. Needs python3 and openssl (round 2).
# FK_NETUI_ZBATTLE=<zbattle-ii binary> uses a real ZBattle II 0.2.0+ directory in round 1 instead
# of fake_zbattle.py, and checks that its VirtuaNES-K list does not contain the FCEUXK game.
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
EXE=${1:-$HERE/../../build/src/fceux}
OUT=${2:-${TMPDIR:-/tmp}/fceuxk-qt-netplay-ui}
if [ "${FK_USE_DISPLAY:-0}" != 1 ] && [ -z "${FK_NETUI_INNER:-}" ]; then
	unset WAYLAND_DISPLAY
	FK_NETUI_INNER=1 exec xvfb-run -a -s "-screen 0 1600x1200x24" bash "$0" "$EXE" "$OUT"
fi
export QT_QPA_PLATFORM=${QT_QPA_PLATFORM:-xcb}
export SDL_AUDIODRIVER=${SDL_AUDIODRIVER:-dummy}
fails=0
check() { if eval "$2"; then echo "PASS: $1"; else echo "FAIL: $1"; fails=$((fails+1)); fi; }

rm -rf "$OUT"; mkdir -p "$OUT"
DIRPORT=${FK_NETUI_DIRPORT:-47846}
PORT1=${FK_NETUI_PORT:-4291}
PORT2=$((PORT1 + 2))

peer() {   # peer <dir>: storage directory with fceux.cfg, ROM folder and movie folder
	mkdir -p "$1/cfg" "$1/roms" "$1/movies"
	printf 'SDL.Sound = 0\nSDL.FkAutoMovieNative = 1\nSDL.FkAutoMovieDir = %s\nSDL.FkRecordChat = 1\n' "$1/movies" >"$1/cfg/fceux.cfg"
	python3 -c "import sys; sys.path.insert(0, '$HERE'); import netplay_qt_e2e as m; open(sys.argv[1], 'wb').write(m.ROM)" "$1/roms/netplay-test.nes"
}
launch() {   # launch <dir> <script> [rom]: starts FCEUXK with the UI script; PID in LAST
	FCEUX_CONFIG_DIR="$1/cfg" FCEUX_ROM_PATH="$1/roms" FCEUXK_NETUI_SCRIPT="$2" FCEUXK_NETUI_LOG="$1/ui.log" \
		"$EXE" ${3:+"$3"} >"$1/stdout.log" 2>&1 &
	LAST=$!
}
finish() {   # finish <pid> <seconds>; a hung instance writes its thread backtraces to stdout.log first
	for i in $(seq 1 $(($2 * 4))); do kill -0 $1 2>/dev/null || break; sleep 0.25; done
	kill -0 $1 2>/dev/null && { echo "  (pid $1 hung: thread backtraces in its stdout.log)"; kill -USR1 $1; sleep 1.5; }
	kill -9 $1 2>/dev/null; wait $1 2>/dev/null
}
ok() { grep -qF -- "OK $2" "$1/ui.log"; }
# "log fkNetChat*" is expected to fail: the Network Play dialog has no chat widgets.
show_fails() { grep -E '^FAIL' "$1/ui.log" | grep -v '^FAIL log fkNetChat[A-Za-z]*: no widget' | sed "s|^|  [$(basename "$1")] |"; }

# ---- round 1: waiting games, lobby, game, chat, disconnect -------------------------------------
A=$OUT/host; B=$OUT/guest
peer "$A"; peer "$B"
if [ -n "${FK_NETUI_ZBATTLE:-}" ]; then
	printf '{"netplay_host": "127.0.0.1", "netplay_port": %s, "http": false, "zsnes": false, "logging": {"console": false}}\n' \
		$DIRPORT >"$OUT/zbattle.json"
	"$FK_NETUI_ZBATTLE" --config "$OUT/zbattle.json" >"$OUT/directory.log" 2>&1 &
else
	python3 "$HERE/fake_zbattle.py" $DIRPORT "$OUT/directory.log" &
fi
DIRPID=$!
# list <verb>: the directory's native reply to one list request
list() { python3 -c "import socket, sys; s = socket.create_connection(('127.0.0.1', $DIRPORT), 3); s.sendall(sys.argv[1].encode() + b'\n'); print(s.makefile().read(), end='')" "$1"; }
cat >"$A/script.txt" <<EOF
menu network
wait fkNetDialog 10
set fkNetHost 1
set fkNetPort $PORT1
set fkNetNick UiHost
set fkNetProtocol TCP
set fkNetMaxPlayers 2
shot fkNetDialog $OUT/r1-host-network.png
menu encryption
wait fkNetSecurityDialog 10
set fkNetEncryption None
log fkNetSecurityNote
click fkNetOpenAdvanced
wait fkNetAdvancedDialog 10
log fkNetCipherName0
log fkNetCipherName2
log fkNetGroupName0
log fkNetGroupName5
log fkNetCertStatus
shot fkNetAdvancedDialog $OUT/r1-advanced.png
click fkNetAdvancedClose
shot fkNetSecurityDialog $OUT/r1-encryption.png
click fkNetSecurityClose
menu waiting
wait fkNetWaitingDialog 10
set fkNetDirectory 127.0.0.1:$DIRPORT
set fkNetDirectoryTls 0
set fkNetListGame 1
menu network
click fkNetConnect
wait fkNetStatus 15 Waiting for a player
log fkNetConnect
log fkNetChatLog
log fkNetChatInput
log fkNetChatSend
wait fkChatWindow 10
wait fkChatLog 10 hosting on port
log fkChatLog
wait fkNetDirectoryStatus 20 Your game: Listed
log fkNetDirectoryStatus
shot fkNetWaitingDialog $OUT/r1-host-waiting.png
wait fkNetStatus 90 2 players connected
log fkNetName2
log fkNetPing2
wait fkChatLog 30 UiGuest: hello lobby
shot fkNetDialog $OUT/r1-host-lobby.png
shot fkChatWindow $OUT/r1-host-chat-lobby.png
click fkNetConnect
wait fkNetStatus 30 Playing as P1
sleep 500
set fkChatInput hello from host
enter fkChatInput
wait fkChatLog 30 UiGuest: hello game
menu encryption
wait fkNetConnections 10 Player 2
log fkNetConnections
wait fkNetStatus 60 Frame ([3-9][0-9]{2}|[0-9]{4,}),
log fkNetStatus
shot main $OUT/r1-host-game.png
sleep 3000
menu disconnect
wait fkNetCancel 20 ^Close\$
log fkNetStatus
sleep 2500
quit
EOF
cat >"$B/script.txt" <<EOF
menu network
wait fkNetDialog 10
set fkNetJoin 1
set fkNetNick UiGuest
set fkNetProtocol TCP
menu waiting
wait fkNetWaitingDialog 10
set fkNetDirectory 127.0.0.1:$DIRPORT
set fkNetDirectoryTls 0
sleep 5000
click fkNetRefresh
wait fkNetGames 15 UiHost
log fkNetGames
select fkNetGames 0
shot fkNetWaitingDialog $OUT/r1-guest-waiting.png
click fkNetJoinListed
wait fkNetStatus 30 Joined as P2
log fkNetAddress
menu chatwindow
wait fkChatWindow 10
wait fkChatLog 10 joining 127.0.0.1
sleep 600
log fkChatInput
set fkChatInput hello lobby
enter fkChatInput
wait fkNetStatus 60 Playing as P2
sleep 1000
set fkChatInput hello game
enter fkChatInput
wait fkChatLog 30 UiHost: hello from host
wait fkChatLog 30 UiGuest: hello game
log fkChatLog
shot main $OUT/r1-guest-game.png
shot fkChatWindow $OUT/r1-guest-chat-game.png
log fkNetStatus
keydown fkChatInput f
sleep 400
keyup fkChatInput f
keydown fkChatInput f
sleep 400
keyup fkChatInput f
keydown fkChatInput f
sleep 400
keyup fkChatInput f
sleep 300
log fkNetStatus
log fkChatInput
set fkChatInput
sleep 1000
log fkNetStatus
keydown main f
sleep 700
keyup main f
sleep 300
log fkNetStatus
wait fkNetCancel 90 ^Close\$
log fkNetStatus
sleep 2500
quit
EOF
launch "$A" "$A/script.txt" "$A/roms/netplay-test.nes"; PA=$LAST
sleep 1
launch "$B" "$B/script.txt"; PB=$LAST
FKLIST="" ; VNLIST=""
for i in $(seq 1 60); do
	FKLIST=$(list FKLIST1 2>/dev/null); case "$FKLIST" in *"127.0.0.1:$PORT1"*) break;; esac; sleep 0.25
done
VNLIST=$(list LISTUDP 2>/dev/null)
finish $PA 150; finish $PB 30
kill $DIRPID 2>/dev/null; wait $DIRPID 2>/dev/null
show_fails "$A"; show_fails "$B"
check "Netplay > Network Play... opens Network Play" 'ok "$A" "wait fkNetDialog" && ok "$B" "wait fkNetDialog"'
check "Netplay > Encryption... opens Netplay Encryption" 'ok "$A" "wait fkNetSecurityDialog"'
check "Advanced... opens Advanced Encryption with ciphers and groups" 'ok "$A" "wait fkNetAdvancedDialog" && grep -q "TEXT fkNetGroupName0 1 P-256 + ML-KEM-768" "$A/ui.log" && grep -q "TEXT fkNetGroupName5 1 P-384" "$A/ui.log" && grep -q "TEXT fkNetCipherName2 1 ChaCha20-Poly1305" "$A/ui.log"'
check "Netplay > Waiting Games... opens Waiting Games" 'ok "$A" "wait fkNetWaitingDialog" && ok "$B" "wait fkNetWaitingDialog"'
check "host is waiting and the button reads Start game" 'ok "$A" "wait fkNetStatus 15 Waiting for a player" && grep -q "TEXT fkNetConnect 0 Start game" "$A/ui.log"'
check "host listed its game on the directory (List my game)" 'ok "$A" "wait fkNetDirectoryStatus 20 Your game: Listed"'
check "guest sees the game in Waiting Games" 'grep -q "TEXT fkNetGames 1 .* - UiHost (1/2)  TCP  None  127.0.0.1:$PORT1" "$B/ui.log"'
check "the directory lists the game with FKLIST1 (tcp, no encryption, version)" 'printf "%s\n" "$FKLIST" | grep -q "$(printf "^GAME\t127.0.0.1:%s\t1\t2\ttcp\t0\t0\t-\t" $PORT1)"'
if [ -n "${FK_NETUI_ZBATTLE:-}" ]; then
	check "ZBattle II's VirtuaNES-K list (LISTUDP) does not contain the FCEUXK game" '[ "$VNLIST" = "END" ]'
fi
check "guest joined from Waiting Games" 'ok "$B" "wait fkNetStatus 30 Joined as P2" && grep -q "TEXT fkNetAddress 0 127.0.0.1:$PORT1" "$B/ui.log"'
check "host lists the guest" 'ok "$A" "wait fkNetStatus 90 2 players connected" && grep -q "TEXT fkNetName2 1 P2 UiGuest" "$A/ui.log"'
check "Network Play dialog has no chat widgets" 'grep -q "^FAIL log fkNetChatLog: no widget" "$A/ui.log" && grep -q "^FAIL log fkNetChatInput: no widget" "$A/ui.log" && grep -q "^FAIL log fkNetChatSend: no widget" "$A/ui.log"'
check "the host's Chat window opened by itself with the hosting line" 'ok "$A" "wait fkChatWindow 10" && grep -q "^TEXT fkChatLog 1 \* Netplay: hosting on port $PORT1\." "$A/ui.log"'
check "Netplay > Chat Window opens the guest's Chat window, input enabled in the lobby" 'ok "$B" "wait fkChatWindow 10" && ok "$B" "wait fkChatLog 10 joining" && [ "$(grep -m1 "^TEXT fkChatInput " "$B/ui.log")" = "TEXT fkChatInput 1 " ]'
check "lobby chat from the guest's Chat window reaches the host's" 'ok "$A" "wait fkChatLog 30 UiGuest: hello lobby"'
check "Start game from the dialog starts the game on both" 'ok "$A" "wait fkNetStatus 30 Playing as P1" && ok "$B" "wait fkNetStatus 60 Playing as P2"'
check "in-game chat from the Chat windows reaches the other player" 'ok "$A" "wait fkChatLog 30 UiGuest: hello game" && ok "$B" "wait fkChatLog 30 UiHost: hello from host"'
check "guest transcript: system lines, lobby and game chat in order" 'grep -Eq "^TEXT fkChatLog 1 \* Netplay: joining 127.0.0.1:$PORT1\. .*UiGuest: hello lobby .*\* Netplay: you are player 2\. .*(UiGuest: hello game .*UiHost: hello from host|UiHost: hello from host .*UiGuest: hello game)" "$B/ui.log"'
check "keys sent to the Chat window input were typed there" 'grep -q "^TEXT fkChatInput 1 fff$" "$B/ui.log"'
check "Encryption window lists the connection during the game" 'grep -Eq "TEXT fkNetConnections 1 Player 2  TCP  Plaintext" "$A/ui.log"'
check "frames advance (300 or more)" 'ok "$A" "wait fkNetStatus 60 Frame"'
check "Netplay > Disconnect ends the session on both" 'ok "$A" "wait fkNetCancel 20 ^Close" && ok "$B" "wait fkNetCancel 90 ^Close"'
check "guest sees that the host ended the session" 'grep -Eiq "^TEXT fkNetStatus 1 .*(host|ended|closed)" "$B/ui.log" && ! grep -q "UiGuest left" "$A/ui.log"'
check "guest (no ROM open) loaded the ROM from its ROM folder" 'grep -q "^romFilename netplay-test" "$(ls "$B"/movies/*netplay*.fm2 2>/dev/null | head -1)" 2>/dev/null'
check "both scripts ran to the end" 'grep -q "^DONE" "$A/ui.log" && grep -q "^DONE" "$B/ui.log"'
CA="$A/cfg/fceux.cfg"; CB="$B/cfg/fceux.cfg"
check "host options saved (SDL.FkNetNick, Port, Host, Directory, ListGame)" 'grep -q "^SDL.FkNetNick = UiHost$" "$CA" && grep -q "^SDL.FkNetPort = $PORT1$" "$CA" && grep -q "^SDL.FkNetHost = 1$" "$CA" && grep -q "^SDL.FkNetDirectory = 127.0.0.1:$DIRPORT$" "$CA" && grep -q "^SDL.FkNetListGame = 1$" "$CA" && grep -q "^SDL.FkNetDirectoryTls = 0$" "$CA"'
check "guest options saved (SDL.FkNetAddress, Host 0, Nick)" 'grep -q "^SDL.FkNetAddress = 127.0.0.1:$PORT1$" "$CB" && grep -q "^SDL.FkNetHost = 0$" "$CB" && grep -q "^SDL.FkNetNick = UiGuest$" "$CB"'
for P in "$A" "$B"; do
	M=$(ls "$P"/movies/*netplay*.fm2 2>/dev/null | head -1)
	check "$(basename $P): automatic movie with authors, comment netplay and both chat subtitles" '[ -n "$M" ] && grep -q "^comment author UiHost, UiGuest" "$M" && grep -q "^comment netplay " "$M" && grep -Eq "^subtitle [0-9]+ UiGuest: hello game" "$M" && grep -Eq "^subtitle [0-9]+ UiHost: hello from host" "$M"'
done

# Player 2's A button (guest, local F key) in the guest's movie while F went to the Chat window
# (none) and while it went to the game window (control). Frames from the logged status lines.
KEYS=$(python3 - "$B/ui.log" "$(ls "$B"/movies/*netplay*.fm2 2>/dev/null | head -1)" <<'PY'
import re, sys
frames = [int(m.group(1)) for m in re.finditer(r'^TEXT fkNetStatus 1 Playing as P2\. Frame (\d+)', open(sys.argv[1]).read(), re.M)]
rows = [l for l in open(sys.argv[2]).read().splitlines() if re.match(r'^\|\d\|', l)] if sys.argv[2] else []
def pressed(a, b): return sum(1 for f in range(max(0, a), min(b + 1, len(rows))) if 'A' in rows[f].split('|')[3])
if len(frames) < 4 or not rows: print('missing frames %s rows %d' % (frames, len(rows)))
else: print('chat %d-%d: %d, game %d-%d: %d' % (frames[-4], frames[-3], pressed(frames[-4] - 10, min(frames[-3] + 30, frames[-2] - 1)), frames[-2], frames[-1], pressed(frames[-2], frames[-1] + 30)))
PY
)
check "letter keys in the Chat window do not reach the game; in the game window they do ($KEYS)" 'echo "$KEYS" | grep -Eq "^chat [0-9]+-[0-9]+: 0, game [0-9]+-[0-9]+: [1-9]"'

# ---- round 2: Data encryption, custom certificate, trust prompt --------------------------------
if command -v openssl >/dev/null 2>&1; then
	A=$OUT/host2; B=$OUT/guest2
	peer "$A"; peer "$B"
	openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes -keyout "$A/key.pem" -out "$A/cert.pem" \
		-days 2 -subj "/CN=fceuxk-ui-test" >/dev/null 2>&1
	printf 'SDL.FkNetCertificate = %s\nSDL.FkNetPrivateKey = %s\n' "$A/cert.pem" "$A/key.pem" >>"$A/cfg/fceux.cfg"
	cat >"$A/script.txt" <<EOF
menu encryption
wait fkNetSecurityDialog 10
set fkNetEncryption Data
menu advanced
wait fkNetAdvancedDialog 10
log fkNetCertStatus
menu network
wait fkNetDialog 10
set fkNetHost 1
set fkNetPort $PORT2
set fkNetNick TlsHost
set fkNetRollback 1
click fkNetConnect
wait fkNetStatus 15 Waiting for a player
wait fkNetStatus 90 2 players connected
click fkNetConnect
wait fkNetStatus 30 Playing as P1
menu encryption
wait fkNetConnections 15 TLS
log fkNetConnections
log fkNetSecurityNote
wait fkNetStatus 60 Frame ([3-9][0-9]{2}|[0-9]{4,}),
shot fkNetSecurityDialog $OUT/r2-host-encryption.png
menu disconnect
wait fkNetCancel 20 ^Close\$
sleep 2000
quit
EOF
	cat >"$B/script.txt" <<EOF
menu network
wait fkNetDialog 10
set fkNetJoin 1
set fkNetAddress 127.0.0.1:$PORT2
set fkNetNick TlsGuest
sleep 1500
click fkNetConnect
wait fkNetTrust 30
log fkNetTrust
shot fkNetTrust $OUT/r2-guest-trust.png
click fkNetTrustYes
wait fkNetStatus 30 (Joined|Playing) as P2
menu encryption
wait fkNetFingerprint 15 [0-9a-fA-F]{2}
log fkNetFingerprint
wait fkNetStatus 60 Playing as P2
wait fkNetConnections 15 TLS
log fkNetConnections
wait fkNetCancel 90 ^Close\$
sleep 2000
quit
EOF
	launch "$A" "$A/script.txt" "$A/roms/netplay-test.nes"; PA=$LAST
	sleep 1
	launch "$B" "$B/script.txt" "$B/roms/netplay-test.nes"; PB=$LAST
	finish $PA 150; finish $PB 30
	show_fails "$A"; show_fails "$B"
	check "host uses the custom certificate" 'grep -q "TEXT fkNetCertStatus 1 Custom certificate: $A/cert.pem" "$A/ui.log"'
	check "guest gets the fingerprint trust prompt and accepts it" 'ok "$B" "wait fkNetTrust" && ok "$B" "click fkNetTrustYes" && ok "$B" "wait fkNetStatus 30 (Joined|Playing) as P2"'
	check "guest Encryption window shows the host fingerprint" 'ok "$B" "wait fkNetFingerprint"'
	check "Data encryption: TLS lobby connection, plaintext gameplay" 'grep -q "TEXT fkNetConnections 1 .*TLSv1.3.*plaintext gameplay" "$A/ui.log" && grep -q "TEXT fkNetConnections 1 .*TLSv1.3" "$B/ui.log"'
	check "encrypted rollback game ran and ended from the menu" 'ok "$A" "wait fkNetStatus 60 Frame" && ok "$A" "wait fkNetCancel 20 ^Close" && ok "$B" "wait fkNetCancel 90 ^Close"'
else
	echo "SKIP: round 2 (openssl not found)"
fi

# ---- round 3: fceuxk:// join links ---------------------------------------------------------------
C=$OUT/link; D=$OUT/badlink
peer "$C"; peer "$D"
cat >"$C/script.txt" <<EOF
wait fkNetDialog 15
wait fkNetStatus 10 Press Connect to join 127.0.0.1:4777 \(UDP\)
log fkNetJoin
log fkNetAddress
log fkNetProtocol
log fkNetStatus
shot fkNetDialog $OUT/r3-link.png
quit
EOF
cat >"$D/script.txt" <<EOF
sleep 3000
quit
EOF
launch "$C" "$C/script.txt" "fceuxk://127.0.0.1:4777/?transport=udp"; PC=$LAST
launch "$D" "$D/script.txt" "fceuxk://127.0.0.1:80"; PD=$LAST
finish $PC 30; finish $PD 30
show_fails "$C"
check "an fceuxk:// link opens Network Play in Join mode with the address" 'grep -q "TEXT fkNetJoin 1 .*\[x\]" "$C/ui.log" && grep -q "TEXT fkNetAddress 1 127.0.0.1:4777$" "$C/ui.log"'
check "?transport=udp selects UDP" 'grep -q "TEXT fkNetProtocol 1 UDP" "$C/ui.log"'
check "the link instance ran its script to the end" 'grep -q "^DONE" "$C/ui.log"'
check "a link with a port below 1024 opens no session and does not exit" 'grep -q "^DONE" "$D/ui.log" && ! grep -q "TEXT fkNetAddress .*127.0.0.1:80" "$D/ui.log"'

echo "Screenshots: $OUT/*.png"
echo "$([ $fails -eq 0 ] && echo 'ALL PASSED' || echo "FAILED: $fails")"
exit $fails
