#!/bin/sh
set -eu

HERE="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"
PREFIX="${CROSS_COMPILE:-/home/ubuntu/ingenic-toolchain/mips-xburst2-linux-toolchain-r6.0.0/bin/mips-xburst2-linux-gnu-}"

[ -x "${PREFIX}gcc" ] || {
    echo "MIPS compiler not found: ${PREFIX}gcc" >&2
    exit 1
}

make -C "$HERE" clean
make -C "$HERE" CROSS_COMPILE= test
make -C "$HERE" clean
make -C "$HERE" CROSS_COMPILE="$PREFIX" all install

BIN="$HERE/../bin/oc-wled-native"
file "$BIN"
file "$BIN" | grep -q 'MIPS' || {
    echo "Build output is not a MIPS executable." >&2
    exit 1
}
echo "MIPS binary ready: $BIN"
