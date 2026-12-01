#!/bin/bash
# Live view of what the bareiron board reports: joins, disconnects (with cause),
# memory/tick stats, tunnel status. Ctrl-C to stop.
#   ./watch-server.sh        important events only
#   ./watch-server.sh all    everything the board prints
LOG="$(dirname "$0")/serial.log"
echo "Watching $LOG"
echo "cause -2 = send stalled 25 s (dropped); cause 1 = player left; heap = free memory in bytes (trouble below ~10000)"
if [ "$1" = "all" ]; then
  tail -n 20 -F "$LOG"
else
  tail -n 200 -F "$LOG" | grep -a --line-buffered -E "Player name|Rejected|Disconnected|STATS\]|TUNNEL\]|rst:|Guru|panic|World seed:|Switching|New world|restored"
fi
