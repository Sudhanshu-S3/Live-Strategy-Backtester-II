# Live-Strategy-Backtester

An event-driven C++20 backtester. Components (data, strategy, risk, simulated execution, portfolio,
analytics) talk only through an `EventBus`. The same pipeline runs on historical CSV bars or on live
Binance spot order books maintained from the WebSocket diff-depth stream. Fills are always simulated:
nothing places real orders.

## Measured results

All numbers come from runs whose raw logs are in [`bench/results/`](bench/results). The method,
environment and how to reproduce each one are in [BENCHMARKS.md](BENCHMARKS.md). Environment: AMD Ryzen 5
5600H laptop, `powersave` governor, no core isolation, GCC 16.2.1 `-O3 -march=native`; producer and
consumer pinned to different physical cores; medians with min–max across process runs. Measured
2026-10-19.

| What | Result | Log |
|---|---|---|
| Live order books, 10 symbols, 40 min | 163,092 diffs applied; **400/400** REST checkpoints matched (top 20 levels, exact); 0 gaps, 0 crossed books | [live_verification.log](bench/results/phase2/live_verification.log) |
| Offline replay of that capture | reproduces every counter and all 400 checkpoints | [offline_replay.log](bench/results/phase2/offline_replay.log) |
| Depth parse + book apply, 163k recorded messages | 3,524 → **1,657 ns/message** (2.13×), identical final books | [parser_bench.log](bench/results/phase3/parser_bench.log) |
| EventBus heap allocations per dispatch | 3 → **0** (5 → 0 with instrumentation on) | [alloc_ab.log](bench/results/phase4/alloc_ab.log) |
| EventBus, 1M events at 1M/s offered: publish → handler p99 | 6.78 → **5.79 µs** with batch draining | [eventbus_batch_ab_paced_1m.log](bench/results/phase4/eventbus_batch_ab_paced_1m.log) |
| EventBus saturated throughput | about 3.0M events/s, **unchanged** by either optimization (bound by allocator and futex contention, see BENCHMARKS.md §1c) | [eventbus_batch_ab_flood.log](bench/results/phase4/eventbus_batch_ab_flood.log) |
| Backtest determinism, 10,000 bars | 25/25 runs bit-identical; accounting invariant held after all 8,494 fills | [determinism_AFTER.log](bench/results/phase5/determinism_AFTER.log) |

## Architecture

```
HistoricCSVDataHandler ─┐            ┌─► StrategyManager ──SIGNAL──► RiskManager ──ORDER──► ExecutionHandler
WebSocketDataHandler ───┼─MARKET/────┤                                   ▲                       │ (simulated:
  (DepthSync per symbol)│ ORDER_BOOK └─► RiskManager, PortfolioManager   │PORTFOLIO_UPDATE       │ slippage +
                        ▼                    (marks)                      │                       │ commission)
                    EventBus  ◄──────────────────── PortfolioManager ◄──FILL──────────────────────┘
       (one dispatch thread; mutex + condition-variable FIFO queue, drained in batches;
        subscriber table frozen at start(); each subscriber call isolated with try/catch)
```

- **EventBus** (`src/core/EventBus.cpp`): `publish()` is thread-safe. One dispatch thread delivers
  events in publish order to the subscribers of each type. Subscribing happens before `start()`, which
  lets dispatch read the table with no lock and no copy. `start(cpu)` pins the dispatch thread.
  `wait_until_idle()` waits until every consequence of what has been published has been processed.
- **Backtests** run in lockstep: the CSV handler waits for the bus to go idle after each bar, so a run
  is reproducible bit for bit.
- **Live order books** (`src/market/`, `src/data/WebSocketDataHandler.cpp`): this follows Binance's "How
  to manage a local order book correctly". Buffer diffs, then take a REST snapshot; drop diffs with
  `u <= lastUpdateId`; the first applied diff must satisfy `U <= lastUpdateId+1 <= u`; a later diff with
  `U > bookId+1` is a gap, which discards the book and resyncs; quantity 0 deletes a level. Each side is a
  sorted `std::map`. TLS certificates and host names are verified. The connection reconnects with backoff.
  An `OrderBookEvent` carries the top N levels of the real book.
- **Portfolio**: signed positions, flips, mark-to-market equity, and a check after every fill that
  `cash + Σ position × mark` equals `initial + realized + unrealized − commission`.

## Build

Needs a C++20 compiler, CMake ≥ 3.20, Boost ≥ 1.74 (Beast/Asio headers, `system`, `thread`) and OpenSSL.
spdlog, GoogleTest, simdjson and cpr are fetched by CMake.

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

Options: `-DHFT_INSTRUMENTATION=OFF` compiles the timing instrumentation out (benchmarks use this);
`-DHFT_SANITIZER=thread` (or `address,undefined`) builds everything with a sanitizer.

## Run

```bash
build/bin/hft_system                      # backtest from config.json, prints the report and exits
build/bin/hft_system my_live_config.json  # "run_mode": "LIVE": live Binance book -> strategy -> simulated fills (Ctrl+C stops)
build/bin/live_book_verify --symbols BTCUSDT,ETHUSDT --seconds 600 --capture data/cap.jsonl   # book checker
build/bin/replay_capture data/cap.jsonl  # replay a capture offline
./bench.sh                                # benchmarks -> bench/results/local/
```

## Tests

33 GoogleTest cases in `tests/`. They cover: the parser (golden Binance payloads, and naive vs fast
equality); the book and sync procedure (snapshot + diffs, zero-quantity deletes, stale and straddling
events, gap → resync, checkpoint match/mismatch); a replay of a recorded live excerpt; EventBus (race
window at stop, CPU pinning, frozen table, FIFO with follow-up events, a 1M-event 4-producer stress
test); CSV → strategy with real OHLC; a missing CSV not hanging; portfolio accounting; and a 10,000-bar
golden backtest. The full suite also passes under ASan+UBSan.

## Limitations

- Execution is simulated (fixed slippage and commission). No exchange orders exist anywhere in the code.
- `OrderBookImbalanceStrategy` and the "ML" confidence (a seeded random number) are placeholders. The
  backtest's P&L and Sharpe say nothing about trading skill; Sharpe is computed on an equity curve
  sampled at fills.
- Optimizer, walk-forward, Monte Carlo, the regime detector, the news handler and the API server exist as
  code but are not wired into `Application`.
- ThreadSanitizer has not been run (`libtsan` was not installed on the measurement machine).

## Disclaimer
For educational / research use.
