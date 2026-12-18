#!/usr/bin/env bash
# Starts the exchange, the trader, and the flow generator, then prints the trader's
# latency report and the exchange's stats.
#   usage: scripts/run_demo.sh [seconds] [rate] [--spin]
# --spin makes the exchange busy-poll (lower latency, uses a full CPU core).
set -eu
cd "$(dirname "$0")/.."
SECONDS_TO_RUN="${1:-10}"
RATE="${2:-20000}"
SPIN="${3:-}"
BUILD=build
[ -x "$BUILD/exchange_server" ] || { echo "Build first: cmake -S . -B build && cmake --build build -j"; exit 1; }

"$BUILD/exchange_server" $SPIN > /tmp/mx_server.log 2>&1 &
SERVER=$!
trap 'kill -INT $SERVER 2>/dev/null || true' EXIT
sleep 0.5
"$BUILD/trader" --seconds $(( SECONDS_TO_RUN + 1 )) --every 10 > /tmp/mx_trader.log 2>&1 &
TRADER=$!
sleep 0.3
"$BUILD/flow_gen" --rate "$RATE" --seconds "$SECONDS_TO_RUN"
wait $TRADER || true
cat /tmp/mx_trader.log
kill -INT $SERVER 2>/dev/null || true
wait $SERVER 2>/dev/null || true
trap - EXIT
tail -7 /tmp/mx_server.log
