#!/bin/bash
# Builds the native Kaillera backend tests (no emulator) and runs them over loopback UDP:
#   0. test_kaillera_server.cpp against the scripted server test_kaillera_server.py (python3);
# then two test_kaillera_p2p.cpp clients against each other:
#   1. host + join: game start, lockstep input exchange, chat, end of game, drop callback;
#   2. host + joinbad: a peer whose ROM list lacks the host's game is refused.
# Usage: run_kaillera_tests.sh [port]     Needs g++ (or $CXX) with C++11 and pthreads.
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
SRC=$HERE/../../src/fceuxk/kaillera
OUT=${TMPDIR:-/tmp}/fceuxk-kaillera-p2p
PORT=${1:-27886}
mkdir -p "$OUT"
${CXX:-g++} -std=c++11 -O1 -g -Wall -Wno-unused-variable -Wno-unused-but-set-variable -pthread -o "$OUT/test_kaillera_p2p" \
	"$HERE/test_kaillera_p2p.cpp" "$SRC/native.cpp" \
	"$SRC/n02/common/k_socket.cpp" "$SRC/n02/core/p2p_core.cpp" \
	"$SRC/n02/kcore/kaillera_core.cpp" 2>"$OUT/build.log" || { cat "$OUT/build.log"; exit 2; }
grep -E 'warning|error' "$OUT/build.log" | grep -v '/n02/' | head -20
${CXX:-g++} -std=c++11 -O1 -g -Wall -pthread -o "$OUT/test_kaillera_server" \
	"$HERE/test_kaillera_server.cpp" "$SRC/native.cpp" \
	"$SRC/n02/common/k_socket.cpp" "$SRC/n02/core/p2p_core.cpp" \
	"$SRC/n02/kcore/kaillera_core.cpp" 2>"$OUT/build2.log" || { cat "$OUT/build2.log"; exit 2; }

run_pair() {
	local guest=$1
	"$OUT/test_kaillera_p2p" host "$PORT" >"$OUT/host.log" 2>&1 &
	local hp=$!
	sleep 0.5
	timeout 60 "$OUT/test_kaillera_p2p" "$guest" 127.0.0.1 "$PORT" >"$OUT/$guest.log" 2>&1
	local gc=$?
	if [ "$guest" = joinbad ]; then kill $hp 2>/dev/null; wait $hp 2>/dev/null; hc=0
		# n02 v0.18 peer-to-peer sends the game after the login, so the host sees the peer join and
		# leave again; it must never start a game with it.
		if grep -q "PASS: gameCallback called" "$OUT/host.log"; then echo "FAIL: host started a game with the refused peer"; hc=1; fi
	else timeout 60 tail --pid=$hp -f /dev/null; wait $hp; hc=$?; fi
	cat "$OUT/host.log" "$OUT/$guest.log"
	echo "host exit $hc, $guest exit $gc"
	[ $hc -eq 0 ] && [ $gc -eq 0 ]
}

fails=0
echo "== scripted server"; python3 "$HERE/test_kaillera_server.py" "$OUT/test_kaillera_server" || fails=$((fails+1))
echo "== host + join"; run_pair join || fails=$((fails+1))
echo "== host + joinbad"; run_pair joinbad || fails=$((fails+1))
echo "$([ $fails -eq 0 ] && echo 'ALL PASSED' || echo "FAILED: $fails")"
exit $fails
