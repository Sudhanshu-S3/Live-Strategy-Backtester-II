#ifndef HFT_SYSTEM_LIVE_GROWWDATACLIENT_H
#define HFT_SYSTEM_LIVE_GROWWDATACLIENT_H

#include <memory>
#include <string>
#include <vector>

#include "../core/Clock.h"
#include "../core/Money.h"
#include "../core/Result.h"
#include "BrokerTypes.h"
#include "HttpClient.h"
#include "IBroker.h"

namespace hft_system::live
{

    // A daily bar whose prices are the exact decimal text Groww sent, for exporting history to
    // the backtester. Split- and bonus-adjusted history legitimately carries prices finer than
    // a paisa (a 1:1 bonus halves 408.15 to 204.075), which Paise rightly refuses. Nothing
    // that decides a trade reads this type.
    struct DecimalBar
    {
        Instant      start{};  // when the candle opens; IST midnight for a daily candle
        IstDate      date{};
        std::string  open;
        std::string  high;
        std::string  low;
        std::string  close;
        std::int64_t volume = 0;
    };

    // Read-only market data from the Groww Trade API.
    //
    // This implements IMarketDataSource and nothing more. It is NOT an IBroker: it has no
    // way to place, cancel or even query an order, and the HTTP client it holds can only
    // issue GETs. That is what makes it safe to point at the real API with a real token
    // while the rest of the bot is still being built.
    //
    // Prices arrive from Groww as JSON floating point numbers. They are NOT read as
    // doubles. Instead the raw JSON token text is taken and parsed as an exact decimal into
    // Paise, so no price in this system is ever represented as a float even in transit.
    // That is rule 10 taken literally, and it is why this class uses simdjson's On-Demand
    // parser: only On-Demand exposes the raw token text.
    class GrowwDataClient : public IMarketDataSource
    {
    public:
        GrowwDataClient(std::shared_ptr<IHttpClient> http,
                        std::string                  access_token,
                        int                          timeout_seconds = 10);

        // GET /live-data/quote, which carries `last_trade_time` as well as `last_price`.
        // The `/live-data/ltp` endpoint is not used: it returns no timestamp, and a price of
        // unknown age cannot be checked for staleness.
        Result<Ltp> get_ltp(const std::string& trading_symbol) override;

        // GET /historical/candle/range with interval_in_minutes=1440.
        //
        // `from` and `to` are IST dates, inclusive. They are sent as epoch seconds rather
        // than the documented "yyyy-MM-dd HH:mm:ss" form, because the docs do not state
        // which timezone that string is interpreted in and epoch seconds cannot be
        // misread.
        Result<std::vector<Bar>> get_daily_bars(const std::string& trading_symbol,
                                                IstDate            from,
                                                IstDate            to) override;

        // The same request, with prices kept as exact decimal text instead of Paise. For
        // backtest export only; see DecimalBar.
        Result<std::vector<DecimalBar>> get_daily_bars_exact(const std::string& trading_symbol,
                                                             IstDate            from,
                                                             IstDate            to);

        // Candles of any documented interval (1, 5, 10, 60, 240, 1440, 10080 minutes) whose
        // start lies between `start` and `end`, with exact prices. The caller keeps the range
        // within that interval's documented maximum (groww::max_range_days).
        Result<std::vector<DecimalBar>> get_candles_exact(const std::string& trading_symbol,
                                                          Instant            start,
                                                          Instant            end,
                                                          int                interval_minutes);

        // --- exposed for tests --------------------------------------------------------

        // Parses a candle-range response body. Split out so fixtures can be replayed
        // without any HTTP at all.
        static Result<std::vector<Bar>> parse_candles(const std::string& body);

        // Parses the same body, keeping each price as the exact decimal text sent. Accepts
        // sub-paisa precision; still refuses anything that is not a plain decimal number.
        static Result<std::vector<DecimalBar>> parse_candles_exact(const std::string& body);

        // Parses a quote response body.
        static Result<Ltp> parse_quote(const std::string& body,
                                       const std::string& trading_symbol);

        // The URL this client would request for a given bar range, so tests can assert the
        // query is built correctly without making a call.
        std::string build_candles_url(const std::string& trading_symbol,
                                      IstDate            from,
                                      IstDate            to) const;
        std::string build_candles_url(const std::string& trading_symbol,
                                      Instant            start,
                                      Instant            end,
                                      int                interval_minutes) const;
        std::string build_quote_url(const std::string& trading_symbol) const;

    private:
        std::vector<HttpHeader> auth_headers() const;
        Result<HttpResponse>    perform_get(const std::string& url) const;

        std::shared_ptr<IHttpClient> http_;
        std::string                  access_token_;
        int                          timeout_seconds_;
    };

}  // namespace hft_system::live

#endif  // HFT_SYSTEM_LIVE_GROWWDATACLIENT_H
