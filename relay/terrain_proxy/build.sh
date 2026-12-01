#!/usr/bin/env bash
# Builds libbareiron_terrain.so (Linux) / .dylib (macOS) from the board's
# sources for proxy.py. Run from anywhere:
#
#   ./build.sh [BAREIRON_SOURCE_DIR]
#
# BAREIRON_SOURCE_DIR holds src/ and include/ (default: this directory if it
# has them, as in the VM bundle, else the repo two levels up). include/
# needs registries.h and globals.h; secrets.h is only needed for its
# OWNER_PASSWORD define (the bundle ships the example file).
# Needs a C compiler (cc/gcc/clang). Output goes next to this script
# (or to $TP_OUT).
set -eu
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
if [ $# -ge 1 ]; then SRC="$(cd "$1" && pwd)"
elif [ -d "$HERE/src" ]; then SRC="$HERE"
else SRC="$(cd "$HERE/../.." && pwd)"; fi
CC="${CC:-cc}"
case "$(uname -s)" in
  Darwin) OUT="$HERE/libbareiron_terrain.dylib"; SHARED="-dynamiclib" ;;
  *)      OUT="$HERE/libbareiron_terrain.so";    SHARED="-shared -Wl,--no-undefined" ;;
esac
OUT="${TP_OUT:-$OUT}"
# -fno-semantic-interposition (when the compiler has it): GCC may then
# inline and call directly the library's own global functions (perlin3 into
# noise3, ...), as clang does by default and as in the firmware. It changes
# no results, only speed.
OPT="-O2"
if echo 'int tp_probe;' | "$CC" -fno-semantic-interposition -x c -c -o /dev/null - >/dev/null 2>&1; then
  OPT="$OPT -fno-semantic-interposition"
fi
TMPD="$(mktemp -d)"
trap 'rm -rf "$TMPD"' EXIT
SOURCES=""
PACKETS=""
for f in "$SRC"/src/*.c; do
  case "$(basename "$f")" in
    main.c|tunnel.c) ;;   # the server loop and the relay tunnel aren't needed
    packets.c) PACKETS="$f" ;;
    *) SOURCES="$SOURCES $f" ;;
  esac
done
# packets.c on its own: its section builds go through tplib.c's per-chunk
# section cache (TP_IN_PACKETS_C, see tp_shim.h)
# shellcheck disable=SC2086
"$CC" $OPT -fPIC -w -I"$SRC/include" -include "$HERE/tp_shim.h" -DTP_IN_PACKETS_C \
  -c "$PACKETS" -o "$TMPD/packets.o" ${EXTRA_CFLAGS:-}
# shellcheck disable=SC2086
"$CC" $OPT -fPIC $SHARED -w \
  -I"$SRC/include" -include "$HERE/tp_shim.h" \
  $SOURCES "$TMPD/packets.o" "$HERE/tplib.c" -o "$OUT.tmp" -lm ${EXTRA_CFLAGS:-}
mv -f "$OUT.tmp" "$OUT"
echo "built $OUT from $SRC"
