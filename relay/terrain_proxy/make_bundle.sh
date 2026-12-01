#!/usr/bin/env bash
# Packs the terrain proxy and the board sources it compiles into a tarball
# for the relay VM. The board sources must be the ones the flashed firmware
# was built from (the proxy checks the first chunk of every sync against
# the board and leaves the chunks to the board if they differ).
#
#   ./make_bundle.sh OUT.tar.gz [BAREIRON_SOURCE_DIR]
#
# secrets.h is NOT bundled: include/secrets.example.h goes in its place.
set -eu
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
OUT="$1"
SRC="$(cd "${2:-$HERE/../..}" && pwd)"
STAGE="$(mktemp -d)/bareiron-terrain-proxy"
mkdir -p "$STAGE/src" "$STAGE/include"
cp "$SRC"/src/*.c "$STAGE/src/"
# Sources included by other sources (src/ow_loot.inc)
for f in "$SRC"/src/*.inc; do [ -f "$f" ] && cp "$f" "$STAGE/src/"; done
cp "$SRC"/include/*.h "$STAGE/include/"
rm -f "$STAGE/include/secrets.h"
cp "$SRC/include/secrets.example.h" "$STAGE/include/secrets.h"
for f in proxy.py tplib.c tp_shim.h build.sh test_mirror.c test_mirror.sh install.sh bareiron-terrain-proxy.service; do
  cp "$HERE/$f" "$STAGE/"
done
for f in include/registries.h src/registries.c; do
  [ -f "$STAGE/$f" ] || { echo "missing generated $f" >&2; exit 1; }
done
( cd "$(dirname "$STAGE")" && tar czf - bareiron-terrain-proxy ) > "$OUT"
echo "bundle $OUT ($(du -h "$OUT" | cut -f1)) from $SRC"
