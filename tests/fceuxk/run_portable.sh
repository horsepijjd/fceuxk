#!/bin/sh
# Builds and runs the FCEUXK portable self-test with g++ (Linux/WSL/macOS).
# Usage: tests/fceuxk/run_portable.sh  (from the repository root)
set -e
out="${TMPDIR:-/tmp}/fceuxk-test"
mkdir -p "$out"
cmake -DINPUT=src/fceuxk/romdb.bin -DOUTPUT="$out/fk_romdb_blob.cpp" -P src/fceuxk/romdb_embed.cmake
g++ -std=c++11 -O1 -Wall -Wextra -Isrc/fceuxk -o "$out/test_portable" \
	tests/fceuxk/test_portable.cpp src/fceuxk/sha256.cpp src/fceuxk/romdb.cpp "$out/fk_romdb_blob.cpp"
"$out/test_portable"
