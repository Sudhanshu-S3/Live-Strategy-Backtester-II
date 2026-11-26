# Benchmarks and verification runs

Every number on this page comes from a run whose raw output is in `bench/results/`. Each log starts with
the environment it ran in (`bench/env.sh`). Nothing here is estimated or extrapolated.

Label used below: **measured: AMD Ryzen 5 5600H, 2026-10-19, tree `<sha>`** (base commit `5a5a9c5`).
The work is uncommitted, so versions are identified by `git write-tree` SHAs; `patches/TREES.txt`
maps each step to its tree.

## Environment

| | |
|---|---|
| CPU | AMD Ryzen 5 5600H, 6 cores / 12 threads (SMT on), L2 3 MiB, L3 16 MiB, 1 NUMA node |
| Frequency | boost on, max 4281 MHz, governor `powersave`, EPP `balance_performance` (not changeable without root) |
| Isolation | none: no `isolcpus` / `nohz_full`; a desktop session (browser, VS Code) was running; load average 0.7–1.2 |
| Kernel / compiler | Linux 7.2.9-200.fc44.x86_64, GCC 16.2.1, CMake 4.3.0, Boost 1.90, OpenSSL 3.5.9 |
| Flags | `-O3 -march=native -DNDEBUG -std=c++20`; benchmark builds add `-DHFT_INSTRUMENTATION=OFF` (`HFT_ENABLE_INSTRUMENTATION=0`) |
| Pinning | producer on CPU 2, EventBus dispatch thread on CPU 4: different physical cores (`lscpu -e`: CPU 2 = core 1, CPU 4 = core 2). Each thread pins itself. |

This is a laptop without core isolation, so tail percentiles (p99.9, max) move a lot between runs.
That is why every result is reported as the median with the min–max across process runs.

---

## 1. EventBus: throughput, latency, allocations (`bench/eventbus_bench.cpp`, `bench/alloc_per_dispatch.cpp`)

**Workload.** 1,000,000 `MARKET` events per measured pass, after a 100,000-event warm-up pass in the
same process. The producer creates each event with `make_shared` and publishes it. The bus thread
dispatches it to two subscribers registered like `StrategyManager` and `RiskManager` (`std::bind` of a
member function). Completion is synchronous: the producer waits until the last subscriber has returned.

**Timed region and definitions.**
- *Throughput* = N / (`steady_clock` just before the first `publish()` → when the last subscriber of the
  last event returns).
- *Latency* of each event = `steady_clock` at entry of the first subscriber − `steady_clock` just before
  `publish()`. It is stored in a preallocated slot per event. Percentiles are nearest-rank over all
  1,000,000 events.
- The run aborts unless exactly N events were dispatched in the timed region, each exactly once.
- `flood` publishes as fast as possible, which gives throughput; latency there is mostly time spent
  queued behind earlier events, so it is not reported as a latency figure. `paced` publishes at a fixed
  rate (busy-wait pacing), which gives latency at that offered load.

**Allocations.** A global `operator new` counter. Per-event figure = (count at N=100,000 − count at
N=10,000) / 90,000, which cancels one-off costs.

### 1a. The optimization: frozen subscriber table + no instrumentation strings in the hot path

before = tree `13fd92bc` (step 09), after = tree `1f70375d` (step 10). The two trees differ only in
`EventBus.{h,cpp}`, `PerformanceMonitor.h` and `TimerGuard.cpp`. Seven alternating process runs per side
(A, B, A, B, …). measured: AMD Ryzen 5 5600H, 2026-10-19.

| Metric | before | after | Log |
|---|---|---|---|
| allocations / dispatch, instrumentation OFF | **3.000** | **0.000** | `phase4/alloc_ab.log` |
| allocations / dispatch, instrumentation ON | **5.000** | **0.000** (metrics-vector growth: 0.00003) | `phase4/alloc_ab.log` |
| allocations / publish | 1.031 | 1.031 | `phase4/alloc_ab.log` |
| flood throughput, events/s | 3.08 M [2.76–3.20 M] | 2.93 M [2.72–3.39 M] | `phase4/eventbus_ab_flood.log` |
| paced 1 M/s: p50 / p99 / p99.9 | 2.63 / 7.10 / 12.5 µs | 2.61 / 6.41 / 11.6 µs | `phase4/eventbus_ab_paced_1m.log` |
| paced 1 M/s: p99 range | [6.46–7.68] µs | [5.96–6.65] µs | |
| paced 100 k/s: p50 / p99 | 4.19 / 6.65 µs | 4.13 / 7.34 µs | `phase4/eventbus_ab_paced_100k.log` |

Reading it:
- The 3 allocations per dispatch were the per-event copy of the subscriber vector (1) and of its two
  `std::function`s (2). A `std::bind` of a member function is 24 bytes, larger than libstdc++'s 16-byte
  inline buffer. Instrumentation added 2 more: the metric name was concatenated twice per event.
- Throughput did **not** change measurably: the ranges overlap. p99 at 1 M/s improved a little, and
  the ranges overlap slightly. At 100 k/s the consumer sleeps between events, so p50 (~4.1 µs) is the
  cost of waking it through the condition variable. Neither change touches that.

### 1b. Optional step: batch drain (instead of an SPSC ring)

An SPSC ring does not fit this bus: there are several producers (the data thread, and handlers that
publish follow-up events from the dispatch thread). Instead, the dispatch thread now takes the whole
queue in one O(1) swap under the lock, rather than locking once per event. Delivery order is unchanged
(`EventBusTest.DeliversInPublishOrderIncludingFollowUpEvents`), and the golden backtest is bit-identical.

A = tree `142f5db6` (everything except this), B = A + batch drain (tree `8fc2439c` library). Seven
alternating process runs. measured: AMD Ryzen 5 5600H, 2026-10-19.

| Metric | A | B (final) | Log |
|---|---|---|---|
| flood throughput, events/s | 2.95 M [2.79–3.19 M] | 3.05 M [2.87–3.21 M] | `phase4/eventbus_batch_ab_flood.log` |
| paced 1 M/s: p50 | 2.66 µs [2.61–2.69] | 2.58 µs [2.36–2.67] | `phase4/eventbus_batch_ab_paced_1m.log` |
| paced 1 M/s: p99 | 6.78 µs [6.04–7.33] | **5.79 µs [5.75–5.95]** | |
| paced 1 M/s: p99.9 | 12.6 µs [10.2–15.2] | 10.1 µs [8.8–11.8] | |
| paced 1 M/s: max | 42 µs [25–313] | 48 µs [23–138] | |
| paced 100 k/s: p50 / p99 / p99.9 | 4.11 / 5.37 / 17.5 µs | 4.18 / 5.38 / 10.3 µs | `phase4/eventbus_batch_ab_paced_100k.log` |
| allocations / dispatch | 0.000 | 0.000 | `phase4/eventbus_batch_ab_alloc.log` |

The p99 at 1 M/s is the one result where the ranges do not overlap: 5.75–5.95 µs against 6.04–7.33 µs.
Throughput is still flat.

### 1c. Why throughput is flat at about 3 M events/s

`perf record -g` of one flood run (`phase4/perf_flood_profile.txt`) shows most of the time in the kernel's
futex paths (`entry_SYSRETQ…`, `futex_wait_setup`, `futex_hash`, `futex_wake`,
`native_queued_spin_lock_slowpath`) and in glibc malloc's internal lock (`__lll_lock_wait_private`,
`__lll_lock_wake_private`, `_int_malloc`, `_int_free_chunk`). The consumer's own code (`dispatch_loop`,
`dispatch_one`) is under 1.5%. Every event is a `make_shared` on the producer thread and is freed on the
consumer thread, so the two threads contend on the allocator and on the queue mutex. Removing work from
the consumer cannot help that. The next step would be events by value, or from a per-producer pool,
which this repo does not do.

### Reproduce

```bash
S=/tmp/ab; mkdir -p $S/before $S/after
git archive 13fd92bccd792f952563e10ac0ebb65aaf5d51e3 | tar -x -C $S/before   # step 09
git archive 1f70375d54152af68528e3cd29e5952735a4f692 | tar -x -C $S/after    # step 10
for v in before after; do
  cmake -S $S/$v -B $S/$v-build -DCMAKE_BUILD_TYPE=Release -DHFT_INSTRUMENTATION=OFF
  cmake --build $S/$v-build -j --target eventbus_bench alloc_per_dispatch
done
bench/run_ab.sh 7 before $S/before-build/bin/eventbus_bench after $S/after-build/bin/eventbus_bench --mode flood > ab.log
bench/run_ab.sh 7 before $S/before-build/bin/eventbus_bench after $S/after-build/bin/eventbus_bench --mode paced --rate 1000000 >> ab.log
python3 bench/summarize.py ab.log
```

---

## 2. Live Binance order books (`tools/live_book_verify.cpp`)

measured: AMD Ryzen 5 5600H, 2026-10-19 22:26–23:07 IST, tree `85b6a9c4` (step 07). Log:
`phase2/live_verification.log`.

`wss://stream.binance.com:9443/ws`, public market data only (no credentials, nothing traded). Ten
symbols on one connection (`BTCUSDT ETHUSDT SOLUSDT BNBUSDT XRPUSDT DOGEUSDT ADAUSDT LTCUSDT LINKUSDT
TRXUSDT`), `@depth@100ms`. Sync snapshots used `limit=5000`. Every 60 s each book was checked against a
fresh REST snapshot (`limit=1000`), comparing the top 20 levels per side, price and quantity, exactly.

**How a checkpoint lines up the two books.** Binance sends aggregated diffs, so the local book is never
observable at exactly the snapshot's `lastUpdateId` L. The checker loads the snapshot into a second book,
brings it forward with the same diffs the live book applied after L (kept in a 3,000-diff history), and
compares the two books at the same update id u. A snapshot ahead of the stream is compared after the
event that contains L+1 arrives.

| | Result |
|---|---|
| duration | 2,405 s (40 min) |
| frames received | 163,183 (163,182 depth diffs + 1 subscription ack) |
| diffs applied | 163,092 (+90 dropped at sync because the snapshot already contained them; received = applied + dropped) |
| sequence gaps detected / resyncs | **0 / 0** |
| sync snapshots rejected as too old and re-fetched (docs step 4) | 10 |
| REST checkpoints compared / matched / mismatched / skipped | **400 / 400 / 0 / 0** |
| crossed books (best bid ≥ best ask) / unsorted published books | 0 / 0 |
| parse errors / reconnects / REST errors | 0 / 0 / 0 |

No gap happened during the run, so **resync was not exercised live**. It is covered by
`DepthSyncTest.SequenceGapTriggersResync`.

**Offline replay** (`tools/replay_capture`, `phase2/offline_replay.log`): replaying the capture
reproduces every per-symbol counter above, and all 400/400 checkpoints, with no network.

**Capture.** `data/binance_depth_capture_20261019.jsonl`: 163,603 lines, 111,674,134 bytes, sha256
`5b863cade9b91ef43af9ec21606a3418c835ab44e49eba2f9103317b07299399`. It holds every frame verbatim, plus
the 420 REST snapshots wrapped as `{"snapshot":…}`, in processing order. It is git-ignored (over
GitHub's 100 MB limit); the `.xz` copy (9,480,132 bytes, sha256 `cfddd228…643273`) is the one to keep.
`tests/data/binance_depth_fixture.jsonl` (LTCUSDT, 893 lines) is cut from it for `RecordedDepthTest`.

**TLS** (`phase2/tls_verification.log`). The old TLS setup, rebuilt in a scratch program, completed the
handshake with self-signed, expired, wrong-host and untrusted-root certificates (badssl.com). The new
handler rejects all four with `certificate verify failed` and accepts the valid one. The REST path
(libcurl via cpr) rejects the same three it was tested with.

### Reproduce

```bash
build/bin/live_book_verify --symbols BTCUSDT,ETHUSDT,SOLUSDT,BNBUSDT,XRPUSDT,DOGEUSDT,ADAUSDT,LTCUSDT,LINKUSDT,TRXUSDT \
    --seconds 2400 --checkpoint-every 60 --checkpoint-limit 1000 --depth 20 --capture data/my_capture.jsonl
xz -dk data/binance_depth_capture_20261019.jsonl.xz && build/bin/replay_capture data/binance_depth_capture_20261019.jsonl
```

---

## 3. Depth-message parser (`bench/parser_bench.cpp`)

measured: AMD Ryzen 5 5600H, 2026-10-19, tree `142f5db6` (the parser code is the same in the final tree).
Log: `phase3/parser_bench.log`.

**Input.** The capture above, replayed in recorded order through one `DepthSync` per symbol, exactly as
the live handler processed it.

**Timed region.** Parse + book apply of every recorded frame (163,183). All of it is in memory before
timing, so there is no I/O. REST snapshots are parsed before timing, and loading them into a book is
excluded (the timer pauses around it). Each process does 1 warm-up replay + 1 timed replay, pinned to
CPU 2. Seven alternating process runs per variant. Per-frame percentiles come from separate runs that
time each frame individually (5 runs per variant).

- **naive**: a new `simdjson::ondemand::parser` and a `padded_string` copy per message, and
  `std::stod(std::string(…))` per number.
- **fast**: one reused parser, one reused padded buffer, `std::from_chars` on the `string_view`, and
  output vectors cleared rather than reallocated.

| Metric | naive | fast |
|---|---|---|
| ns / frame (parse + apply) | 3,524 [3,437–3,587] | **1,657 [1,612–1,700]** |
| frames / s | 284 k [279–291 k] | **604 k [588–620 k]** |
| per-frame p50 | 1,754 ns | 812 ns |
| per-frame p99 | 30.9 µs | 15.7 µs |
| per-frame p99.9 | 81.9 µs | 44.2 µs |
| final books checksum (all 10 symbols) | `5239509b3cc68103` | `5239509b3cc68103` |

Median speed-up: 2.13× (3,524 / 1,657). Both variants end with bit-identical books. Message size
varies a lot: 12.9 price levels on average, p99 132, max 1,179; BTCUSDT averages 32.2
(`phase3/capture_level_stats.log`). The per-frame tail comes from the large messages and their
`std::map` inserts, which both variants share.

```bash
xz -dk data/binance_depth_capture_20261019.jsonl.xz
for i in 1 2 3 4 5 6 7; do for v in naive fast; do
  build-bench/bin/parser_bench --capture data/binance_depth_capture_20261019.jsonl --variant $v; done; done
```

---

## 4. Backtest determinism (`tests/backtest_golden_test.cpp`)

`tests/data/benchmark_data.csv` (10,000 one-minute BTCUSDT bars) → `ORDER_BOOK_IMBALANCE`, seeded ML
confidence. The test runs the backtest 5 times in one process, requires every reported number to be
bit-identical across the runs, and compares them with `tests/data/golden_backtest.txt`.

| State | Result | Log |
|---|---|---|
| before (tree `1f70375d`) | 5 runs, 5 different results: total P&L between −3,206 and −2,135, final equity 3.02 M–3.35 M from 100 k | `phase5/determinism_BEFORE.log` |
| ML seeded only | still 5 different results | `phase5/determinism_after_ML_seed_only.log` |
| + lockstep bars | identical, but the old accounting gave equity 1.1e11 | `phase5/determinism_after_ML_seed_and_lockstep.log` |
| final | **25/25 identical** (5 processes × 5 runs): equity 100,570.41722767895, 8,494 fills, 3,740 closed trades, P&L −3,685.3436229696058; accounting invariant held after all 8,494 fills | `phase5/determinism_AFTER.log` |

---

## 5. Tests and checks

| Check | Result | Log |
|---|---|---|
| `run_tests`, Release | 33/33 pass | (run locally) |
| full suite under `-fsanitize=address,undefined` | 33/33 pass, no ASan/UBSan/LSan report | `final/asan_ubsan_tests.log` |
| Valgrind DRD on EventBus/handler/portfolio tests (stress scaled to 40,000 events) | no conflicts in project code. The 3 reports are atomic loads inside libstdc++'s `std::future` (DRD does not model atomics), plus DRD's "signalled without the mutex" note for the legal notify-after-unlock pattern | `final/drd_eventbus_tests.log` |
| ThreadSanitizer | **not run**: `libtsan` is not installed (`sudo dnf install libtsan`, then `-DHFT_SANITIZER=thread`) | — |
| Phase 1 regression tests, before / after each fix | see `phase1/*_BEFORE.log`, `*_AFTER.log` | `phase1/` |
| clean build from an exported tree, no dependency cache | see `final/clean_export_build.log` | `final/` |
