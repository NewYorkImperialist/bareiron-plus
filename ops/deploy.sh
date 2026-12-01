#!/bin/bash
# One-step deploy: VM proxy (if it changed) + board firmware, never left split.
#   ./deploy.sh <release-folder-name> [--force]   (--force: flash even with players on)
# - refuses with players online unless --force
# - always clears .maintenance and restarts logger.py on exit, even on failure
# - deploys tp.tgz only if it differs from what is live; if the flash then fails,
#   the old proxy is put back so board and proxy never disagree
# - writes CURRENT/PREVIOUS/FLASHED_AT only after a verified flash
# - saves the release's source snapshot (src/include/relay/sdkconfig) if LIVE_TREE is set
set -u
cd "$(dirname "$0")"
REL="releases/${1:?usage: deploy.sh <release> [--force]}"; FORCE="${2:-}"
SSH="ssh -i $HOME/.ssh/oci_relay -o ConnectTimeout=10 ubuntu@129.159.94.215"
PY=~/.platformio/penv/bin/python; ESPTOOL=~/.platformio/packages/tool-esptoolpy/esptool.py
for f in bootloader.bin partitions.bin firmware.bin; do [ -f "$REL/$f" ] || { echo "missing $REL/$f"; exit 1; }; done
if [ "$FORCE" != "--force" ] && [ "$(/usr/bin/python3 -I online.py | tail -1)" != "0" ]; then echo "players online; use --force"; exit 1; fi
cleanup () { rm -f .maintenance; pgrep -f logger.py >/dev/null || (nohup "$PY" -I logger.py >/dev/null 2>&1 &); }
trap cleanup EXIT
touch .maintenance
name=$(basename "$REL"); proxy_changed=0
if [ -f "$REL/tp.tgz" ]; then
  new=$(shasum "$REL/tp.tgz" | cut -c1-40); old=$(cat releases/LIVE_PROXY_SHA 2>/dev/null)
  if [ "$new" != "$old" ]; then
    echo "deploying proxy ($name)"
    scp -i ~/.ssh/oci_relay -q "$REL/tp.tgz" ubuntu@129.159.94.215:/tmp/tp-deploy.tgz || exit 1
    $SSH 'set -e; sudo rm -rf /opt/bareiron-terrain-proxy.prev; sudo cp -a /opt/bareiron-terrain-proxy /opt/bareiron-terrain-proxy.prev; rm -rf /tmp/tpd && mkdir /tmp/tpd && tar xzf /tmp/tp-deploy.tgz -C /tmp/tpd; cd /tmp/tpd/bareiron-terrain-proxy && sudo bash install.sh >/tmp/tpd.log 2>&1; systemctl is-active bareiron-terrain-proxy' || { echo "PROXY DEPLOY FAILED"; exit 1; }
    proxy_changed=1
  fi
fi
pkill -f logger.py; sleep 1
PORT=$(ls /dev/cu.usbserial-* 2>/dev/null | head -1)
ok=$("$PY" "$ESPTOOL" --chip esp32 --port "$PORT" --baud 460800 write_flash 0x1000 "$REL/bootloader.bin" 0x8000 "$REL/partitions.bin" 0x10000 "$REL/firmware.bin" 2>&1 | grep -c "Hash of data verified")
if [ "$ok" != "3" ]; then
  echo "FLASH FAILED ($ok/3 verified)"
  if [ $proxy_changed = 1 ]; then echo "reverting proxy"; $SSH 'sudo rm -rf /opt/bareiron-terrain-proxy && sudo mv /opt/bareiron-terrain-proxy.prev /opt/bareiron-terrain-proxy && sudo systemctl restart bareiron-terrain-proxy'; fi
  exit 1
fi
cur=$(cat releases/CURRENT 2>/dev/null); [ "$cur" != "$name" ] && echo "$cur" > releases/PREVIOUS
echo "$name" > releases/CURRENT; date +%s > releases/FLASHED_AT
[ $proxy_changed = 1 ] && echo "$new" > releases/LIVE_PROXY_SHA
[ -n "${LIVE_TREE:-}" ] && [ ! -f "$REL/source.tgz" ] && tar czf "$REL/source.tgz" -C "$LIVE_TREE" --exclude include/secrets.h src include relay sdkconfig.defaults sdkconfig.esp32dev platformio.ini 2>/dev/null
nohup "$PY" -I logger.py >/dev/null 2>&1 &
sleep 30
tail -c 4000 serial.log | LC_ALL=C tr -d '\000' | grep -a -E "reset reason|MUX\] Link up|Guru|abort" | tail -3
echo "- $(date +%H:%M) deploy.sh: $name live (proxy changed: $proxy_changed)" >> overnight-log.md
