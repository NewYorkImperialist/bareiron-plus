#!/bin/bash
# Restarts the bareiron ESP32 board and keeps serial logging running.
cd "$(dirname "$0")"
pkill -f logger.py
sleep 1
nohup ~/.platformio/penv/bin/python -I logger.py reset >/dev/null 2>&1 &
echo "Board restarting; ready in about 15 seconds."
