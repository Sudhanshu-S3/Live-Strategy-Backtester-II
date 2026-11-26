#!/usr/bin/env python3
"""Summarise benchmark output lines (RESULT ... / PARSE ...) from one or more log files.

Groups lines by (label or variant, mode, rate, per_message) and prints, per metric, the median across
process runs and the min-max range. Usage: bench/summarize.py LOG [LOG...]
"""
import statistics
import sys

METRICS = ["throughput_eps", "p50_ns", "p99_ns", "p999_ns", "max_ns", "ns_per_frame", "frames_per_s"]


def parse(line):
    kv = {}
    for token in line.split()[1:]:
        if "=" in token:
            k, v = token.split("=", 1)
            kv[k] = v
    return kv


def main(paths):
    groups = {}
    for path in paths:
        with open(path) as f:
            for line in f:
                if not line.startswith(("RESULT", "PARSE")):
                    continue
                kv = parse(line)
                key = (
                    kv.get("label") or kv.get("variant"),
                    kv.get("mode", ""),
                    kv.get("rate_target", "0"),
                    kv.get("per_message", ""),
                )
                groups.setdefault(key, []).append(kv)
    for (name, mode, rate, per_message), rows in groups.items():
        desc = f"{name}"
        if mode:
            desc += f" mode={mode}"
        if rate not in ("0", ""):
            desc += f" rate={float(rate):.0f}/s"
        if per_message:
            desc += f" per_message={per_message}"
        print(f"{desc}: {len(rows)} process runs")
        for m in METRICS:
            if m not in rows[0]:
                continue
            values = [float(r[m]) for r in rows]
            print(f"  {m:15s} median={statistics.median(values):14.1f}  min={min(values):14.1f}  max={max(values):14.1f}")
        checksums = sorted({r["book_checksum"] for r in rows if "book_checksum" in r})
        if checksums:
            print(f"  book_checksum   {', '.join(checksums)}")


if __name__ == "__main__":
    main(sys.argv[1:])
