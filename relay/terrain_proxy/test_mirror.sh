#!/usr/bin/env bash
# Builds test_mirror.c with the board's sources and runs it in a temporary
# directory (the board code writes its world files to the current directory).
#   ./test_mirror.sh [BAREIRON_SOURCE_DIR]      OPS=4000 by default
# TEST_CFLAGS replaces -O1 -g (e.g. "-O1 -g -fsanitize=address,undefined").
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
if [ $# -ge 1 ]; then SRC="$(cd "$1" && pwd)"
elif [ -d "$HERE/src" ]; then SRC="$HERE"
else SRC="$(cd "$HERE/../.." && pwd)"; fi
TMP="$(mktemp -d)"
SOURCES=""
PACKETS=""
for f in "$SRC"/src/*.c; do
  case "$(basename "$f")" in main.c|tunnel.c) ;; packets.c) PACKETS="$f" ;; *) SOURCES="$SOURCES $f" ;; esac
done
CFLAGS="${TEST_CFLAGS:--O1 -g}"
# packets.c with the section cache hook, as build.sh does
# shellcheck disable=SC2086
"${CC:-cc}" $CFLAGS -w -I"$SRC/include" -include "$HERE/tp_shim.h" -DTP_IN_PACKETS_C -c "$PACKETS" \
  -o "$TMP/packets.o" || { rm -rf "$TMP"; exit 2; }
# shellcheck disable=SC2086
"${CC:-cc}" $CFLAGS -w -I"$SRC/include" -include "$HERE/tp_shim.h" $SOURCES "$TMP/packets.o" \
  "$HERE/tplib.c" "$HERE/test_mirror.c" -o "$TMP/test_mirror" -lm || { rm -rf "$TMP"; exit 2; }
# stderr: the board code complains that its world journal isn't open
(cd "$TMP" && ./test_mirror "${OPS:-4000}" 2>/dev/null)
STATUS=$?
rm -rf "$TMP"
exit $STATUS
