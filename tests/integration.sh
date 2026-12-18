#!/usr/bin/env bash
# End-to-end test: real exchange process, real sockets, real flow.
# Passes only if the trader saw no market data gaps, its rebuilt book never disagreed
# with the exchange, and it got orders acknowledged.
#   usage: tests/integration.sh <build-dir>
set -u
BUILD="${1:-build}"
PORT=$(( 20000 + RANDOM % 20000 ))
MD_PORT=$(( PORT + 1 ))
LOG=$(mktemp -d)

"$BUILD/exchange_server" --port "$PORT" --md-port "$MD_PORT" > "$LOG/server.log" 2>&1 &
SERVER=$!
trap 'kill $SERVER 2>/dev/null; rm -rf "$LOG"' EXIT
sleep 0.5

"$BUILD/trader" --port "$PORT" --md-port "$MD_PORT" --seconds 3 --every 10 --strict > "$LOG/trader.log" 2>&1 &
TRADER=$!
sleep 0.3
"$BUILD/flow_gen" --port "$PORT" --rate 10000 --seconds 2 > "$LOG/flow.log" 2>&1 || { echo "flow_gen failed"; cat "$LOG/flow.log"; exit 1; }
wait $TRADER
STATUS=$?
cat "$LOG/trader.log"
if [ $STATUS -ne 0 ]; then echo "INTEGRATION FAILED"; cat "$LOG/server.log"; exit 1; fi
grep -q "0 sequence gaps, 0 book mismatches" "$LOG/trader.log" || { echo "INTEGRATION FAILED: feed problem"; exit 1; }
echo "INTEGRATION PASSED"
