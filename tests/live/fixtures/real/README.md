# Real Groww API responses

Captured from the live Groww Trade API with a read-only token on 2026-09-25/28, for
NSE_RELIANCE and NSE_WIPRO. No secrets: market data plus two empty portfolio lists.

These are worth more than the documentation's examples, because in two places the live API
does not match the docs:

1. **`quote.json`** — `last_trade_time` is `1790332190`, ten digits, i.e. epoch **seconds**
   (2026-09-25 15:59:50 IST). The docs state epoch milliseconds and show a 13-digit example.
   Reading it as milliseconds lands in January 1970 and makes every price look decades stale.

2. **`candles_5minute.json`** — each candle has **seven** elements, not six, with a trailing
   `null`, and the timestamp is an **ISO-8601 local string** (`"2026-09-25T09:15:00"`), not
   epoch seconds as documented. The payload also carries an undocumented `closing_price`.

Also visible here, and not in the docs:
- `holdings` are under `payload.holdings`, `positions` under `payload.positions`.
- `quote`'s `ohlc` really is a nested JSON object; the docs render it as a string, which was
  a documentation artifact.
- `/live-data/ltp` and `/live-data/ohlc` confirm they carry **no timestamp** of any kind,
  which is why this bot reads prices from `/live-data/quote` instead.
