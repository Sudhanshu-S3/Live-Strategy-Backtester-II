# Web UI

A local page that shows what the backtester did: price with the strategy's signals and fills,
equity, trades, and every signal, order and fill. Live sessions update while they run.

```sh
scripts/ui.sh                  # then open http://127.0.0.1:8080
```

It reads the run files in `runs/`, which these write:

| Program | Writes |
|---|---|
| `./build/bin/hft_system ...` | `runs/<time>_backtest_<SYMBOL>_<STRATEGY>.json` once, at the end |
| `./build/bin/bot ...` | `runs/<date>_bot_<SYMBOL>_<N>m.json`, after every bar |

The UI is independent of both: it only reads run files. The server (`server.py`, Python
standard library) listens on 127.0.0.1 only. It serves the three page files and `*.json`
directly inside `runs/`, and nothing else, so nothing else in the project (the Groww token
in `state/` included) can be reached through it.

## Run file format (`hft-run/1`)

This file is the contract between whatever produced a run and the UI. Anything that writes
this format shows up in the UI, including the future bot.

```jsonc
{
  "format": "hft-run/1",
  "kind": "backtest" | "live",
  "status": "running" | "finished" | "stopped" | "failed",
  "note": "",                        // why, when stopped or failed
  "symbol": "WIPRO",
  "strategy": "DONCHIAN_BREAKOUT",
  "interval_minutes": 5,             // 1440 for daily bars, 0 if unknown
  "initial_capital": 1000,
  "details": [["Data", "..."], ...], // shown as a label: value list

  "bar_columns": ["t","o","h","l","c","v","warm_up","equity","cash","position"],
  "bars": [[1790567100, 164.02, 164.39, 163.51, 163.75, 469748, 0, 1000, 1000, 0], ...],
  //  t: bar start, epoch seconds.  warm_up: 1 = history the strategy only learned from.
  //  equity/cash/position: after everything the bar caused; null on warm-up bars.

  "events": [                        // "bar" is an index into "bars"
    {"bar": 251, "type": "signal", "side": "BUY"},
    {"bar": 251, "type": "order",  "side": "BUY", "qty": 6, "price": 162.86},   // bot: the limit
    {"bar": 251, "type": "fill",   "side": "BUY", "qty": 6, "price": 162.14, "commission": 2.34},
    {"bar": 260, "type": "rejected",  "side": "BUY",  "note": "KillSwitchGuard: ..."},  // signal not taken
    {"bar": 262, "type": "cancelled", "side": "SELL", "qty": 6, "price": 161.64, "note": "not filled within 2 bars"}
  ],
  "trades": [{"entry_bar": 252, "exit_bar": 283, "side": "BUY", "qty": 5,
              "entry_price": 162.09, "exit_price": 162.42, "pnl": -2.42}],  // pnl net of both costs
  "metrics": {"final_equity": ..., "total_return_pct": ..., ...} | null,   // null while running
  "open_position": 0
}
```

A signal is decided on a bar's close. In a backtest the order goes in on that bar and, with
`fill_at: next_open`, the fill lands on the next one. The bot places its order the moment the
signal arrives, so its order and fill usually share the signal's bar. Writers replace the file atomically
(temporary file, then rename), so a reader never sees half of one.
