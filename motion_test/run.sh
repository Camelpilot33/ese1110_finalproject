#!/usr/bin/env bash
# Flash the PIR test sketch and print its output. Usage: motion_test/run.sh [port]
set -euo pipefail
cd "$(dirname "$0")"
PORT="${1:-$(ls /dev/ttyUSB* /dev/ttyACM* 2>/dev/null | head -1)}"
[ -n "$PORT" ] || { echo "no board found"; exit 1; }
FQBN=esp32:esp32:esp32c6
arduino-cli compile --fqbn "$FQBN" --build-path build .
arduino-cli upload --fqbn "$FQBN" -p "$PORT" --input-dir build .
exec arduino-cli monitor -p "$PORT" -c baudrate=115200 --quiet
