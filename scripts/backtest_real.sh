#!/usr/bin/env bash
#
# Real Groww data -> backtester, in one command, with nothing in between.
#
#   1. FETCH    signal_runner pulls daily bars for the instrument in config/live.json.
#               It is read-only: its Groww client can only issue GETs.
#   2. FREEZE   the bars are written to a new snapshot under data/snapshots/ and made
#               read-only. From here on the input cannot change.
#   3. REPLAY   hft_system replays the snapshot through the engine with config.json.
#   4. REPORT   hft_system prints what it replayed (with the file's SHA-256) and the result.
#
# Step 3 is a function of the snapshot and config.json alone: no network, no clock, no
# random numbers, and bars are processed in lockstep. Replaying the same snapshot later
# prints the same report, which is how to check a result:
#   ./build/bin/hft_system --data data/snapshots/<file>.csv --symbol <SYMBOL>
#
# Needs the day's token (scripts/login.sh). Places no orders; nothing here can.
#
# Usage:
#   scripts/backtest_real.sh          # 1080 calendar days, Groww's maximum for daily bars
#   scripts/backtest_real.sh 365      # a shorter history

set -euo pipefail

cd "$(dirname "$0")/.."

DAYS="${1:-1080}"
SIGNAL_RUNNER=./build/bin/signal_runner
BACKTESTER=./build/bin/hft_system

for binary in "${SIGNAL_RUNNER}" "${BACKTESTER}"; do
    if [[ ! -x "${binary}" ]]; then
        echo "error: ${binary} is not built. Run: cmake -S . -B build && cmake --build build -j6" >&2
        exit 1
    fi
done

# The instrument is the bot's, so the backtest is of the same symbol the bot trades.
SYMBOL="$(python3 -c 'import json; print(json.load(open("config/live.json"))["instrument"]["trading_symbol"])')"
if [[ ! "${SYMBOL}" =~ ^[A-Z0-9_-]+$ ]]; then
    echo "error: unexpected trading_symbol '${SYMBOL}' in config/live.json" >&2
    exit 1
fi

mkdir -p data/snapshots
SNAPSHOT="data/snapshots/${SYMBOL}_$(TZ=Asia/Kolkata date +%Y%m%d-%H%M%S).csv"

echo "== 1. fetch: ${DAYS} days of ${SYMBOL} daily bars from Groww (read-only)"
"${SIGNAL_RUNNER}" --days "${DAYS}" --export-csv "${SNAPSHOT}"

echo
echo "== 2. freeze: ${SNAPSHOT}"
chmod 444 "${SNAPSHOT}"
sha256sum "${SNAPSHOT}"

echo
echo "== 3-4. replay and report"
"${BACKTESTER}" --data "${SNAPSHOT}" --symbol "${SYMBOL}"
