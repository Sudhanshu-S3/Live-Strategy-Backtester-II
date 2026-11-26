#include "../../../include/live/broker/GrowwDataClient.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <string>
#include <utility>

#include "../../../include/live/broker/GrowwEndpoints.h"
#include "simdjson.h"

namespace hft_system::live
{
    namespace
    {
        // Percent-encodes anything that is not unreserved, so that a symbol containing '&'
        // (M&M) or a space cannot break out of its query parameter.
        std::string url_encode(std::string_view text)
        {
            static constexpr char kHex[] = "0123456789ABCDEF";
            std::string           out;
            out.reserve(text.size());
            for (unsigned char c : text)
            {
                const bool unreserved =
                    std::isalnum(c) != 0 || c == '-' || c == '_' || c == '.' || c == '~';
                if (unreserved)
                {
                    out += static_cast<char>(c);
                }
                else
                {
                    out += '%';
                    out += kHex[c >> 4];
                    out += kHex[c & 0x0F];
                }
            }
            return out;
        }

        // Takes the leading run of characters that can appear in a JSON number. simdjson's
        // raw_json_token() may include trailing whitespace or the following delimiter, so the
        // token is trimmed to the number itself.
        std::string_view trim_number_token(std::string_view raw)
        {
            std::size_t end = 0;
            while (end < raw.size())
            {
                const char c       = raw[end];
                const bool numeric = (c >= '0' && c <= '9') ||
                                     c ==
                                     '-' ||
                                     c ==
                                     '+' ||
                                     c ==
                                     '.' ||
                                     c ==
                                     'e' ||
                                     c == 'E';
                if (!numeric)
                {
                    break;
                }
                ++end;
            }
            return raw.substr(0, end);
        }

        // Converts a raw JSON number token into exact Paise, without going through a double.
        //
        // Groww sends prices as JSON floats such as 150.1 or 152.4. Those are exact decimals
        // as written, so they convert exactly. A value carrying more than two decimal places
        // is accepted only when the extra digits are zeros (150.1000 is still 150.10);
        // anything genuinely finer than a paisa is an error rather than a silent rounding,
        // because rounding money quietly is the bug this whole scheme exists to prevent.
        Result<Paise> paise_from_number_token(std::string_view raw,
                                              const char*      what)
        {
            std::string text(trim_number_token(raw));
            if (text.empty())
            {
                return Result<Paise>::fail(
                    ErrorCode::PARSE,
                    std::string(what) + " is not a number: '" + std::string(raw) + "'");
            }
            if (text.find('e') != std::string::npos || text.find('E') != std::string::npos)
            {
                return Result<Paise>::fail(
                    ErrorCode::PARSE,
                    std::string(what) +
                        " '" +
                        text +
                        "' is in exponent notation, which this parser deliberately does not accept "
                        "for money");
            }

            // Drop redundant trailing zeros beyond two decimal places, so "150.1000" parses
            // while "150.1001" still fails.
            const std::size_t dot = text.find('.');
            if (dot != std::string::npos && text.size() - dot - 1 > 2)
            {
                std::size_t last = text.size();
                while (last > dot + 3 && text[last - 1] == '0')
                {
                    --last;
                }
                text.resize(last);
            }

            auto parsed = Paise::parse_rupees(text);
            if (parsed.is_err())
            {
                return Result<Paise>::fail(
                    ErrorCode::PARSE,
                    std::string(what) + " '" + text + "': " + parsed.error().message);
            }
            return parsed;
        }

        // Turns an epoch number into an Instant, tolerating both seconds and milliseconds.
        //
        // This is not defensive padding. The docs state that quote's `last_trade_time` is
        // epoch milliseconds and show a 13-digit example, but the live API returns 10-digit
        // epoch SECONDS (1790332190 = 2026-09-25 15:59:50 IST). Reading that as milliseconds
        // puts it in January 1970, which would make every price look decades stale and the
        // stale-LTP guard reject everything forever.
        //
        // The two ranges do not overlap for any date this bot could see: epoch seconds for
        // 2001-2286 are 10 digits, while milliseconds for those years are 13. So the
        // magnitude decides, and both the documented and the observed form work.
        Instant instant_from_epoch_number(std::int64_t value)
        {
            constexpr std::int64_t kMillisecondThreshold = 100'000'000'000LL;  // ~1973 in ms
            if (value >= kMillisecondThreshold)
            {
                return Instant{std::chrono::milliseconds{value}};
            }
            return Instant{std::chrono::seconds{value}};
        }

        // Parses a candle timestamp given as an ISO-8601 local date-time, "2026-09-25T09:15:00".
        //
        // The docs say candle timestamps are epoch seconds, but the live API returns strings
        // in this form with no timezone offset. The values line up with NSE session hours
        // (09:15 to 15:30), so they are IST.
        // TODO(verify) that these strings are always IST and never carry an offset.
        //
        // Returns the instant the candle starts. A bare date is taken as IST midnight; an
        // intraday candle keeps its time, which a 5-minute bar cannot do without.
        Result<Instant> ist_instant_from_iso_timestamp(std::string_view text)
        {
            if (text.size() < 10)
            {
                return Result<Instant>::fail(
                    ErrorCode::PARSE, "candle timestamp '" + std::string(text) + "' is too short");
            }
            auto date = IstDate::parse(text.substr(0, 10));
            if (date.is_err())
            {
                return Result<Instant>(date.error());
            }
            IstTimeOfDay time{0, 0, 0};
            if (text.size() > 10)
            {
                if (text[10] != 'T' && text[10] != ' ')
                {
                    return Result<Instant>::fail(
                        ErrorCode::PARSE,
                        "candle timestamp '" + std::string(text) + "' is not a date-time");
                }
                auto parsed = IstTimeOfDay::parse(text.substr(11));
                if (parsed.is_err())
                {
                    return Result<Instant>::fail(
                        ErrorCode::PARSE,
                        "candle timestamp '" + std::string(text) + "': " + parsed.error().message);
                }
                time = parsed.value();
            }
            return Result<Instant>::ok(instant_of_ist(date.value(), time));
        }

        // Confirms the envelope is a success before reading the payload, so a Groww error
        // body is never mistaken for missing data.
        Status check_envelope(simdjson::ondemand::document& doc)
        {
            std::string_view status;
            if (doc[groww::kKeyStatus].get_string().get(status) != simdjson::SUCCESS)
            {
                return fail_status(ErrorCode::PARSE, "response has no 'status' field");
            }
            if (status != groww::kStatusSuccess)
            {
                return fail_status(ErrorCode::HTTP_STATUS,
                                   "Groww reported status '" + std::string(status) + "'");
            }
            return ok_status();
        }

        // Price field names by candle index, for error messages.
        constexpr const char* kCandlePriceNames[] = {
            "", "candle open", "candle high", "candle low", "candle close"};

        // Digits, optionally followed by a point and more digits: the only form an exported
        // price may take. No sign, no exponent, nothing a CSV reader could misread.
        bool is_plain_decimal(std::string_view text)
        {
            auto all_digits = [](std::string_view part)
            {
                return !part.empty() &&
                       std::all_of(
                           part.begin(), part.end(), [](char c) { return c >= '0' && c <= '9'; });
            };
            const std::size_t dot = text.find('.');
            if (dot == std::string_view::npos)
            {
                return all_digits(text);
            }
            return all_digits(text.substr(0, dot)) && all_digits(text.substr(dot + 1));
        }

        // Walks payload.candles in a candle-range response. For each candle it calls on_price
        // for the open, high, low and close in wire order, with the candle index and the raw
        // JSON token, then on_candle with the session date and the volume. Either callback
        // stops the walk by returning an error. on_candle gets the candle's start instant.
        //
        // Shared by the strict Paise parse the bot decides on and the exact-text parse used to
        // export history to the backtester, so the two cannot disagree about the wire format.
        template <typename OnPrice,
                  typename OnCandle>
        Status walk_candles(const std::string& body,
                            OnPrice&&          on_price,
                            OnCandle&&         on_candle)
        {
            simdjson::ondemand::parser   parser;
            simdjson::padded_string      padded(body);
            simdjson::ondemand::document doc;
            if (parser.iterate(padded).get(doc) != simdjson::SUCCESS)
            {
                return fail_status(ErrorCode::PARSE, "candle response is not valid JSON");
            }

            auto envelope = check_envelope(doc);
            if (envelope.is_err())
            {
                return envelope;
            }

            simdjson::ondemand::array candles;
            if (doc[groww::kKeyPayload][groww::kKeyCandles].get_array().get(candles) !=
                simdjson::SUCCESS)
            {
                return fail_status(ErrorCode::PARSE,
                                   "candle response has no payload.candles array; if Groww has "
                                   "renamed this field, "
                                   "update GrowwEndpoints.h rather than working around it here");
            }

            for (auto candle_value : candles)
            {
                simdjson::ondemand::array fields;
                if (candle_value.get_array().get(fields) != simdjson::SUCCESS)
                {
                    return fail_status(ErrorCode::PARSE, "a candle is not an array");
                }

                // Each candle is [timestamp, open, high, low, close, volume, ...] in that order.
                //
                // The live API returns SEVEN elements, with a trailing null the docs do not
                // mention, so extra trailing elements are tolerated rather than treated as a
                // malformed candle. Only the first six positions are read.
                // TODO(verify) what the seventh element is.
                std::size_t  index     = 0;
                bool         have_date = false;
                Instant      bar_start{};
                std::int64_t volume = 0;

                for (auto field : fields)
                {
                    if (index >= groww::kCandleFieldCount)
                    {
                        ++index;
                        continue;  // an extra trailing element; ignored on purpose
                    }

                    std::string_view raw;
                    if (field.raw_json_token().get(raw) != simdjson::SUCCESS)
                    {
                        return fail_status(ErrorCode::PARSE, "could not read a candle field");
                    }

                    switch (index)
                    {
                        case groww::kCandleIndexTimestamp:
                        {
                            // The docs say epoch seconds; the live API sends an ISO-8601 local
                            // date-time string such as "2026-09-25T09:15:00". Both are accepted, so
                            // this works against the documented shape and the observed one.
                            if (!raw.empty() && raw.front() == '"')
                            {
                                const std::size_t closing = raw.find('"', 1);
                                if (closing == std::string_view::npos)
                                {
                                    return fail_status(ErrorCode::PARSE,
                                                       "candle timestamp string is not terminated");
                                }
                                auto parsed =
                                    ist_instant_from_iso_timestamp(raw.substr(1, closing - 1));
                                if (parsed.is_err())
                                {
                                    return Status(parsed.error());
                                }
                                bar_start = parsed.value();
                            }
                            else
                            {
                                const std::string_view number  = trim_number_token(raw);
                                std::int64_t           epoch   = 0;
                                const char*            begin   = number.data();
                                const char*            end     = begin + number.size();
                                auto                   outcome = std::from_chars(begin, end, epoch);
                                if (outcome.ec != std::errc() || outcome.ptr != end)
                                {
                                    return fail_status(ErrorCode::PARSE,
                                                       "candle timestamp is neither an ISO-8601 "
                                                       "string nor an integer: '" +
                                                           std::string(number) +
                                                           "'");
                                }
                                bar_start = instant_from_epoch_number(epoch);
                            }
                            have_date = true;
                            break;
                        }
                        case groww::kCandleIndexVolume:
                        {
                            const std::string_view number  = trim_number_token(raw);
                            const char*            begin   = number.data();
                            const char*            end     = begin + number.size();
                            auto                   outcome = std::from_chars(begin, end, volume);
                            if (outcome.ec != std::errc() || outcome.ptr != end)
                            {
                                return fail_status(ErrorCode::PARSE,
                                                   "candle volume is not an integer: '" +
                                                       std::string(number) +
                                                       "'");
                            }
                            break;
                        }
                        case groww::kCandleIndexOpen:
                        case groww::kCandleIndexHigh:
                        case groww::kCandleIndexLow:
                        case groww::kCandleIndexClose:
                        {
                            auto accepted = on_price(index, raw);
                            if (accepted.is_err())
                            {
                                return accepted;
                            }
                            break;
                        }
                        default:
                            break;
                    }
                    ++index;
                }

                if (index < groww::kCandleFieldCount || !have_date)
                {
                    return fail_status(ErrorCode::PARSE,
                                       "a candle has " +
                                           std::to_string(index) +
                                           " fields, expected at least " +
                                           std::to_string(groww::kCandleFieldCount));
                }

                auto accepted = on_candle(bar_start, volume);
                if (accepted.is_err())
                {
                    return accepted;
                }
            }
            return ok_status();
        }
    }  // namespace

    GrowwDataClient::GrowwDataClient(std::shared_ptr<IHttpClient> http,
                                     std::string                  access_token,
                                     int                          timeout_seconds)
        : http_(std::move(http))
        , access_token_(std::move(access_token))
        , timeout_seconds_(timeout_seconds)
    {
    }

    std::vector<HttpHeader> GrowwDataClient::auth_headers() const
    {
        return {
            HttpHeader{       std::string(groww::kHeaderAccept),std::string(groww::kHeaderAcceptValue)                                              },
            HttpHeader{   std::string(groww::kHeaderApiVersion),
                       std::string(groww::kHeaderApiVersionValue)                    },
            HttpHeader{std::string(groww::kHeaderAuthorization),
                       std::string(groww::kHeaderAuthorizationPrefix) + access_token_},
        };
    }

    std::string GrowwDataClient::build_candles_url(const std::string& trading_symbol,
                                                   IstDate            from,
                                                   IstDate            to) const
    {
        // The whole of `from` through the whole of `to`, in IST, as epoch seconds.
        return build_candles_url(trading_symbol,
                                 instant_of_ist(from, IstTimeOfDay{0, 0, 0}),
                                 instant_of_ist(to, IstTimeOfDay{23, 59, 59}),
                                 groww::kIntervalDailyMinutes);
    }

    std::string GrowwDataClient::build_candles_url(const std::string& trading_symbol,
                                                   Instant            start,
                                                   Instant            end,
                                                   int                interval_minutes) const
    {
        const auto start_epoch =
            std::chrono::duration_cast<std::chrono::seconds>(start.time_since_epoch()).count();
        const auto end_epoch =
            std::chrono::duration_cast<std::chrono::seconds>(end.time_since_epoch()).count();

        std::string url(groww::kBaseUrl);
        url += groww::kPathHistoricalCandleRange;
        url += "?";
        url += groww::kParamExchange;
        url += "=";
        url += groww::kExchangeNse;
        url += "&";
        url += groww::kParamSegment;
        url += "=";
        url += groww::kSegmentCash;
        url += "&";
        url += groww::kParamTradingSymbol;
        url += "=";
        url += url_encode(trading_symbol);
        url += "&";
        url += groww::kParamStartTime;
        url += "=";
        url += std::to_string(start_epoch);
        url += "&";
        url += groww::kParamEndTime;
        url += "=";
        url += std::to_string(end_epoch);
        url += "&";
        url += groww::kParamIntervalInMinutes;
        url += "=";
        url += std::to_string(interval_minutes);
        return url;
    }

    std::string GrowwDataClient::build_quote_url(const std::string& trading_symbol) const
    {
        std::string url(groww::kBaseUrl);
        url += groww::kPathLiveQuote;
        url += "?";
        url += groww::kParamExchange;
        url += "=";
        url += groww::kExchangeNse;
        url += "&";
        url += groww::kParamSegment;
        url += "=";
        url += groww::kSegmentCash;
        url += "&";
        url += groww::kParamTradingSymbol;
        url += "=";
        url += url_encode(trading_symbol);
        return url;
    }

    Result<HttpResponse> GrowwDataClient::perform_get(const std::string& url) const
    {
        if (!http_)
        {
            return Result<HttpResponse>::fail(ErrorCode::INTERNAL, "no HTTP client configured");
        }
        if (access_token_.empty())
        {
            return Result<HttpResponse>::fail(ErrorCode::TOKEN_MISSING,
                                              "no access token; run the manual login first");
        }

        HttpRequest request;
        request.url             = url;
        request.headers         = auth_headers();
        request.timeout_seconds = timeout_seconds_;

        auto response = http_->get(request);
        if (response.is_err())
        {
            return response;
        }

        const long status = response.value().status_code;
        if (status == 401 || status == 403)
        {
            // Most likely an expired token, which is a normal morning occurrence rather than
            // a defect. The body is not included: it could echo request details.
            return Result<HttpResponse>::fail(ErrorCode::AUTH_REJECTED,
                                              "Groww rejected the access token (HTTP " +
                                                  std::to_string(status) +
                                                  "); log in again and rewrite the token file");
        }
        if (status == 429)
        {
            return Result<HttpResponse>::fail(ErrorCode::RATE_LIMITED,
                                              "Groww rate limit hit (HTTP 429)");
        }
        if (status < 200 || status >= 300)
        {
            return Result<HttpResponse>::fail(ErrorCode::HTTP_STATUS,
                                              "Groww returned HTTP " + std::to_string(status));
        }
        return response;
    }

    Result<std::vector<Bar>> GrowwDataClient::parse_candles(const std::string& body)
    {
        std::vector<Bar> bars;
        Bar              bar;
        auto             walked = walk_candles(
            body,
            [&](std::size_t index, std::string_view raw) -> Status
            {
                auto price = paise_from_number_token(raw, kCandlePriceNames[index]);
                if (price.is_err())
                {
                    return Status(price.error());
                }
                if (index == groww::kCandleIndexOpen)
                {
                    bar.open = price.value();
                }
                else if (index == groww::kCandleIndexHigh)
                {
                    bar.high = price.value();
                }
                else if (index == groww::kCandleIndexLow)
                {
                    bar.low = price.value();
                }
                else
                {
                    bar.close = price.value();
                }
                return ok_status();
            },
            [&](Instant start, std::int64_t volume) -> Status
            {
                bar.date   = ist_date_of(start);
                bar.volume = volume;
                bars.push_back(bar);
                bar = Bar{};
                return ok_status();
            });
        if (walked.is_err())
        {
            return Result<std::vector<Bar>>(walked.error());
        }
        return Result<std::vector<Bar>>::ok(bars);
    }

    Result<std::vector<DecimalBar>> GrowwDataClient::parse_candles_exact(const std::string& body)
    {
        std::vector<DecimalBar> bars;
        DecimalBar              bar;
        auto                    walked = walk_candles(
            body,
            [&](std::size_t index, std::string_view raw) -> Status
            {
                const std::string_view number = trim_number_token(raw);
                if (!is_plain_decimal(number))
                {
                    return fail_status(ErrorCode::PARSE,
                                       std::string(kCandlePriceNames[index]) +
                                           " '" +
                                           std::string(number) +
                                           "' is not a plain decimal number");
                }
                if (index == groww::kCandleIndexOpen)
                {
                    bar.open.assign(number);
                }
                else if (index == groww::kCandleIndexHigh)
                {
                    bar.high.assign(number);
                }
                else if (index == groww::kCandleIndexLow)
                {
                    bar.low.assign(number);
                }
                else
                {
                    bar.close.assign(number);
                }
                return ok_status();
            },
            [&](Instant start, std::int64_t volume) -> Status
            {
                bar.date   = ist_date_of(start);
                bar.start  = start;
                bar.volume = volume;
                bars.push_back(bar);
                bar = DecimalBar{};
                return ok_status();
            });
        if (walked.is_err())
        {
            return Result<std::vector<DecimalBar>>(walked.error());
        }
        return Result<std::vector<DecimalBar>>::ok(bars);
    }

    Result<Ltp> GrowwDataClient::parse_quote(const std::string& body,
                                             const std::string& trading_symbol)
    {
        simdjson::ondemand::parser   parser;
        simdjson::padded_string      padded(body);
        simdjson::ondemand::document doc;
        if (parser.iterate(padded).get(doc) != simdjson::SUCCESS)
        {
            return Result<Ltp>::fail(ErrorCode::PARSE, "quote response is not valid JSON");
        }

        auto envelope = check_envelope(doc);
        if (envelope.is_err())
        {
            return Result<Ltp>(envelope.error());
        }

        simdjson::ondemand::object payload;
        if (doc[groww::kKeyPayload].get_object().get(payload) != simdjson::SUCCESS)
        {
            return Result<Ltp>::fail(ErrorCode::PARSE, "quote response has no payload object");
        }

        // last_trade_time first, because On-Demand reads fields in document order and the
        // documented response lists it before last_price.
        std::int64_t last_trade_time = 0;
        if (payload[groww::kKeyLastTradeTime].get_int64().get(last_trade_time) != simdjson::SUCCESS)
        {
            return Result<Ltp>::fail(
                ErrorCode::PARSE,
                "quote response has no integer last_trade_time; without it the age of this price "
                "is unknown and it must not be traded on");
        }

        std::string_view raw_price;
        if (payload[groww::kKeyLastPrice].raw_json_token().get(raw_price) != simdjson::SUCCESS)
        {
            return Result<Ltp>::fail(ErrorCode::PARSE, "quote response has no last_price");
        }
        auto price = paise_from_number_token(raw_price, "last_price");
        if (price.is_err())
        {
            return Result<Ltp>(price.error());
        }
        if (!price.value().is_positive())
        {
            return Result<Ltp>::fail(
                ErrorCode::PARSE,
                "last_price is " + price.value().to_string() + ", which cannot be a traded price");
        }

        Ltp ltp;
        ltp.trading_symbol = trading_symbol;
        ltp.price          = price.value();
        // The docs say epoch milliseconds; the live API sends epoch seconds. Both are
        // handled, decided by magnitude — see instant_from_epoch_number.
        ltp.as_of          = instant_from_epoch_number(last_trade_time);
        return Result<Ltp>::ok(ltp);
    }

    Result<Ltp> GrowwDataClient::get_ltp(const std::string& trading_symbol)
    {
        auto response = perform_get(build_quote_url(trading_symbol));
        if (response.is_err())
        {
            return Result<Ltp>(response.error());
        }
        return parse_quote(response.value().body, trading_symbol);
    }

    Result<std::vector<Bar>> GrowwDataClient::get_daily_bars(const std::string& trading_symbol,
                                                             IstDate            from,
                                                             IstDate            to)
    {
        auto response = perform_get(build_candles_url(trading_symbol, from, to));
        if (response.is_err())
        {
            return Result<std::vector<Bar>>(response.error());
        }
        return parse_candles(response.value().body);
    }

    Result<std::vector<DecimalBar>> GrowwDataClient::get_candles_exact(
        const std::string& trading_symbol,
        Instant            start,
        Instant            end,
        int                interval_minutes)
    {
        if (groww::max_range_days(interval_minutes) < 0)
        {
            return Result<std::vector<DecimalBar>>::fail(
                ErrorCode::INVALID_REQUEST,
                std::to_string(interval_minutes) +
                    "-minute candles are not an interval Groww documents");
        }
        auto response =
            perform_get(build_candles_url(trading_symbol, start, end, interval_minutes));
        if (response.is_err())
        {
            return Result<std::vector<DecimalBar>>(response.error());
        }
        return parse_candles_exact(response.value().body);
    }

    Result<std::vector<DecimalBar>> GrowwDataClient::get_daily_bars_exact(
        const std::string& trading_symbol,
        IstDate            from,
        IstDate            to)
    {
        auto response = perform_get(build_candles_url(trading_symbol, from, to));
        if (response.is_err())
        {
            return Result<std::vector<DecimalBar>>(response.error());
        }
        return parse_candles_exact(response.value().body);
    }

}  // namespace hft_system::live
