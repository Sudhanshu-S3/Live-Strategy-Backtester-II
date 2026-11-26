#!/usr/bin/env bash
# Builds a benchmark tree (instrumentation compiled out) and runs the EventBus and parser benchmarks,
# writing raw output to bench/results/local/. Methodology and the committed results: BENCHMARKS.md.
#   RUNS=7 ./bench.sh
# The CPU governor is not changed here (that needs root). env.sh records whatever it is, and you
# should note it next to any number you quote.
set -euo pipefail
B=${BUILD_DIR:-build-bench}
RUNS=${RUNS:-7}
CAP=data/binance_depth_capture_20261019.jsonl

cmake -S . -B "$B" -DCMAKE_BUILD_TYPE=Release -DHFT_INSTRUMENTATION=OFF
cmake --build "$B" -j"$(nproc)" --target eventbus_bench alloc_per_dispatch parser_bench

out=bench/results/local
mkdir -p "$out"
ts=$(date +%Y%m%d_%H%M%S)

f=$out/eventbus_$ts.log
bench/env.sh "$B" > "$f"
for i in $(seq 1 "$RUNS"); do
    "$B/bin/eventbus_bench" --mode flood --events 1000000 --warmup 100000 | grep RESULT >> "$f"
    "$B/bin/eventbus_bench" --mode paced --rate 1000000 --events 1000000 --warmup 100000 | grep RESULT >> "$f"
    "$B/bin/eventbus_bench" --mode paced --rate 100000 --events 1000000 --warmup 100000 | grep RESULT >> "$f"
done
"$B/bin/alloc_per_dispatch" | grep ALLOCS >> "$f"

[ -f "$CAP" ] || xz -dk "$CAP.xz"
f2=$out/parser_$ts.log
bench/env.sh "$B" > "$f2"
for i in $(seq 1 "$RUNS"); do
    for v in naive fast; do
        "$B/bin/parser_bench" --capture "$CAP" --variant "$v" | grep PARSE >> "$f2"
    done
done

python3 bench/summarize.py "$f" "$f2"
echo "raw logs: $f $f2"
