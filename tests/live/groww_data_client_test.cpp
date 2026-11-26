#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "gtest/gtest.h"
#include "live/broker/GrowwDataClient.h"
#include "live/broker/GrowwEndpoints.h"

using namespace hft_system::live;

namespace
{
    // Replays recorded responses. No test in this file touches the network.
    class FakeHttpClient : public IHttpClient
    {
    public:
        void reply_with(long        status,
                        std::string body)
        {
            status_ = status;
            body_   = std::move(body);
        }

        void fail_with(ErrorCode   code,
                       std::string message)
        {
            transport_error_ = Error(code, std::move(message));
            fail_            = true;
        }

        Result<HttpResponse> get(const HttpRequest& request) override
        {
            last_request_ = request;
            ++calls_;
            if (fail_)
            {
                return Result<HttpResponse>(transport_error_);
            }
            HttpResponse response;
            response.status_code = status_;
            response.body        = body_;
            return Result<HttpResponse>::ok(response);
        }

        const HttpRequest& last_request() const
        {
            return last_request_;
        }

        int calls() const
        {
            return calls_;
        }

    private:
        long        status_ = 200;
        std::string body_   = "{}";
        bool        fail_   = false;
        Error       transport_error_;
        HttpRequest last_request_;
        int         calls_ = 0;
    };

    // The response shape exactly as documented: payload.candles is an array of arrays of
    // [timestamp, open, high, low, close, volume].
    const char* kCandleFixture = R"({
      "status": "SUCCESS",
      "payload": {
        "candles": [
          [1633072800, 150.1, 155.0, 145.0, 152.4, 10000],
          [1633159200, 152.4, 158.25, 151.5, 157.05, 12500]
        ],
        "start_time": "2021-10-01 09:15:00",
        "end_time": "2021-10-02 09:15:00",
        "interval_in_minutes": 1440
      }
    })";

    const char* kQuoteFixture = R"({
      "status": "SUCCESS",
      "payload": {
        "last_trade_time": 1633072800000,
        "last_price": 149.5
      }
    })";

    std::shared_ptr<FakeHttpClient> fake()
    {
        return std::make_shared<FakeHttpClient>();
    }
}  // namespace

// --- candle parsing ----------------------------------------------------------

TEST(GrowwCandleParseTest,
     ParsesTheDocumentedResponseShape)
{
    auto bars = GrowwDataClient::parse_candles(kCandleFixture);
    ASSERT_TRUE(bars.is_ok()) << bars.error().describe();
    ASSERT_EQ(bars.value().size(), 2u);

    const Bar& first = bars.value()[0];
    EXPECT_EQ(first.open.to_string(), "150.10");
    EXPECT_EQ(first.high.to_string(), "155.00");
    EXPECT_EQ(first.low.to_string(), "145.00");
    EXPECT_EQ(first.close.to_string(), "152.40");
    EXPECT_EQ(first.volume, 10000);

    const Bar& second = bars.value()[1];
    EXPECT_EQ(second.open.to_string(), "152.40");
    EXPECT_EQ(second.high.to_string(), "158.25");
    EXPECT_EQ(second.close.to_string(), "157.05");
    EXPECT_EQ(second.volume, 12500);
}

// The candle timestamp is epoch seconds; the bar's date is that instant read in IST, which is
// the session it belongs to. 1633072800 is 2021-10-01 11:30 IST.
TEST(GrowwCandleParseTest,
     ConvertsEpochSecondsToTheIstSessionDate)
{
    auto bars = GrowwDataClient::parse_candles(kCandleFixture);
    ASSERT_TRUE(bars.is_ok());
    // 1633072800 is 2021-10-01 12:50 IST, so the bar belongs to the 1st.
    EXPECT_EQ(bars.value()[0].date.to_string(), "2021-10-01");
    EXPECT_EQ(bars.value()[1].date.to_string(), "2021-10-02");
}

// Prices arrive as JSON floats. They must NOT be read as doubles: the raw token text is
// parsed as an exact decimal. 0.07 and 0.29 are not exactly representable in binary floating
// point, so a double-based parser would land a paisa out on at least one of these.
TEST(GrowwCandleParseTest,
     ParsesPricesExactlyWithoutGoingThroughADouble)
{
    const char* body = R"({
      "status": "SUCCESS",
      "payload": { "candles": [[1633072800, 0.07, 0.29, 8.11, 1234.56, 1]] }
    })";
    auto        bars = GrowwDataClient::parse_candles(body);
    ASSERT_TRUE(bars.is_ok()) << bars.error().describe();
    EXPECT_EQ(bars.value()[0].open.raw(), 7);
    EXPECT_EQ(bars.value()[0].high.raw(), 29);
    EXPECT_EQ(bars.value()[0].low.raw(), 811);
    EXPECT_EQ(bars.value()[0].close.raw(), 123456);
}

TEST(GrowwCandleParseTest,
     AcceptsIntegerPricesAndRedundantTrailingZeros)
{
    const char* body = R"({
      "status": "SUCCESS",
      "payload": { "candles": [[1633072800, 150, 155.0, 145.00, 152.4000, 10]] }
    })";
    auto        bars = GrowwDataClient::parse_candles(body);
    ASSERT_TRUE(bars.is_ok()) << bars.error().describe();
    EXPECT_EQ(bars.value()[0].open.to_string(), "150.00");
    EXPECT_EQ(bars.value()[0].high.to_string(), "155.00");
    EXPECT_EQ(bars.value()[0].low.to_string(), "145.00");
    EXPECT_EQ(bars.value()[0].close.to_string(), "152.40");
}

// Genuinely finer than a paisa is an error, not a silent rounding.
TEST(GrowwCandleParseTest,
     RefusesSubPaisePrecision)
{
    const char* body = R"({
      "status": "SUCCESS",
      "payload": { "candles": [[1633072800, 150.123, 155.0, 145.0, 152.4, 10]] }
    })";
    auto        bars = GrowwDataClient::parse_candles(body);
    ASSERT_TRUE(bars.is_err());
    EXPECT_EQ(bars.error().code, ErrorCode::PARSE);
}

TEST(GrowwCandleParseTest,
     RefusesExponentNotationForMoney)
{
    const char* body = R"({
      "status": "SUCCESS",
      "payload": { "candles": [[1633072800, 1.501e2, 155.0, 145.0, 152.4, 10]] }
    })";
    auto        bars = GrowwDataClient::parse_candles(body);
    ASSERT_TRUE(bars.is_err());
    EXPECT_NE(bars.error().message.find("exponent"), std::string::npos);
}

TEST(GrowwCandleParseTest,
     HandlesAnEmptyCandleList)
{
    const char* body = R"({"status": "SUCCESS", "payload": { "candles": [] }})";
    auto        bars = GrowwDataClient::parse_candles(body);
    ASSERT_TRUE(bars.is_ok());
    EXPECT_TRUE(bars.value().empty());
}

TEST(GrowwCandleParseTest,
     RejectsACandleWithTooFewFields)
{
    const char* too_few =
        R"({"status":"SUCCESS","payload":{"candles":[[1633072800, 150.1, 155.0]]}})";
    auto bars = GrowwDataClient::parse_candles(too_few);
    ASSERT_TRUE(bars.is_err());
    EXPECT_NE(bars.error().message.find("fields"), std::string::npos);
}

// Extra trailing elements are tolerated rather than rejected, because the live API really
// does send seven: [timestamp, o, h, l, c, volume, null]. Only the first six are read.
TEST(GrowwCandleParseTest,
     ToleratesExtraTrailingCandleFields)
{
    const char* seven =
        R"({"status":"SUCCESS","payload":{"candles":[[1633072800,150.1,155.0,145.0,152.4,10000,null]]}})";
    auto bars = GrowwDataClient::parse_candles(seven);
    ASSERT_TRUE(bars.is_ok()) << bars.error().describe();
    ASSERT_EQ(bars.value().size(), 1u);
    EXPECT_EQ(bars.value()[0].close.to_string(), "152.40");
    EXPECT_EQ(bars.value()[0].volume, 10000);
}

// If Groww renames the field, the error must say so plainly rather than be worked around.
TEST(GrowwCandleParseTest,
     ReportsAMissingCandlesFieldClearly)
{
    const char* body = R"({"status": "SUCCESS", "payload": { "data": [] }})";
    auto        bars = GrowwDataClient::parse_candles(body);
    ASSERT_TRUE(bars.is_err());
    EXPECT_EQ(bars.error().code, ErrorCode::PARSE);
    EXPECT_NE(bars.error().message.find("payload.candles"), std::string::npos);
}

TEST(GrowwCandleParseTest,
     RejectsANonSuccessEnvelope)
{
    const char* body = R"({"status": "FAILURE", "payload": {}})";
    auto        bars = GrowwDataClient::parse_candles(body);
    ASSERT_TRUE(bars.is_err());
    EXPECT_NE(bars.error().message.find("FAILURE"), std::string::npos);
}

TEST(GrowwCandleParseTest,
     RejectsMalformedJson)
{
    EXPECT_TRUE(GrowwDataClient::parse_candles("not json").is_err());
    EXPECT_TRUE(GrowwDataClient::parse_candles("").is_err());
}

TEST(GrowwCandleParseTest,
     RejectsAFractionalVolumeOrTimestamp)
{
    const char* body =
        R"({"status":"SUCCESS","payload":{"candles":[[1633072800,1.0,2.0,3.0,4.0,1.5]]}})";
    auto bars = GrowwDataClient::parse_candles(body);
    ASSERT_TRUE(bars.is_err());
    EXPECT_NE(bars.error().message.find("volume"), std::string::npos);
}

// --- exact-text candle parsing, for backtest export ---------------------------

TEST(GrowwExactCandleParseTest,
     KeepsEachPriceAsTheTextSent)
{
    auto bars = GrowwDataClient::parse_candles_exact(kCandleFixture);
    ASSERT_TRUE(bars.is_ok()) << bars.error().describe();
    ASSERT_EQ(bars.value().size(), 2u);

    const DecimalBar& first = bars.value()[0];
    EXPECT_EQ(first.date.to_string(), "2021-10-01");
    EXPECT_EQ(first.open, "150.1");
    EXPECT_EQ(first.high, "155.0");
    EXPECT_EQ(first.low, "145.0");
    EXPECT_EQ(first.close, "152.4");
    EXPECT_EQ(first.volume, 10000);
    EXPECT_EQ(bars.value()[1].high, "158.25");
}

// Split- and bonus-adjusted history is finer than a paisa. The export keeps it exactly; the
// parse the bot decides on still refuses it, so the bot's guarantee is unchanged.
TEST(GrowwExactCandleParseTest,
     KeepsAdjustedSubPaisaPricesThatTheStrictParseRefuses)
{
    const char* body = R"({
      "status": "SUCCESS",
      "payload": { "candles": [["2024-10-15T00:00:00", 205.5, 206.125, 204.075, 205.8375, 91000, null]] }
    })";

    auto exact = GrowwDataClient::parse_candles_exact(body);
    ASSERT_TRUE(exact.is_ok()) << exact.error().describe();
    EXPECT_EQ(exact.value()[0].low, "204.075");
    EXPECT_EQ(exact.value()[0].close, "205.8375");

    auto strict = GrowwDataClient::parse_candles(body);
    ASSERT_TRUE(strict.is_err());
    EXPECT_EQ(strict.error().code, ErrorCode::PARSE);
}

TEST(GrowwExactCandleParseTest,
     RefusesAnythingThatIsNotAPlainDecimal)
{
    for (const char* price : {"1.501e2", "-5.0", "null", "\"150.1\""})
    {
        const std::string body =
            std::string(R"({"status":"SUCCESS","payload":{"candles":[[1633072800,)") +
            price +
            R"(,155.0,145.0,152.4,10]]}})";
        auto bars = GrowwDataClient::parse_candles_exact(body);
        EXPECT_TRUE(bars.is_err()) << price;
    }
}

TEST(GrowwExactCandleParseTest,
     SharesTheStrictParsesChecksOnEverythingButPrices)
{
    EXPECT_TRUE(GrowwDataClient::parse_candles_exact("not json").is_err());
    EXPECT_TRUE(
        GrowwDataClient::parse_candles_exact(R"({"status": "FAILURE", "payload": {}})").is_err());
    EXPECT_TRUE(GrowwDataClient::parse_candles_exact(
                    R"({"status":"SUCCESS","payload":{"candles":[[1633072800, 150.1, 155.0]]}})")
                    .is_err());
    EXPECT_TRUE(
        GrowwDataClient::parse_candles_exact(
            R"({"status":"SUCCESS","payload":{"candles":[[1633072800,1.0,2.0,3.0,4.0,1.5]]}})")
            .is_err());
}

// --- intraday candles ----------------------------------------------------------

// The live API now sends epoch seconds (checked 2026-09-29). An intraday bar must keep its
// time of day, not just its date.
TEST(GrowwIntradayCandleTest,
     EpochTimestampsGiveTheCandlesExactStart)
{
    const char* body =
        R"({"status":"SUCCESS","payload":{"candles":[[1790567100,164.02,164.39,163.51,163.75,469748]]}})";
    auto bars = GrowwDataClient::parse_candles_exact(body);
    ASSERT_TRUE(bars.is_ok()) << bars.error().describe();
    EXPECT_EQ(bars.value()[0].start, instant_of_ist(IstDate{2026, 9, 28}, IstTimeOfDay{9, 15, 0}));
    EXPECT_EQ(bars.value()[0].date.to_string(), "2026-09-28");
}

TEST(GrowwIntradayCandleTest,
     IsoTimestampsGiveTheCandlesExactStart)
{
    const char* body =
        R"({"status":"SUCCESS","payload":{"candles":[["2026-09-25T15:25:00",164.0,164.1,163.9,164.02,106412,null]]}})";
    auto bars = GrowwDataClient::parse_candles_exact(body);
    ASSERT_TRUE(bars.is_ok()) << bars.error().describe();
    EXPECT_EQ(bars.value()[0].start, instant_of_ist(IstDate{2026, 9, 25}, IstTimeOfDay{15, 25, 0}));
}

TEST(GrowwIntradayCandleTest,
     RejectsATimestampThatIsNotADateTime)
{
    const char* body =
        R"({"status":"SUCCESS","payload":{"candles":[["2026-09-25X15:25:00",1,1,1,1,1]]}})";
    EXPECT_TRUE(GrowwDataClient::parse_candles_exact(body).is_err());
}

TEST(GrowwIntradayCandleTest,
     BuildsAnIntradayUrlFromInstants)
{
    GrowwDataClient   client(fake(), "token");
    const Instant     start = instant_of_ist(IstDate{2026, 9, 28}, IstTimeOfDay{9, 15, 0});
    const Instant     end   = instant_of_ist(IstDate{2026, 9, 28}, IstTimeOfDay{9, 31, 0});
    const std::string url   = client.build_candles_url("WIPRO", start, end, 5);
    EXPECT_NE(url.find("start_time=1790567100"), std::string::npos) << url;
    EXPECT_NE(url.find("end_time=1790568060"), std::string::npos) << url;
    EXPECT_NE(url.find("interval_in_minutes=5"), std::string::npos) << url;
}

TEST(GrowwIntradayCandleTest,
     RefusesAnUndocumentedIntervalWithoutCalling)
{
    auto            http = fake();
    GrowwDataClient client(http, "token");
    const Instant   now  = instant_of_ist(IstDate{2026, 9, 28}, IstTimeOfDay{10, 0, 0});
    auto            bars = client.get_candles_exact("WIPRO", now - std::chrono::hours{1}, now, 7);
    ASSERT_TRUE(bars.is_err());
    EXPECT_EQ(http->calls(), 0);
}

// --- quote parsing -----------------------------------------------------------

TEST(GrowwQuoteParseTest,
     ParsesPriceAndTimestamp)
{
    auto ltp = GrowwDataClient::parse_quote(kQuoteFixture, "RELIANCE");
    ASSERT_TRUE(ltp.is_ok()) << ltp.error().describe();
    EXPECT_EQ(ltp.value().trading_symbol, "RELIANCE");
    EXPECT_EQ(ltp.value().price.to_string(), "149.50");
    // last_trade_time is epoch MILLISECONDS: 1633072800000 ms = 1633072800 s = 2021-10-01
    // 12:50 IST. Reading it as seconds instead would land in 1970, so this pins the unit.
    EXPECT_EQ(format_ist(ltp.value().as_of), "2021-10-01 12:50:00 IST");
}

// Without a timestamp the age of the price is unknown, and constraint 7 forbids acting on
// data of unknown age. This is why /live-data/ltp is unusable and /live-data/quote is used.
TEST(GrowwQuoteParseTest,
     RefusesAQuoteWithNoTimestamp)
{
    const char* body = R"({"status":"SUCCESS","payload":{"last_price":149.5}})";
    auto        ltp  = GrowwDataClient::parse_quote(body, "RELIANCE");
    ASSERT_TRUE(ltp.is_err());
    EXPECT_EQ(ltp.error().code, ErrorCode::PARSE);
    EXPECT_NE(ltp.error().message.find("last_trade_time"), std::string::npos);
}

TEST(GrowwQuoteParseTest,
     RefusesAMissingOrNonsensePrice)
{
    const char* no_price = R"({"status":"SUCCESS","payload":{"last_trade_time":1633072800000}})";
    EXPECT_TRUE(GrowwDataClient::parse_quote(no_price, "X").is_err());

    const char* zero_price =
        R"({"status":"SUCCESS","payload":{"last_trade_time":1633072800000,"last_price":0}})";
    auto zero = GrowwDataClient::parse_quote(zero_price, "X");
    ASSERT_TRUE(zero.is_err());
    EXPECT_NE(zero.error().message.find("traded price"), std::string::npos);
}

TEST(GrowwQuoteParseTest,
     ParsesTheQuotePriceExactly)
{
    const char* body =
        R"({"status":"SUCCESS","payload":{"last_trade_time":1633072800000,"last_price":2334.2}})";
    auto ltp = GrowwDataClient::parse_quote(body, "RELIANCE");
    ASSERT_TRUE(ltp.is_ok());
    EXPECT_EQ(ltp.value().price.raw(), 233420);
}

// --- URL construction --------------------------------------------------------

TEST(GrowwUrlTest,
     BuildsTheCandleRangeUrlFromTheEndpointsHeader)
{
    GrowwDataClient   client(fake(), "token");
    const std::string url =
        client.build_candles_url("RELIANCE", IstDate{2026, 9, 1}, IstDate{2026, 9, 28});

    EXPECT_NE(url.find("https://api.groww.in/v1/historical/candle/range"), std::string::npos);
    EXPECT_NE(url.find("exchange=NSE"), std::string::npos);
    EXPECT_NE(url.find("segment=CASH"), std::string::npos);
    EXPECT_NE(url.find("trading_symbol=RELIANCE"), std::string::npos);
    EXPECT_NE(url.find("interval_in_minutes=1440"), std::string::npos);

    // Epoch seconds rather than the documented string form, because the docs do not state
    // which timezone that string is read in. 2026-09-01 00:00:00 IST is 1788201000, and
    // 2026-09-28 23:59:59 IST is 1790620199.
    EXPECT_NE(url.find("start_time=1788201000"), std::string::npos);
    EXPECT_NE(url.find("end_time=1790620199"), std::string::npos);
}

TEST(GrowwUrlTest,
     BuildsTheQuoteUrlNotTheLtpUrl)
{
    GrowwDataClient   client(fake(), "token");
    const std::string url = client.build_quote_url("RELIANCE");
    EXPECT_NE(url.find("/live-data/quote"), std::string::npos);
    EXPECT_EQ(url.find("/live-data/ltp"), std::string::npos);
    EXPECT_NE(url.find("trading_symbol=RELIANCE"), std::string::npos);
}

// A symbol containing '&' must not be able to break out of its query parameter.
TEST(GrowwUrlTest,
     PercentEncodesSymbols)
{
    GrowwDataClient   client(fake(), "token");
    const std::string url = client.build_quote_url("M&M");
    EXPECT_NE(url.find("trading_symbol=M%26M"), std::string::npos);
    EXPECT_EQ(url.find("trading_symbol=M&M"), std::string::npos);
}

// --- request wiring ----------------------------------------------------------

TEST(GrowwRequestTest,
     SendsTheDocumentedHeaders)
{
    auto http = fake();
    http->reply_with(200, kQuoteFixture);
    GrowwDataClient client(http, "SECRET-TOKEN-VALUE");

    ASSERT_TRUE(client.get_ltp("RELIANCE").is_ok());

    bool saw_auth = false, saw_version = false, saw_accept = false;
    for (const HttpHeader& header : http->last_request().headers)
    {
        if (header.name == "Authorization")
        {
            saw_auth = true;
            EXPECT_EQ(header.value, "Bearer SECRET-TOKEN-VALUE");
        }
        if (header.name == "X-API-VERSION")
        {
            saw_version = true;
            EXPECT_EQ(header.value, "1.0");
        }
        if (header.name == "Accept")
        {
            saw_accept = true;
            EXPECT_EQ(header.value, "application/json");
        }
    }
    EXPECT_TRUE(saw_auth);
    EXPECT_TRUE(saw_version);
    EXPECT_TRUE(saw_accept);
}

TEST(GrowwRequestTest,
     RefusesToCallWithoutAToken)
{
    auto            http = fake();
    GrowwDataClient client(http, "");
    auto            result = client.get_ltp("RELIANCE");
    ASSERT_TRUE(result.is_err());
    EXPECT_EQ(result.error().code, ErrorCode::TOKEN_MISSING);
    EXPECT_EQ(http->calls(), 0);  // and made no request at all
}

TEST(GrowwRequestTest,
     MapsAuthFailuresOntoAuthRejected)
{
    for (long status : {401L, 403L})
    {
        auto http = fake();
        http->reply_with(status, R"({"status":"FAILURE"})");
        GrowwDataClient client(http, "expired");
        auto            result = client.get_ltp("RELIANCE");
        ASSERT_TRUE(result.is_err()) << status;
        EXPECT_EQ(result.error().code, ErrorCode::AUTH_REJECTED);
    }
}

TEST(GrowwRequestTest,
     MapsRateLimitingAndOtherStatuses)
{
    auto rate_limited = fake();
    rate_limited->reply_with(429, "{}");
    EXPECT_EQ(GrowwDataClient(rate_limited, "t").get_ltp("X").error().code,
              ErrorCode::RATE_LIMITED);

    auto server_error = fake();
    server_error->reply_with(500, "{}");
    EXPECT_EQ(GrowwDataClient(server_error, "t").get_ltp("X").error().code, ErrorCode::HTTP_STATUS);
}

// A timeout must surface as a timeout, because is_outcome_unknown() treats it as "we do not
// know what happened" rather than "nothing happened".
TEST(GrowwRequestTest,
     PropagatesTransportFailures)
{
    auto http = fake();
    http->fail_with(ErrorCode::TIMEOUT, "simulated timeout");
    auto result = GrowwDataClient(http, "t").get_ltp("X");
    ASSERT_TRUE(result.is_err());
    EXPECT_EQ(result.error().code, ErrorCode::TIMEOUT);
    EXPECT_TRUE(is_outcome_unknown(result.error().code));
}

TEST(GrowwRequestTest,
     FetchesBarsEndToEndThroughTheFakeTransport)
{
    auto http = fake();
    http->reply_with(200, kCandleFixture);
    GrowwDataClient client(http, "token");

    auto bars = client.get_daily_bars("RELIANCE", IstDate{2021, 10, 1}, IstDate{2021, 10, 2});
    ASSERT_TRUE(bars.is_ok()) << bars.error().describe();
    EXPECT_EQ(bars.value().size(), 2u);
    EXPECT_EQ(http->calls(), 1);
}

// --- the endpoints header ----------------------------------------------------

// Every path and wire value is pinned here, so an accidental edit to GrowwEndpoints.h shows
// up as a test failure rather than as a wrong request at runtime.
TEST(GrowwEndpointsTest,
     MatchesTheDocumentedValues)
{
    EXPECT_EQ(groww::kBaseUrl, "https://api.groww.in/v1");
    EXPECT_EQ(groww::kPathHistoricalCandleRange, "/historical/candle/range");
    EXPECT_EQ(groww::kPathLiveQuote, "/live-data/quote");
    EXPECT_EQ(groww::kPathOrderCreate, "/order/create");
    EXPECT_EQ(groww::kHeaderApiVersionValue, "1.0");
    EXPECT_EQ(groww::kHeaderAuthorizationPrefix, "Bearer ");
    EXPECT_EQ(groww::kExchangeNse, "NSE");
    EXPECT_EQ(groww::kSegmentCash, "CASH");
    EXPECT_EQ(groww::kProductCnc, "CNC");
    EXPECT_EQ(groww::kOrderTypeLimit, "LIMIT");
    EXPECT_EQ(groww::kValidityDay, "DAY");
    EXPECT_EQ(groww::kIntervalDailyMinutes, 1440);

    // Our self-imposed one-order-per-second ceiling must stay well under Groww's limit.
    EXPECT_LT(1, groww::kRateLimitOrdersPerSecond);
}

// --- against REAL captured responses -----------------------------------------
//
// These replay actual Groww responses recorded with a read-only token
// (tests/live/fixtures/real/). They matter more than the fixtures above, because in two
// places the live API does not match the published docs, and each of those mismatches would
// have been a live failure.

namespace
{
    std::string read_real_fixture(const std::string& name)
    {
        const std::string path =
            std::string(PROJECT_SOURCE_DIR) + "/tests/live/fixtures/real/" + name;
        std::ifstream file(path, std::ios::binary);
        EXPECT_TRUE(file.good()) << "missing fixture " << path;
        std::ostringstream buffer;
        buffer << file.rdbuf();
        return buffer.str();
    }
}  // namespace

// The docs say last_trade_time is epoch milliseconds and show 13 digits. The real API sends
// ten digits: epoch SECONDS. Read as milliseconds this is 1970-01-21, which would make the
// price look 56 years stale and the stale-LTP guard refuse to ever trade.
TEST(GrowwRealResponseTest,
     ReadsTheQuoteTimestampAsSecondsNotMilliseconds)
{
    auto ltp = GrowwDataClient::parse_quote(read_real_fixture("quote.json"), "RELIANCE");
    ASSERT_TRUE(ltp.is_ok()) << ltp.error().describe();
    EXPECT_EQ(ltp.value().price.to_string(), "1226.00");
    EXPECT_EQ(format_ist(ltp.value().as_of), "2026-09-25 15:59:50 IST");
}

// The documented form still works, so both are handled.
TEST(GrowwRealResponseTest,
     StillAcceptsTheDocumentedMillisecondTimestamp)
{
    const char* body =
        R"({"status":"SUCCESS","payload":{"last_trade_time":1790332190000,"last_price":1226.0}})";
    auto ltp = GrowwDataClient::parse_quote(body, "RELIANCE");
    ASSERT_TRUE(ltp.is_ok());
    EXPECT_EQ(format_ist(ltp.value().as_of), "2026-09-25 15:59:50 IST");
}

// The real candles have seven elements with a trailing null, and an ISO-8601 string
// timestamp rather than epoch seconds. The docs say six elements and epoch seconds.
TEST(GrowwRealResponseTest,
     ParsesRealCandlesWithIsoTimestampsAndASeventhField)
{
    auto bars = GrowwDataClient::parse_candles(read_real_fixture("candles_5minute.json"));
    ASSERT_TRUE(bars.is_ok()) << bars.error().describe();
    ASSERT_EQ(bars.value().size(), 74u);

    // First candle: ["2026-09-25T09:15:00", 163.16, 163.16, 161.76, 161.76, 744635, null]
    const Bar& first = bars.value().front();
    EXPECT_EQ(first.date.to_string(), "2026-09-25");
    EXPECT_EQ(first.open.to_string(), "163.16");
    EXPECT_EQ(first.high.to_string(), "163.16");
    EXPECT_EQ(first.low.to_string(), "161.76");
    EXPECT_EQ(first.close.to_string(), "161.76");
    EXPECT_EQ(first.volume, 744635);

    const Bar& last = bars.value().back();
    EXPECT_EQ(last.date.to_string(), "2026-09-25");
    EXPECT_EQ(last.close.to_string(), "164.02");
    EXPECT_EQ(last.volume, 106412);
}

// Every price in a whole real trading session must convert exactly. If any single one of
// them needed sub-paisa precision, or tripped the exponent guard, this fails.
TEST(GrowwRealResponseTest,
     ConvertsEveryPriceInARealSessionExactly)
{
    auto bars = GrowwDataClient::parse_candles(read_real_fixture("candles_5minute.json"));
    ASSERT_TRUE(bars.is_ok()) << bars.error().describe();
    for (const Bar& bar : bars.value())
    {
        EXPECT_TRUE(bar.open.is_positive()) << bar.date.to_string();
        EXPECT_TRUE(bar.close.is_positive());
        EXPECT_GE(bar.high.raw(), bar.low.raw()) << "high below low on " << bar.date.to_string();
        EXPECT_GE(bar.high.raw(), bar.close.raw());
        EXPECT_LE(bar.low.raw(), bar.close.raw());
    }
}

// On a real response the export parse and the decision parse must agree on every bar: the
// exported text is the same number the bot would have used, not an approximation of it.
TEST(GrowwRealResponseTest,
     TheExactParseAgreesWithTheStrictParseOnRealCandles)
{
    const std::string body   = read_real_fixture("candles_5minute.json");
    auto              strict = GrowwDataClient::parse_candles(body);
    auto              exact  = GrowwDataClient::parse_candles_exact(body);
    ASSERT_TRUE(strict.is_ok()) << strict.error().describe();
    ASSERT_TRUE(exact.is_ok()) << exact.error().describe();
    ASSERT_EQ(exact.value().size(), strict.value().size());

    for (std::size_t i = 0; i < strict.value().size(); ++i)
    {
        const Bar&        s = strict.value()[i];
        const DecimalBar& e = exact.value()[i];
        EXPECT_EQ(e.date, s.date);
        EXPECT_EQ(e.volume, s.volume);
        EXPECT_EQ(Paise::parse_rupees(e.open).value().raw(), s.open.raw()) << i;
        EXPECT_EQ(Paise::parse_rupees(e.high).value().raw(), s.high.raw()) << i;
        EXPECT_EQ(Paise::parse_rupees(e.low).value().raw(), s.low.raw()) << i;
        EXPECT_EQ(Paise::parse_rupees(e.close).value().raw(), s.close.raw()) << i;
    }
}

// The docs render quote's "ohlc" as a string; the real response has it as a nested object.
// We read neither, but the envelope check must not be confused by it.
TEST(GrowwRealResponseTest,
     IgnoresTheExtraQuoteFieldsIncludingNulls)
{
    // The real quote carries nulls (average_price, bid_price, market_cap) and a depth book.
    auto ltp = GrowwDataClient::parse_quote(read_real_fixture("quote.json"), "RELIANCE");
    EXPECT_TRUE(ltp.is_ok()) << ltp.error().describe();
}
