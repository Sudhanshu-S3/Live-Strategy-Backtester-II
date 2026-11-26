#ifndef HFT_SYSTEM_LIVE_GROWWENDPOINTS_H
#define HFT_SYSTEM_LIVE_GROWWENDPOINTS_H

#include <cstdint>
#include <string_view>

// Every Groww Trade API path, query parameter, header, wire enum value and response key
// lives in this one header. Nothing else in the codebase may hardcode an endpoint or a
// field name.
//
// Source: https://groww.in/trade-api/docs/curl and its subpages, read 2026-09-28.
// See docs/groww-api.md for the quoted originals.
//
// Anything not stated in those docs is marked `// TODO(verify)` and must be confirmed
// before it is relied on. Nothing here is invented.

namespace hft_system::live::groww
{

    // The documented curl examples use full URLs of the form
    // `https://api.groww.in/v1/historical/candle/range`, which settles an ambiguity in the
    // introduction page: there is exactly one `/v1`, in the base URL, and the paths below
    // are relative to it.
    inline constexpr std::string_view kBaseUrl = "https://api.groww.in/v1";

    // --- headers ----------------------------------------------------------------

    inline constexpr std::string_view kHeaderAccept      = "Accept";
    inline constexpr std::string_view kHeaderAcceptValue = "application/json";

    inline constexpr std::string_view kHeaderApiVersion      = "X-API-VERSION";
    inline constexpr std::string_view kHeaderApiVersionValue = "1.0";

    // The value is "Bearer " followed by the access token. The token itself comes from the
    // token file written by the manual morning login and must never be logged.
    inline constexpr std::string_view kHeaderAuthorization       = "Authorization";
    inline constexpr std::string_view kHeaderAuthorizationPrefix = "Bearer ";

    // --- paths ------------------------------------------------------------------

    // Read-only market data.
    inline constexpr std::string_view kPathHistoricalCandleRange = "/historical/candle/range";
    inline constexpr std::string_view kPathLiveQuote             = "/live-data/quote";
    inline constexpr std::string_view kPathLiveOhlc              = "/live-data/ohlc";

    // `/live-data/ltp` is documented as returning a bare price per symbol with NO time
    // field of any kind. That makes it unusable here: the stale-LTP guard needs to know how
    // old a price is, and constraint 7 forbids acting on data of unknown age. Use
    // kPathLiveQuote instead, which carries `last_trade_time`. This constant exists only so
    // that the reason for avoiding it is written down next to it.
    inline constexpr std::string_view kPathLiveLtpDoNotUse = "/live-data/ltp";

    // Trading. Not used by the read-only MVP; wired up in Session 12.
    inline constexpr std::string_view kPathOrderCreate = "/order/create";
    inline constexpr std::string_view kPathOrderDetailPrefix =
        "/order/detail/";  // + groww_order_id

    // --- query parameters -------------------------------------------------------

    inline constexpr std::string_view kParamExchange          = "exchange";
    inline constexpr std::string_view kParamSegment           = "segment";
    inline constexpr std::string_view kParamTradingSymbol     = "trading_symbol";
    inline constexpr std::string_view kParamStartTime         = "start_time";
    inline constexpr std::string_view kParamEndTime           = "end_time";
    inline constexpr std::string_view kParamIntervalInMinutes = "interval_in_minutes";

    // Used by /live-data/ltp and /live-data/ohlc, which take a comma-separated list of
    // "<EXCHANGE>_<SYMBOL>" rather than separate exchange and symbol parameters.
    inline constexpr std::string_view kParamExchangeSymbols = "exchange_symbols";

    // --- wire enum values -------------------------------------------------------

    inline constexpr std::string_view kExchangeNse        = "NSE";
    inline constexpr std::string_view kSegmentCash        = "CASH";
    inline constexpr std::string_view kProductCnc         = "CNC";
    inline constexpr std::string_view kOrderTypeLimit     = "LIMIT";
    inline constexpr std::string_view kValidityDay        = "DAY";
    inline constexpr std::string_view kTransactionTypeBuy = "BUY";

    // "BUY" is quoted verbatim in the docs; "SELL" is not, although it plainly exists.
    // TODO(verify) the exact spelling before the first sell order.
    inline constexpr std::string_view kTransactionTypeSell = "SELL";

    // --- response keys ----------------------------------------------------------

    inline constexpr std::string_view kKeyStatus     = "status";
    inline constexpr std::string_view kKeyPayload    = "payload";
    inline constexpr std::string_view kStatusSuccess = "SUCCESS";

    // Historical candles: payload.candles is an array of arrays, each
    // [timestamp_epoch_seconds, open, high, low, close, volume] in that order.
    inline constexpr std::string_view kKeyCandles           = "candles";
    inline constexpr std::size_t      kCandleFieldCount     = 6;
    inline constexpr std::size_t      kCandleIndexTimestamp = 0;
    inline constexpr std::size_t      kCandleIndexOpen      = 1;
    inline constexpr std::size_t      kCandleIndexHigh      = 2;
    inline constexpr std::size_t      kCandleIndexLow       = 3;
    inline constexpr std::size_t      kCandleIndexClose     = 4;
    inline constexpr std::size_t      kCandleIndexVolume    = 5;

    // Quote.
    inline constexpr std::string_view kKeyLastPrice     = "last_price";
    inline constexpr std::string_view kKeyLastTradeTime = "last_trade_time";  // epoch MILLISECONDS

    // --- candle intervals -------------------------------------------------------

    // interval_in_minutes, with the documented maximum range each one supports.
    //   1     -> 7 days      5   -> 15 days    10 -> 30 days
    //   60    -> 150 days    240 -> 365 days   1440 -> 1080 days
    //   10080 -> unlimited
    inline constexpr int kIntervalDailyMinutes = 1440;
    inline constexpr int kIntervalDailyMaxDays = 1080;

    struct CandleInterval
    {
        int minutes;
        int max_range_days;  // 0 means unlimited
    };

    inline constexpr CandleInterval kCandleIntervals[] = {
        {                    1,                     7},
        {                    5,                    15},
        {                   10,                    30},
        {                   60,                   150},
        {                  240,                   365},
        {kIntervalDailyMinutes, kIntervalDailyMaxDays},
        {                10080,                     0}
    };

    // The documented maximum range for an interval, or -1 if Groww does not offer it.
    constexpr int max_range_days(int interval_minutes)
    {
        for (const CandleInterval& interval : kCandleIntervals)
        {
            if (interval.minutes == interval_minutes)
            {
                return interval.max_range_days;
            }
        }
        return -1;
    }

    // --- rate limits ------------------------------------------------------------
    //
    // Documented per-category limits. Our own ceiling of one order per second
    // (constraint 5) is an order of magnitude below the orders limit, on purpose.
    inline constexpr int kRateLimitOrdersPerSecond     = 10;
    inline constexpr int kRateLimitOrdersPerMinute     = 250;
    inline constexpr int kRateLimitLiveDataPerSecond   = 10;
    inline constexpr int kRateLimitLiveDataPerMinute   = 300;
    inline constexpr int kRateLimitNonTradingPerSecond = 20;
    inline constexpr int kRateLimitNonTradingPerMinute = 500;

    // --- token ------------------------------------------------------------------

    // The access token is documented as expiring daily at 06:00. Taken as IST, since the
    // API is an Indian exchange API and every other time in it is exchange-local.
    // TODO(verify) that 06:00 is IST and not UTC.
    inline constexpr int kTokenExpiryHourIst = 6;

}  // namespace hft_system::live::groww

#endif  // HFT_SYSTEM_LIVE_GROWWENDPOINTS_H
