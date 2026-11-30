#!/usr/bin/env bash
# Flash an ESP32-C6 sensor and assign it a room.
#   scripts/flash.sh            asks for the room number
#   scripts/flash.sh 204        room 204
#   scripts/flash.sh 204 --port /dev/ttyUSB1
# Wi-Fi name, username (only for WPA2-Enterprise networks like AirPennNet) and
# password are asked once and saved in sensor/wifi.env (git-ignored).
# The sensor reports to this computer's current IP; set OBSV_SERVER_URL to override.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
SKETCH="$ROOT/sensor"
TOKEN_FILE="$ROOT/webserver/data/token"
HTTP_PORT="${PORT:-3000}"
ROOM="" SERIAL_PORT=""
die() { echo "error: $*" >&2; exit 1; }

while [ $# -gt 0 ]; do
  case "$1" in
    --port) SERIAL_PORT="$2"; shift 2 ;;
    -h|--help) sed -n '2,8p' "$0"; exit 0 ;;
    *) ROOM="$1"; shift ;;
  esac
done

command -v arduino-cli >/dev/null || die "arduino-cli not found (https://arduino.github.io/arduino-cli/latest/installation/)"
if ! arduino-cli core list | grep -q '^esp32:esp32'; then
  echo "Installing the ESP32 board package (one time)..."
  arduino-cli core update-index --additional-urls https://espressif.github.io/arduino-esp32/package_esp32_index.json
  arduino-cli core install esp32:esp32 --additional-urls https://espressif.github.io/arduino-esp32/package_esp32_index.json
fi

if [ -z "$SERIAL_PORT" ]; then
  SERIAL_PORT="$(ls /dev/ttyACM* /dev/ttyUSB* 2>/dev/null | head -1 || true)"
  [ -n "$SERIAL_PORT" ] || die "no board found; plug it in over USB"
fi
fuser -s "$SERIAL_PORT" 2>/dev/null && die "$SERIAL_PORT is busy; close any serial monitor first"

# Wi-Fi MAC (= the chip's base MAC), to register the board on the network.
ESPTOOL="$(ls -d "$HOME"/.arduino15/packages/esp32/tools/esptool_py/*/esptool 2>/dev/null | sort -V | tail -1 || true)"
if [ -n "$ESPTOOL" ]; then
  MAC="$("$ESPTOOL" --port "$SERIAL_PORT" read-mac 2>/dev/null | sed -n 's/^BASE MAC: *//p' | head -1 || true)"
  [ -n "$MAC" ] && echo "Board Wi-Fi MAC: $MAC (register it on the Wi-Fi network). Shows up as sensor $(tr -d : <<<"${MAC:9}")."
fi

[ -n "$ROOM" ] || read -rp "Room number (e.g. 204): " ROOM
[[ "$ROOM" =~ ^[A-Za-z0-9-]{1,16}$ ]] || die "room must be letters, digits or dashes"

if [ -f "$SKETCH/wifi.env" ]; then
  . "$SKETCH/wifi.env"
else
  read -rp "Wi-Fi name: " WIFI_SSID
  read -rp "Wi-Fi username (blank if the network only has a password): " WIFI_USER
  read -rsp "Wi-Fi password: " WIFI_PASS; echo
  printf 'WIFI_SSID=%q\nWIFI_USER=%q\nWIFI_PASS=%q\n' "$WIFI_SSID" "$WIFI_USER" "$WIFI_PASS" > "$SKETCH/wifi.env"
  chmod 600 "$SKETCH/wifi.env"
fi

IP="$(ip -4 route get 1.1.1.1 | sed -n 's/.* src \([0-9.]*\).*/\1/p')"
SERVER_URL="${OBSV_SERVER_URL:-http://$IP:$HTTP_PORT}"

if [ ! -s "$TOKEN_FILE" ]; then
  mkdir -p "$(dirname "$TOKEN_FILE")"
  node -e 'process.stdout.write(require("crypto").randomBytes(16).toString("hex") + "\n")' > "$TOKEN_FILE"
  chmod 600 "$TOKEN_FILE"
fi

cstr() { printf '"%s"' "$(printf '%s' "$1" | sed 's/\\/\\\\/g; s/"/\\"/g')"; }
cat > "$SKETCH/config.h" <<EOF
// Written by scripts/flash.sh. Do not commit.
#define WIFI_SSID $(cstr "$WIFI_SSID")
#define WIFI_PASS $(cstr "$WIFI_PASS")
#define SERVER_URL $(cstr "$SERVER_URL")
#define ROOM $(cstr "$ROOM")
#define TOKEN $(cstr "$(tr -d '\n' < "$TOKEN_FILE")")
EOF
if [ -n "${WIFI_USER:-}" ]; then echo "#define WIFI_USER $(cstr "$WIFI_USER")" >> "$SKETCH/config.h"; fi

FQBN=esp32:esp32:esp32c6
# Plugged into the C6's own USB port (Espressif vendor id 303a): serial is USB CDC.
udevadm info -q property -n "$SERIAL_PORT" 2>/dev/null | grep -q '^ID_VENDOR_ID=303a' && FQBN="$FQBN:CDCOnBoot=cdc"

echo "Flashing room $ROOM on $SERIAL_PORT, reporting to $SERVER_URL"
START_MS="$(date +%s%3N)"
arduino-cli compile --fqbn "$FQBN" --build-path "$SKETCH/build" "$SKETCH"
arduino-cli upload --fqbn "$FQBN" -p "$SERIAL_PORT" --input-dir "$SKETCH/build" "$SKETCH"

if ! curl -fs "http://localhost:$HTTP_PORT/api/day" >/dev/null; then
  echo "Flashed. The webserver isn't running; start it with scripts/start.sh and the sensor will appear."
  exit 0
fi
echo "Flashed. Waiting for the sensor to report (up to 60 s)..."
for _ in $(seq 60); do
  ID="$(curl -fs "http://localhost:$HTTP_PORT/api/day" | node -e '
    let s = ""; process.stdin.on("data", (c) => (s += c)).on("end", () => {
      const r = JSON.parse(s).rooms.find((r) => r.room === process.argv[1]);
      const d = r && r.devices.find((d) => d.lastSeen >= Number(process.argv[2]));
      if (d) console.log(d.id);
    });' "$ROOM" "$START_MS" || true)"
  if [ -n "$ID" ]; then echo "Sensor $ID is reporting for room $ROOM. Unplug it and put it in the room."; exit 0; fi
  sleep 1
done
echo "No report yet. Check Wi-Fi name/username/password (delete sensor/wifi.env to re-enter) and watch the board:"
echo "  arduino-cli monitor -p $SERIAL_PORT -c baudrate=115200"
exit 1
