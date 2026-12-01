#!/usr/bin/env bash
# Installs the terrain proxy on the relay VM from an unpacked bundle
# (make_bundle.sh): builds libbareiron_terrain.so, checks it, copies it with
# proxy.py to /opt/bareiron-terrain-proxy and starts the systemd service on
# 127.0.0.1:25567. Does NOT touch Velocity: point its esp32 server at
# 127.0.0.1:25567 yourself when you want to switch (see the service file).
#
#   sudo bash install.sh
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
DEST=/opt/bareiron-terrain-proxy

if ! command -v cc >/dev/null && ! command -v gcc >/dev/null; then
  echo "No C compiler. Install one first:  sudo apt-get install -y gcc libc6-dev" >&2
  exit 1
fi
command -v cc >/dev/null || export CC=gcc
python3 -c 'import sys; assert sys.version_info >= (3, 7), sys.version' \
  || { echo "python3 3.7+ needed" >&2; exit 1; }

echo "== building the terrain library from the bundled board sources"
bash "$HERE/build.sh" "$HERE"
echo "== checking the proxy's copy of block changes against the board's code"
OPS=400 bash "$HERE/test_mirror.sh" "$HERE"

mkdir -p "$DEST"
install -m 0644 "$HERE/proxy.py" "$HERE/libbareiron_terrain.so" "$DEST/"
install -m 0644 "$HERE/bareiron-terrain-proxy.service" /etc/systemd/system/
systemctl daemon-reload
systemctl enable bareiron-terrain-proxy >/dev/null 2>&1
systemctl restart bareiron-terrain-proxy
sleep 1
systemctl --no-pager --lines=5 status bareiron-terrain-proxy || true
echo
echo "Installed. Velocity still talks to the relay directly until you change"
echo "/opt/velocity/velocity.toml: esp32 = \"127.0.0.1:25567\", then restart Velocity."
