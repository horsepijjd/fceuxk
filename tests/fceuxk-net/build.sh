#!/bin/sh
# Builds and runs the FCEUXK netplay loopback test on Linux or macOS.
#   tests/fceuxk-net/build.sh <wolfssl-build-dir> [group]
# <wolfssl-build-dir> holds libwolfssl.a and wolfssl/options.h, for example the "wolfssl"
# directory of a CMake build of FCEUXK (FCEUXK_BUNDLED_WOLFSSL=ON) after
# "cmake --build <build> --target wolfssl". The executable goes to build/tests/posix.
set -e
root=$(cd "$(dirname "$0")/../.." && pwd)
wolf=${1:?usage: build.sh <wolfssl-build-dir> [group]}
out="$root/build/tests/posix"
mkdir -p "$out"
cd "$out"
for f in api directory netutil rollback session socket tls udp; do
	${CXX:-g++} -std=c++17 -O2 -Wall -Wextra -DFCEUXK_HAVE_WOLFSSL -I"$wolf" -I"$root/third_party/wolfssl" -I"$root/src" \
		-c "$root/src/fceuxk/net/$f.cpp" -o "$f.o"
done
${CXX:-g++} -std=c++17 -O2 -Wall -Wextra -DFCEUXK_HAVE_WOLFSSL -I"$wolf" -I"$root/third_party/wolfssl" -I"$root/src" \
	-c "$root/tests/fceuxk-net/net_test.cpp" -o net_test.o
${CXX:-g++} -o fceuxk-net-test *.o "$wolf/libwolfssl.a" -lpthread -lm
echo "Built $out/fceuxk-net-test"
./fceuxk-net-test ${2:-}
