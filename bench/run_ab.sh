#!/usr/bin/env bash
# Runs a benchmark binary from two builds in alternating processes (A, B, A, B, ...), so slow drift
# (temperature, frequency, background load) affects both sides equally.
#
#   bench/run_ab.sh <runs> <label_a> <binary_a> <label_b> <binary_b> [benchmark args...]
#
# Example (EventBus, flood mode, 7 runs each):
#   bench/run_ab.sh 7 before build-before/bin/eventbus_bench after build-after/bin/eventbus_bench --mode flood
# Prints the benchmark's RESULT/PARSE/ALLOCS lines; summarise them with bench/summarize.py.
set -euo pipefail
runs=$1; label_a=$2; bin_a=$3; label_b=$4; bin_b=$5; shift 5
for i in $(seq 1 "$runs"); do
    "$bin_a" --label "$label_a" "$@" | grep -E '^(RESULT|PARSE|ALLOCS)'
    "$bin_b" --label "$label_b" "$@" | grep -E '^(RESULT|PARSE|ALLOCS)'
done
