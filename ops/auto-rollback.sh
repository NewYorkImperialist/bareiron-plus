#!/bin/bash
# Automatic rollback after a bad flash. Called by server-alert.sh each time it
# sees a crash reboot (PANIC, watchdog, brownout, Guru Meditation).
#
# Rolls back to releases/PREVIOUS only when ALL of these hold:
#   - 2 or more crash reboots within 60 minutes of the last flash
#     (releases/FLASHED_AT, written by every flash)
#   - nobody is online
#   - no automatic rollback in the last 24 hours
#   - CURRENT and PREVIOUS have the same save format (releases/<name>/FORMAT,
#     default "v1"); across a format change it only notifies, because going
#     back needs a world-backup restore that a person should decide on
# Otherwise it only notifies. Every action is logged in overnight-log.md.
#
#   ./auto-rollback.sh crash     record a crash and decide (what server-alert.sh runs)
#   ./auto-rollback.sh status    show what it would do now
set -u
cd "$(dirname "$0")"
REL=releases
PY=~/.platformio/penv/bin/python
ESPTOOL=~/.platformio/packages/tool-esptoolpy/esptool.py
SSH="ssh -i $HOME/.ssh/oci_relay -o ConnectTimeout=10 -o BatchMode=yes ubuntu@129.159.94.215"

notify () {
  echo "$(date '+%F %T') rollback: $1" >> alerts.log
  /usr/bin/osascript -e "display notification \"$1\" with title \"bareiron: auto-rollback\" sound name \"Basso\"" >/dev/null 2>&1
}
logline () { echo "- $(date '+%H:%M') AUTO-ROLLBACK: $1" >> overnight-log.md; }

now=$(date +%s)
cur=$(cat $REL/CURRENT 2>/dev/null); prev=$(cat $REL/PREVIOUS 2>/dev/null)
flashed=$(cat $REL/FLASHED_AT 2>/dev/null || echo 0)
fmt () { cat "$REL/$1/FORMAT" 2>/dev/null || echo v1; }

[ "${1:-}" = "crash" ] && echo "$now" >> .crashes
recent=$(awk -v f="$flashed" -v n="$now" '$1 >= f && $1 <= f + 3600 && $1 <= n' .crashes 2>/dev/null | wc -l | tr -d ' ')
last_rb=$(cat .last-rollback 2>/dev/null || echo 0)

if [ "${1:-}" = "status" ]; then
  echo "current=$cur previous=$prev formats=$(fmt "$cur")/$(fmt "$prev") crashes-since-flash(60min)=$recent last-rollback=$(( (now-last_rb)/3600 ))h ago"
  exit 0
fi

[ "$recent" -ge 2 ] || exit 0
[ -n "$cur" ] && [ -n "$prev" ] && [ -f "$REL/$prev/firmware.bin" ] || { notify "2 crashes after flashing $cur, but no previous release is recorded. Check the board."; exit 0; }
if [ $((now - last_rb)) -lt 86400 ]; then notify "$cur crashed again; already rolled back once today, so leaving it. Check the board."; exit 0; fi
if [ "$(fmt "$cur")" != "$(fmt "$prev")" ]; then
  notify "$cur crashed twice. Rolling back to $prev needs a world restore (save format changed), so not doing it automatically."
  logline "$cur crashed twice after flashing; NOT rolled back (format $(fmt "$cur") vs $(fmt "$prev")). Needs you."
  exit 0
fi
online=$(/usr/bin/python3 -I online.py 2>/dev/null)
if [ "$online" != "0" ]; then notify "$cur crashed twice; ${online:-?} player(s) online, so not rolling back. Check the board."; exit 0; fi

# Roll back: proxy first (the old firmware falls back safely if they briefly differ), then the board
touch .maintenance
echo "$now" > .last-rollback
ok=1
scp -i ~/.ssh/oci_relay -q "$REL/$prev/tp.tgz" ubuntu@129.159.94.215:/tmp/tp-rollback.tgz \
  && $SSH 'set -e; rm -rf /tmp/tprb && mkdir /tmp/tprb && tar xzf /tmp/tp-rollback.tgz -C /tmp/tprb; cd /tmp/tprb/bareiron-terrain-proxy && sudo bash install.sh >/dev/null 2>&1; systemctl is-active bareiron-terrain-proxy' >/dev/null \
  || ok=0
PORT=$(ls /dev/cu.usbserial-* 2>/dev/null | head -1)
pkill -f logger.py; sleep 1
"$PY" "$ESPTOOL" --chip esp32 --port "$PORT" --baud 460800 write_flash \
  0x1000 "$REL/$prev/bootloader.bin" 0x8000 "$REL/$prev/partitions.bin" 0x10000 "$REL/$prev/firmware.bin" >/dev/null 2>&1 || ok=0
nohup "$PY" -I logger.py >/dev/null 2>&1 &
rm -f .maintenance
if [ $ok = 1 ]; then
  echo "$prev" > $REL/CURRENT; echo "$cur" > $REL/PREVIOUS; date +%s > $REL/FLASHED_AT
  notify "$cur crashed twice within an hour; rolled back to $prev."
  logline "$cur crashed $recent times within 60 min of flashing; rolled back board + proxy to $prev."
else
  notify "Rollback from $cur to $prev FAILED partway. Check the board and the VM proxy."
  logline "rollback from $cur to $prev FAILED partway (proxy or flash step). Needs you."
fi
