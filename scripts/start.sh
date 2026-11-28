#!/usr/bin/env bash
# Start the webserver.
#   scripts/start.sh   admin on :3000 (this computer only), public page on :3001 (anyone on the network)
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
export PORT="${PORT:-3000}" PUBLIC_PORT="${PUBLIC_PORT:-3001}"
IP="$(ip -4 route get 1.1.1.1 | sed -n 's/.* src \([0-9.]*\).*/\1/p')"
PIDS=()
trap 'kill "${PIDS[@]}" 2>/dev/null' EXIT INT TERM

node "$ROOT/webserver/server.mjs" & PIDS+=($!)
for _ in $(seq 50); do curl -fs "http://localhost:$PORT/api/day" >/dev/null && break; sleep 0.1; done

echo
echo "  Admin (this computer only):  http://localhost:$PORT"
echo "  Public page (share this):    http://$IP:$PUBLIC_PORT"
echo "  Sensors report to:           http://$IP:$PORT   (reflash sensors if this IP changes)"
echo "  Ctrl+C stops the server."
echo
wait "${PIDS[0]}"
