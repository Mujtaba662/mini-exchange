#!/usr/bin/env bash
# Runs the full system in each exchange mode a few times and prints the key latencies,
# so you can see what each network-side optimization does on your machine.
#   usage: scripts/compare_modes.sh [rounds] [seconds] [rate]
# Run it on a quiet machine; latency numbers are noisy when other programs compete for CPU.
set -u
cd "$(dirname "$0")/.."
ROUNDS="${1:-3}"
SECS="${2:-5}"
RATE="${3:-20000}"
B=build

run() {
    local label="$1"; shift
    "$B/exchange_server" --port 9200 --md-port 9201 "$@" > /tmp/cmp_srv.log 2>&1 &
    local srv=$!
    sleep 0.5
    "$B/trader" --port 9200 --md-port 9201 --seconds $(( SECS + 1 )) --every 10 > /tmp/cmp_tr.log 2>&1 &
    local tr=$!
    sleep 0.3
    "$B/flow_gen" --port 9200 --rate "$RATE" --seconds "$SECS" > /dev/null
    wait $tr
    kill -INT $srv; wait $srv 2>/dev/null
    local rtt t2t eng
    rtt=$(awk '/order round trip/ {print $6" / "$12}' /tmp/cmp_tr.log)
    t2t=$(awk '/tick-to-trade \(new\)/ {print $5" / "$11}' /tmp/cmp_tr.log)
    eng=$(awk '/engine per message/ {print $6" / "$12}' /tmp/cmp_srv.log)
    printf "%-34s %-20s %-20s %-20s\n" "$label" "$t2t" "$rtt" "$eng"
    sleep 1
}

printf "%-34s %-20s %-20s %-20s\n" "exchange mode" "tick-to-trade us" "round trip us" "engine us"
printf "%-34s %-20s %-20s %-20s\n" "" "(p50 / p99)" "(p50 / p99)" "(p50 / p99)"
for r in $(seq "$ROUNDS"); do
    run "1. md first, datagram per msg" --md-first --no-batch
    run "2. md first, batched" --md-first
    run "3. reply first, batched (default)"
    run "4. default + --spin" --spin
done
