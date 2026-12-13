#!/bin/sh
# Builds and runs the Kaillera protocol loopback test with g++ (Linux/WSL/macOS).
# Usage: tests/fceuxk/run_kaillera_sync.sh  (from the repository root). Needs zlib.
set -e
out="${TMPDIR:-/tmp}/fceuxk-test"
mkdir -p "$out"
zlib="-lz"
# Some systems only have the runtime library (no libz.so development link).
if ! printf 'int main(){return 0;}' | g++ -x c++ - -lz -o "$out/zcheck" 2>/dev/null; then
	zlib="-l:libz.so.1"
fi
g++ -std=c++11 -O1 -Wall -Wextra -Isrc/fceuxk -o "$out/kaillera_sync_test" \
	tests/fceuxk/kaillera_sync_test.cpp src/fceuxk/kaillera_sync.cpp src/fceuxk/sha256.cpp $zlib
"$out/kaillera_sync_test"
