#!/usr/bin/env bash
# Local end-to-end test without OBS: start the test-tone server and connect real
# aiosendspin clients (legacy 9.1.x protocol, as used by LedFx 2.2.x, and current).
set -euo pipefail
cd "$(dirname "$0")/.."

BIN=${BIN:-tools/build/sendspin-test-server}
PORT=${PORT:-18927}
KEY=$(mktemp)
trap 'kill $PID 2>/dev/null || true; rm -f "$KEY"' EXIT

"$BIN" --port "$PORT" --no-mdns --key-file "$KEY" --seconds 600 > /dev/null &
PID=$!
sleep 1

status=0
for v in 9.1.1 14.0.0; do
	echo "== aiosendspin $v"
	uv run --quiet --python 3.12 --with "aiosendspin==$v" tests/e2e_client.py "ws://127.0.0.1:$PORT/sendspin" || status=1
done
exit $status
