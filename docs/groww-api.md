# Groww Trade API — verified notes

Source: <https://groww.in/trade-api/docs/curl> and
<https://groww.in/trade-api/docs/python-sdk>, read 2026-09-26.

**Rule for this file:** only what the docs actually state goes in the "Verified"
sections. Anything not stated is listed under "Gaps" and gets `// TODO(verify)` in code
rather than a guess. When these notes and the code disagree, re-read the docs; do not
reconcile by inventing a field.

---

## Verified: transport and auth

| Item | Value |
|---|---|
| Base URL | `https://api.groww.in/v1` |
| Auth header | `Authorization: Bearer {ACCESS_TOKEN}` |
| Accept header | `Accept: application/json` |
| Version header | `X-API-VERSION: 1.0` |
| Access token lifetime | **Expires daily at 06:00** (generated from Groww account settings) |

The daily 06:00 expiry fits the manual-login model exactly: log in each morning after
06:00, write the token to the token file, and the 09:45 run reads it. A run that finds
an expired token places nothing and exits cleanly (constraint 6).

Two other token flows exist and **we deliberately do not use either**, because
constraint 6 forbids automating login or 2FA:
- API key + secret: `POST /v1/token/api/access` with a checksum and timestamp.
- TOTP: `POST /v1/token/api/access` with a TOTP code.

## Verified: endpoints

| Purpose | Method and path |
|---|---|
| Historical candles | `GET /historical/candle/range` |
| Quote (price **with** timestamp) | `GET /live-data/quote` |
| LTP (**no** timestamp — unusable here) | `GET /live-data/ltp` |
| OHLC | `GET /live-data/ohlc` |
| Place order | `POST /order/create` |
| Order detail / status | `GET /order/detail/{groww_order_id}?segment=CASH` |

The `/v1` question is **settled**: the documented curl examples use full URLs of the form
`https://api.groww.in/v1/historical/candle/range`, so there is exactly one `/v1`, in the
base URL, and the paths above are relative to it.

### Historical candles

`GET /historical/candle/range`, parameters: `exchange`, `segment`, `trading_symbol`,
`start_time`, `end_time` (`"yyyy-MM-dd HH:mm:ss"` **or epoch seconds**),
`interval_in_minutes`.

Daily bars are `interval_in_minutes=1440`, with a documented maximum range of 1080 days.
Other intervals and their limits: 1 min / 7 days, 5 / 15, 10 / 30, 60 / 150, 240 / 365,
1440 / 1080, 10080 / unlimited.

We send **epoch seconds**, not the string form, because the docs do not state which
timezone that string is interpreted in and epoch seconds cannot be misread.

Response — candles are **arrays within an array**, not objects:

```json
{
  "status": "SUCCESS",
  "payload": {
    "candles": [
      [1633072800, 150.1, 155.0, 145.0, 152.4, 10000]
    ],
    "start_time": "2025-01-01 15:30:00",
    "end_time": "2025-01-01 15:30:00",
    "interval_in_minutes": 5
  }
}
```

Element order is `[timestamp, open, high, low, close, volume]`. The timestamp is **epoch
seconds**. Prices are JSON floats; we parse the raw token text as an exact decimal into
`Paise` rather than reading a double, per rule 10.

### Quote, and why we do not use `/live-data/ltp`

`GET /live-data/quote` takes `exchange`, `segment`, `trading_symbol`:

```json
{
  "status": "SUCCESS",
  "payload": {
    "last_trade_time": 1633072800000,
    "last_price": 149.5,
    "ohlc": "{open: 149.50,high: 150.50,low: 148.50,close: 149.50}"
  }
}
```

`last_trade_time` is **epoch milliseconds**.

`GET /live-data/ltp` takes `segment` and `exchange_symbols` (a comma-separated list like
`NSE_RELIANCE,BSE_SENSEX`) and returns a bare price per symbol with **no time field at
all**. That makes it unusable for this bot: the stale-LTP guard needs the age of the price,
and constraint 7 forbids acting on data of unknown age. `/live-data/quote` is used instead.
`/live-data/ohlc` likewise carries no timestamp.

The `"ohlc"` value above is printed in the docs as a **string** containing brace-delimited
text rather than as a nested JSON object. That looks like a rendering artifact of the docs
page. We do not depend on it — only `last_price` and `last_trade_time` are read.
`// TODO(verify)` if the OHLC quote fields are ever needed.

## Verified: order placement body

```json
{
  "validity": "DAY",
  "exchange": "NSE",
  "transaction_type": "BUY",
  "order_type": "MARKET",
  "price": 0,
  "product": "CNC",
  "quantity": 1,
  "segment": "CASH",
  "trading_symbol": "IDEA"
}
```

Field names: `validity`, `exchange`, `transaction_type`, `order_type`, `price`,
`product`, `quantity`, `segment`, `trading_symbol`, and optionally
`order_reference_id` and `trigger_price`.

### Enum values actually seen in the docs

| Field | Values confirmed | Python SDK constant |
|---|---|---|
| `product` | `CNC` | `PRODUCT_CNC` |
| `order_type` | `MARKET`, `LIMIT` | `ORDER_TYPE_LIMIT` |
| `exchange` | `NSE` | `EXCHANGE_NSE` |
| `segment` | `CASH`, `FNO` | `SEGMENT_CASH` |
| `transaction_type` | `BUY` | `TRANSACTION_TYPE_BUY` |
| `validity` | `DAY` | `VALIDITY_DAY` |

`SELL` is not quoted verbatim anywhere we read, though it plainly exists. Confirm the
exact spelling before the first sell. `// TODO(verify)`

The combination this bot is allowed to send is therefore fixed and total:
`exchange=NSE`, `segment=CASH`, `product=CNC`, `order_type=LIMIT`, `validity=DAY`.
`SegmentGuard` enforces exactly that set, and `order_type` is not a runtime choice —
there is no MARKET value anywhere in our own types.

### `order_reference_id` — the idempotency field

- Optional string on `place_order`.
- **8–20 characters, alphanumeric.**

This is the field the plan's deterministic tag goes in. See "Open conflict" below.

## Verified: rate limits

| Category | Per second | Per minute |
|---|---|---|
| Authentication | 5 | 30 |
| Orders | 10 | 250 |
| Live data | 10 | 300 |
| Non-trading | 20 | 500 |

Token generation is additionally capped at 150 requests per 24 hours.

Our self-imposed ceiling of ≤ 1 order/second (constraint 5) sits an order of magnitude
under Groww's 10/sec and far under the 10/sec SEBI retail-algo threshold, so the client
side limiter is the binding constraint, as intended.

---

## Where the live API does NOT match the docs

Verified against real responses captured with a read-only token on 2026-09-25/28, kept in
`tests/live/fixtures/real/`. Both of these would have been live failures.

### 1. `last_trade_time` is epoch SECONDS, not milliseconds

The docs state epoch milliseconds and show `1633072800000` (13 digits). The real response
carries `1790332190` — ten digits, epoch **seconds**, i.e. 2026-09-25 15:59:50 IST.

Read as milliseconds that is 1970-01-21, which would make every price look 56 years stale and
the stale-LTP guard refuse to ever trade. `instant_from_epoch_number()` now accepts both and
decides by magnitude; the two ranges do not overlap for any date this bot could see.

### 2. Candles have SEVEN fields and an ISO-8601 string timestamp

The docs say six elements with an epoch-seconds timestamp. The real response is:

```json
["2026-09-25T09:15:00", 163.16, 163.16, 161.76, 161.76, 744635, null]
```

So: an ISO-8601 **local date-time string** (no offset; the values match NSE session hours, so
IST), and a seventh element that is `null` and undocumented. The parser now accepts either
timestamp form and ignores extra trailing elements. `// TODO(verify)` what the seventh is.

The payload also carries an undocumented `closing_price` alongside `candles`.

**Update 2026-09-29: the candle response has changed back.** The same request for the same
day (WIPRO 5-minute, 2026-09-25) now returns the *documented* shape: epoch-seconds
timestamps and six fields, no `closing_price`. This held for epoch and for string
`start_time`/`end_time`, and for one-day and multi-day ranges. The parser accepts both
shapes, so nothing broke. The old fixture stays as a test of the ISO form.

### 2a. Intraday candle volume is a running total for the day (observed 2026-09-29)

In the current response, the volume of a 5-minute candle is the **day's cumulative volume
up to and including that bar**, not the bar's own volume:

| 2026-09-25 | old fixture (per bar) | now (running total) | difference |
|---|---|---|---|
| 09:15 | 744,635 | 817,045 | (includes 72,410 of pre-open) |
| 09:20 | 226,227 | 1,043,272 | 226,227 |
| 09:25 | 241,935 | 1,285,207 | 241,935 |

The last bar's total matches the daily candle's volume. `GrowwBarSource` turns totals into
per-bar volumes by differencing within each day (`volume_is_cumulative`, on by default). It
refuses the data if a total ever falls, rather than guess. The first bar of each day keeps
its total, which includes the pre-open auction. Daily candles are unaffected.

Also seen: the 15:20 five-minute candle was missing on both 2026-09-25 and 2026-09-28, and the
15:25 candle has open = high = low = close. The bar source copes with a missing bar (its
volume lands in the next bar's difference). `// TODO(verify)` both with Groww.

### 3. Smaller differences

- `quote`'s `ohlc` is a real nested JSON object. The docs render it as a string, which was a
  documentation artifact.
- Holdings are under `payload.holdings`, positions under `payload.positions` (both confirmed,
  both empty on this account).
- `/live-data/ltp` and `/live-data/ohlc` confirm they carry **no timestamp at all**, which is
  why prices are read from `/live-data/quote`.

### Practical note on instrument choice

RELIANCE trades at ~₹1226, so a single share exceeds the ₹1000 cap and the bot could never
buy one. WIPRO at ~₹164 allows six shares within the cap. Whatever instrument is chosen has to
clear that bar before anything else.

## Open conflict: the order tag does not fit

`plan.md` and the original spec call for a deterministic tag shaped
`bot-YYYYMMDD-SYMBOL-SIDE`, e.g. `bot-20260926-RELIANCE-BUY`.

That **cannot be sent**: `order_reference_id` is 8–20 characters and alphanumeric, while
that tag is 25 characters and contains hyphens. Both rules are broken.

This needs a decision, not a guess — a tag format is the whole basis of idempotency, and
if it silently differs between the placing call and the duplicate-check lookup, the bot
can place a second order on a re-run. Proposed replacement:

```
bot<YYYYMMDD><B|S><SYM4>      e.g. bot20260926BRELI
 3      8       1    4        = 16 characters, alphanumeric
```

where `SYM4` is the first four alphanumeric characters of the trading symbol,
uppercased. Deterministic, within the limit, and still greppable in the broker's order
book. Two symbols sharing a four-character prefix would collide, which is acceptable
only because constraint 4 fixes the bot to one instrument; if that ever changes, this
scheme has to change with it.

---

## Gaps — still needed before Session 12 (order placement)

None of these may be guessed. Each needs the doc page fetched and quoted here first.
The read-only MVP does not need any of them.

- Modify order: path and body.
- Cancel order: path and body.
- Order list for today: path, and how "today" is expressed.
- Holdings: path, and specifically how T1 / unsettled quantity is represented.
- Positions: path.
- Funds / margin: path, and which field is genuinely *available* cash to spend.
- Instruments master: path, and whether it publishes **tick size** and lot size.
  Constraint: tick size must come from here or config, never hardcoded. Until this is
  read, tick size stays in `config/live.json`.
- Order status/state enum values, including the rejected-for-authorisation
  (DDPI / eDIS / TPIN) case that must be handled without retrying.
- The exact spelling of the SELL transaction type (only "BUY" is quoted in the docs).
- Error response body shape, so broker errors can be mapped onto `ErrorCode`.

Likely subpage URLs, by analogy with the ones that worked
(`/trade-api/docs/curl/historical-data`, `/trade-api/docs/curl/live-data`):
`/trade-api/docs/curl/orders`, `/trade-api/docs/curl/portfolio`,
`/trade-api/docs/curl/instruments`.
