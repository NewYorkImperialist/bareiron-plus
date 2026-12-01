#!/bin/bash
# Read-only health check of the Oracle relay VM: the three services, their
# memory, recent restarts and errors, VM memory and disk, and the board's
# reachability. Changes nothing.
#   ./vm-health.sh
set -u
cd "$(dirname "$0")"
echo "== server ping"
/usr/bin/python3 -I online.py 2>&1 | tail -1 | sed 's/^/players online: /'
ssh -i ~/.ssh/oci_relay -o ConnectTimeout=10 -o BatchMode=yes ubuntu@129.159.94.215 'bash -s' <<'EOF'
echo "== VM"
uptime
free -m | awk 'NR==2 {printf "memory: %d MB used of %d, %d MB available\n", $3, $2, $7}'
df -h / | awk 'NR==2 {print "disk: " $3 " used of " $2 " (" $5 ")"}'
for s in velocity bareiron-terrain-proxy bareiron-relay; do
  echo "== $s"
  state=$(systemctl is-active $s)
  pid=$(systemctl show -p MainPID --value $s)
  since=$(systemctl show -p ActiveEnterTimestamp --value $s)
  restarts=$(systemctl show -p NRestarts --value $s)
  rss=$( [ "$pid" != 0 ] && ps -o rss= -p "$pid" | awk '{printf "%d MB", $1/1024}')
  echo "state: $state since $since, restarts: $restarts, memory: ${rss:-?}"
  journalctl -u $s --since "-6h" --no-pager -q 2>/dev/null \
    | grep -i -E "error|exception|traceback|killed|oom|refused|timed out" | tail -3 | sed 's/^/  recent: /'
done
echo "== OOM kills (24 h)"
journalctl -k --since "-24h" --no-pager -q 2>/dev/null | grep -i -c "out of memory" || true
EOF
