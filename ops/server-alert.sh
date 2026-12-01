#!/bin/bash
# Local crash / outage alerts for the bareiron board (macOS notifications only,
# nothing leaves this Mac). Run every 2 minutes by launchd
# (~/Library/LaunchAgents/net.jaydenlin.bareiron-alert.plist).
#
# Alerts when:
#   - the board reboots for a crash reason (PANIC, TASK_WDT, INT_WDT, WDT,
#     BROWNOUT, unknown) or prints a Guru Meditation / abort
#   - the server stops answering the status ping 3 checks in a row (~6 min),
#     and again when it comes back
# Quiet while ./.maintenance exists (flashing, world backups): touch it before
# planned downtime and remove it after.
#
#   ./server-alert.sh          one check (what launchd runs)
#   ./server-alert.sh test     send a test notification
set -u
export LC_ALL=C
cd "$(dirname "$0")"
STATE=.alert-state
LOG=alerts.log
SERIAL=serial.log

notify () {
  echo "$(date '+%F %T') $1: $2" >> "$LOG"
  /usr/bin/osascript -e "display notification \"$2\" with title \"bareiron: $1\" sound name \"Basso\"" >/dev/null 2>&1
}

[ "${1:-}" = "test" ] && { notify "test" "alerts are working"; exit 0; }

offset=0; fails=0; down=0
if [ -f "$STATE" ]; then . "$STATE"
else offset=$(stat -f %z "$SERIAL" 2>/dev/null || echo 0)   # first run: skip history
fi

# 1. New crash lines in the serial log since the last check
if [ -f "$SERIAL" ]; then
  size=$(stat -f %z "$SERIAL")
  [ "$offset" -gt "$size" ] && offset=0   # log was replaced
  if [ "$size" -gt "$offset" ]; then
    new=$(tail -c +$((offset + 1)) "$SERIAL" | head -c $((size - offset)) | tr -d '\000')
    offset=$size
    crash=$(printf '%s\n' "$new" | grep -a -o -E "\[BOOT\] reset reason: (PANIC|TASK_WDT|INT_WDT|WDT|BROWNOUT|unknown)" | tail -1)
    guru=$(printf '%s\n' "$new" | grep -a -m1 -o -E "Guru Meditation Error[^[:cntrl:]]*|abort\(\) was called[^[:cntrl:]]*")
    if [ -n "$crash" ]; then
      notify "CRASH" "Board rebooted: ${crash##*: }. See serial.log and run ./watch-server.sh"
    elif [ -n "$guru" ]; then
      notify "CRASH" "$guru"
    fi
    [ -n "$crash$guru" ] && { nohup /usr/bin/python3 -I crash-decode.py >/dev/null 2>&1 & }   # backtrace -> crashes/, alerts.log
    # Two crashes soon after a flash -> auto-rollback.sh decides (see its header)
    if [ -n "$crash$guru" ] && [ ! -f .maintenance ]; then
      nohup ./auto-rollback.sh crash >/dev/null 2>&1 &
    fi
  fi
fi

# 2. Is the server answering?
if [ ! -f .maintenance ]; then
  if /usr/bin/python3 -I online.py >/dev/null 2>&1; then
    [ "$down" = 1 ] && notify "back up" "Server is answering again"
    fails=0; down=0
  else
    fails=$((fails + 1))
    if [ "$fails" -ge 3 ] && [ "$down" = 0 ]; then
      notify "DOWN" "No answer from mc.jaydenlin.net for ~$((fails * 2)) minutes"
      down=1
    fi
  fi
fi

# 3. Leftovers from a deploy that didn't finish (e.g. the session died mid-flash)
now=$(date +%s); guard="${guard:-}"; g=""
if [ -f .maintenance ] && [ $((now - $(stat -f %m .maintenance))) -gt 900 ]; then
  g="maint"; [[ "$guard" != *maint* ]] && notify "STUCK DEPLOY" ".maintenance is over 15 min old: alerts are muted. Finish the deploy or rm it"
fi
if ! pgrep -f logger.py >/dev/null || [ $((now - $(stat -f %m "$SERIAL" 2>/dev/null || echo 0))) -gt 600 ]; then
  g="$g logger"; [[ "$guard" != *logger* ]] && notify "NO SERIAL LOG" "logger.py is not running or serial.log is stale: crashes won't be seen"
  # Restart it unless a deploy holds the serial port
  if [ ! -f .maintenance ] && ! pgrep -f logger.py >/dev/null && ls /dev/cu.usbserial-* >/dev/null 2>&1; then
    nohup ~/.platformio/penv/bin/python -I logger.py >/dev/null 2>&1 &
    echo "$(date '+%F %T') logger.py restarted" >> "$LOG"
  fi
fi
# Every 10 min, on the VM:
#  - board/proxy mismatch: proxy falls back to slow board-sent chunks
#  - board link: Velocity answers status pings even with no board behind it,
#    so check 2 can't see a dead/unpowered board; no TCP on :25565 at all means
#    the board isn't connected (it holds one link open even with 0 players)
if [ $(( now / 60 % 10 )) -lt 2 ]; then
  vm=$(ssh -i ~/.ssh/oci_relay -o ConnectTimeout=8 -o BatchMode=yes ubuntu@129.159.94.215 \
       'journalctl -u bareiron-terrain-proxy --since "-15 min" --no-pager 2>/dev/null | grep -q "differs from ours" && echo FP; ss -Htn state established "( sport = :25565 )" | grep -q . || echo NOLINK; echo OK')
  if [[ "$vm" == *FP* ]]; then
    g="$g fp"; [[ "$guard" != *fp* ]] && notify "MISMATCH" "Terrain proxy and board firmware disagree: chunks are slow. Redeploy with ./deploy.sh"
  fi
  if [[ "$vm" == *NOLINK* ]] && [ ! -f .maintenance ]; then
    g="$g nolink"; [[ "$guard" != *nolink* ]] && notify "BOARD OFFLINE" "The board isn't connected to the VM relay: nobody can play. Check its power/WiFi"
  elif [[ "$vm" == *OK* ]] && [[ "$vm" != *NOLINK* ]] && [[ "$guard" == *nolink* ]]; then
    notify "board back" "The board is connected to the VM again"
  fi
else
  [[ "$guard" == *fp* ]] && g="$g fp"
  [[ "$guard" == *nolink* ]] && g="$g nolink"
fi
guard=$(echo $g)

printf 'offset=%s\nfails=%s\ndown=%s\nguard="%s"\n' "$offset" "$fails" "$down" "$guard" > "$STATE"
