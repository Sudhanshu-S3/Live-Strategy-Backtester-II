#include <string>

#include "gtest/gtest.h"
#include "live/config/LiveConfig.h"

using namespace hft_system::live;

namespace
{
    // A known-good pair of documents. Individual tests copy these and corrupt one thing,
    // so that every failure test is provably caused by the one field it names.
    std::string good_live()
    {
        return R"({
          "mode": "paper",
          "instrument": { "trading_symbol": "IDEA", "tick_size": "0.01" },
          "risk": {
            "capital_cap": "1000.00",
            "drawdown_floor": "800.00",
            "max_order_notional": "1000.00",
            "price_band_percent": "1.0",
            "max_ltp_age_seconds": 60
          },
          "strategy": { "sma_length": 50 },
          "market_hours": { "open": "09:15", "close": "15:30" },
          "paths": {
            "state_dir": "state",
            "token_file": "state/token.json",
            "holiday_file": "config/holidays.txt",
            "database": "state/bot.sqlite3"
          },
          "execution": {
            "poll_interval_seconds": 5,
            "order_timeout_seconds": 120,
            "min_order_interval_ms": 1000
          },
          "paper": { "slippage_percent": "0.05", "starting_cash": "1000.00" },
          "live": { "enabled": false }
        })";
    }

    std::string good_costs()
    {
        return R"({
          "brokerage_delivery_percent": "0.1",
          "brokerage_max_per_order": "20.00",
          "stt_percent": "0.1",
          "exchange_txn_percent": "0.00297",
          "sebi_fee_percent": "0.0001",
          "stamp_duty_percent": "0.015",
          "gst_percent": "18",
          "dp_charge_per_sell_scrip": "13.50"
        })";
    }

    // Replaces the first occurrence of `from` with `to`, asserting it was there.
    std::string with(const std::string& text,
                     const std::string& from,
                     const std::string& to)
    {
        const auto pos = text.find(from);
        EXPECT_NE(pos, std::string::npos) << "test fixture no longer contains '" << from << "'";
        if (pos == std::string::npos)
        {
            return text;
        }
        std::string copy = text;
        copy.replace(pos, from.size(), to);
        return copy;
    }

    Result<LiveConfig> parse(const std::string& live,
                             const std::string& costs)
    {
        return LiveConfigParser::parse_text(live, costs);
    }

    Result<LiveConfig> parse_live(const std::string& live)
    {
        return LiveConfigParser::parse_text(live, good_costs());
    }
}  // namespace

// --- the happy path ----------------------------------------------------------

TEST(LiveConfigTest,
     ParsesAValidPairOfDocuments)
{
    auto result = parse(good_live(), good_costs());
    ASSERT_TRUE(result.is_ok()) << result.error().describe();
    const LiveConfig& c = result.value();

    EXPECT_EQ(c.mode, Mode::PAPER);
    EXPECT_EQ(c.instrument.trading_symbol, "IDEA");
    EXPECT_EQ(c.instrument.tick_size.raw(), 1);  // 0.01 rupees = 1 paisa

    EXPECT_EQ(c.risk.capital_cap.raw(), 100'000);
    EXPECT_EQ(c.risk.drawdown_floor.raw(), 80'000);
    EXPECT_EQ(c.risk.max_order_notional.raw(), 100'000);
    EXPECT_EQ(c.risk.price_band.ppb(), 10'000'000);  // 1.0%
    EXPECT_EQ(c.risk.max_ltp_age_seconds, 60);

    EXPECT_EQ(c.strategy.sma_length, 50);
    EXPECT_EQ(c.market_hours.open.to_string(), "09:15:00");
    EXPECT_EQ(c.market_hours.close.to_string(), "15:30:00");

    EXPECT_EQ(c.paths.state_dir, "state");
    EXPECT_EQ(c.paths.database, "state/bot.sqlite3");

    EXPECT_EQ(c.execution.poll_interval_seconds, 5);
    EXPECT_EQ(c.execution.order_timeout_seconds, 120);
    EXPECT_EQ(c.execution.min_order_interval_ms, 1000);

    EXPECT_EQ(c.paper.slippage.ppb(), 500'000);  // 0.05%
    EXPECT_EQ(c.paper.starting_cash.raw(), 100'000);

    EXPECT_FALSE(c.live.enabled);
}

TEST(LiveConfigTest,
     ParsesEveryMode)
{
    const std::pair<const char*, Mode> cases[] = {
        {"backtest", Mode::BACKTEST},
        {   "paper",    Mode::PAPER},
        { "dry_run",  Mode::DRY_RUN},
        {    "live",     Mode::LIVE},
    };
    for (const auto& [text, expected] : cases)
    {
        auto r = parse_live(
            with(good_live(), "\"mode\": \"paper\"", std::string("\"mode\": \"") + text + "\""));
        ASSERT_TRUE(r.is_ok()) << text << ": " << r.error().describe();
        EXPECT_EQ(r.value().mode, expected) << text;
    }
}

TEST(LiveConfigTest,
     RejectsAnUnknownMode)
{
    auto r = parse_live(with(good_live(), "\"mode\": \"paper\"", "\"mode\": \"intraday\""));
    ASSERT_TRUE(r.is_err());
    EXPECT_EQ(r.error().code, ErrorCode::PARSE);
    EXPECT_NE(r.error().message.find("intraday"), std::string::npos);
}

// --- the capital cap ---------------------------------------------------------

// Constraint: ₹1000 forever. A config asking for more is rejected, not clamped, so a
// typo meant to raise the limit cannot pass silently.
TEST(LiveConfigTest,
     RefusesACapitalCapAboveOneThousandRupees)
{
    auto r = parse_live(
        with(good_live(), "\"capital_cap\": \"1000.00\"", "\"capital_cap\": \"5000.00\""));
    ASSERT_TRUE(r.is_err());
    EXPECT_NE(r.error().message.find("hard-capped"), std::string::npos);
}

TEST(LiveConfigTest,
     AllowsALowerCapitalCap)
{
    // Lowering the cap means the drawdown floor and order notional have to come down
    // with it, since both are constrained relative to the cap.
    auto r = parse_live(
        with(with(with(good_live(), "\"capital_cap\": \"1000.00\"", "\"capital_cap\": \"500.00\""),
                  "\"max_order_notional\": \"1000.00\"",
                  "\"max_order_notional\": \"500.00\""),
             "\"drawdown_floor\": \"800.00\"",
             "\"drawdown_floor\": \"400.00\""));
    ASSERT_TRUE(r.is_ok()) << r.error().describe();
    EXPECT_EQ(r.value().risk.capital_cap.raw(), 50'000);
    EXPECT_EQ(r.value().risk.drawdown_floor.raw(), 40'000);
}

TEST(LiveConfigTest,
     RefusesAZeroOrNegativeCapitalCap)
{
    EXPECT_TRUE(
        parse_live(with(good_live(), "\"capital_cap\": \"1000.00\"", "\"capital_cap\": \"0\""))
            .is_err());
    EXPECT_TRUE(
        parse_live(with(good_live(), "\"capital_cap\": \"1000.00\"", "\"capital_cap\": \"-10.00\""))
            .is_err());
}

TEST(LiveConfigTest,
     RefusesADrawdownFloorAtOrAboveTheCap)
{
    auto r = parse_live(
        with(good_live(), "\"drawdown_floor\": \"800.00\"", "\"drawdown_floor\": \"1000.00\""));
    ASSERT_TRUE(r.is_err());
    EXPECT_NE(r.error().message.find("drawdown_floor"), std::string::npos);
}

TEST(LiveConfigTest,
     RefusesAnOrderNotionalAboveTheCap)
{
    auto r = parse_live(with(
        good_live(), "\"max_order_notional\": \"1000.00\"", "\"max_order_notional\": \"1000.01\""));
    ASSERT_TRUE(r.is_err());
}

// --- money and rates must be exact ------------------------------------------

// A bare JSON number would arrive as a double. Rule 10 forbids that, so it is an error
// with an explanatory message rather than a silent convenience.
TEST(LiveConfigTest,
     RefusesUnquotedMoney)
{
    auto r =
        parse_live(with(good_live(), "\"capital_cap\": \"1000.00\"", "\"capital_cap\": 1000.00"));
    ASSERT_TRUE(r.is_err());
    EXPECT_NE(r.error().message.find("quoted decimal string"), std::string::npos);
}

TEST(LiveConfigTest,
     RefusesUnquotedPercentages)
{
    auto r = parse_live(
        with(good_live(), "\"price_band_percent\": \"1.0\"", "\"price_band_percent\": 1.0"));
    ASSERT_TRUE(r.is_err());
    EXPECT_NE(r.error().message.find("quoted percentage string"), std::string::npos);
}

TEST(LiveConfigTest,
     RefusesMoneyFinerThanAPaisa)
{
    auto r = parse_live(
        with(good_live(), "\"capital_cap\": \"1000.00\"", "\"capital_cap\": \"999.999\""));
    ASSERT_TRUE(r.is_err());
}

TEST(LiveConfigTest,
     RefusesTickSizeOfZero)
{
    auto r = parse_live(with(good_live(), "\"tick_size\": \"0.01\"", "\"tick_size\": \"0\""));
    ASSERT_TRUE(r.is_err());
    EXPECT_NE(r.error().message.find("tick_size"), std::string::npos);
}

// --- missing and misspelled keys --------------------------------------------

TEST(LiveConfigTest,
     RefusesAMissingRequiredKey)
{
    auto r = parse_live(with(good_live(), "\"sma_length\": 50", "\"unrelated\": 50"));
    ASSERT_TRUE(r.is_err());
    EXPECT_EQ(r.error().code, ErrorCode::PARSE);
}

// A misspelled key is the failure mode that a permissive parser hides.
TEST(LiveConfigTest,
     RefusesAnUnrecognisedKey)
{
    auto r = parse_live(with(good_live(),
                             "\"max_ltp_age_seconds\": 60",
                             "\"max_ltp_age_seconds\": 60, \"max_ltp_age\": 30"));
    ASSERT_TRUE(r.is_err());
    EXPECT_NE(r.error().message.find("unrecognised"), std::string::npos);
    EXPECT_NE(r.error().message.find("max_ltp_age"), std::string::npos);
}

TEST(LiveConfigTest,
     RefusesAMissingSection)
{
    auto r = parse_live(with(good_live(), "\"strategy\": { \"sma_length\": 50 },", ""));
    ASSERT_TRUE(r.is_err());
}

// JSON has no comments, so keys beginning with _comment are documentation.
TEST(LiveConfigTest,
     AllowsCommentKeysAnywhere)
{
    auto r = parse(
        with(
            good_live(), "\"mode\": \"paper\"", "\"_comment\": \"top level\", \"mode\": \"paper\""),
        with(good_costs(),
             "\"gst_percent\": \"18\"",
             "\"_comment_gst\": \"18% on brokerage+exchange+SEBI\", \"gst_percent\": \"18\""));
    ASSERT_TRUE(r.is_ok()) << r.error().describe();
}

TEST(LiveConfigTest,
     RefusesMalformedJson)
{
    EXPECT_TRUE(parse_live("{ not json").is_err());
    EXPECT_TRUE(parse_live("[]").is_err());
    EXPECT_TRUE(parse("{}", good_costs()).is_err());
}

// --- times -------------------------------------------------------------------

TEST(LiveConfigTest,
     RefusesMarketHoursThatAreNotInOrder)
{
    auto r = parse_live(with(good_live(), "\"open\": \"09:15\"", "\"open\": \"16:00\""));
    ASSERT_TRUE(r.is_err());
    EXPECT_NE(r.error().message.find("before"), std::string::npos);
}

TEST(LiveConfigTest,
     RefusesAMalformedTime)
{
    EXPECT_TRUE(
        parse_live(with(good_live(), "\"open\": \"09:15\"", "\"open\": \"9:15\"")).is_err());
    EXPECT_TRUE(
        parse_live(with(good_live(), "\"open\": \"09:15\"", "\"open\": \"25:00\"")).is_err());
}

// --- execution and the rate limit -------------------------------------------

// Constraint 5: at most one order per second, client side.
TEST(LiveConfigTest,
     RefusesAnOrderIntervalFasterThanOnePerSecond)
{
    auto r = parse_live(
        with(good_live(), "\"min_order_interval_ms\": 1000", "\"min_order_interval_ms\": 200"));
    ASSERT_TRUE(r.is_err());
    EXPECT_NE(r.error().message.find("one order per second"), std::string::npos);
}

TEST(LiveConfigTest,
     AcceptsASlowerOrderInterval)
{
    auto r = parse_live(
        with(good_live(), "\"min_order_interval_ms\": 1000", "\"min_order_interval_ms\": 5000"));
    ASSERT_TRUE(r.is_ok()) << r.error().describe();
}

TEST(LiveConfigTest,
     RefusesATimeoutShorterThanThePollInterval)
{
    auto r = parse_live(
        with(good_live(), "\"order_timeout_seconds\": 120", "\"order_timeout_seconds\": 5"));
    ASSERT_TRUE(r.is_err());
    EXPECT_NE(r.error().message.find("poll_interval_seconds"), std::string::npos);
}

TEST(LiveConfigTest,
     RefusesNonPositiveDurations)
{
    EXPECT_TRUE(
        parse_live(
            with(good_live(), "\"poll_interval_seconds\": 5", "\"poll_interval_seconds\": 0"))
            .is_err());
    EXPECT_TRUE(
        parse_live(with(good_live(), "\"max_ltp_age_seconds\": 60", "\"max_ltp_age_seconds\": 0"))
            .is_err());
}

TEST(LiveConfigTest,
     RefusesAnSmaLengthBelowTwo)
{
    EXPECT_TRUE(parse_live(with(good_live(), "\"sma_length\": 50", "\"sma_length\": 1")).is_err());
    EXPECT_TRUE(parse_live(with(good_live(), "\"sma_length\": 50", "\"sma_length\": 0")).is_err());
}

// --- the live flag -----------------------------------------------------------

// Parsing live.enabled true is fine; it is only half of what placing an order needs.
// The --live CLI flag is the other half, checked at the point of placement.
TEST(LiveConfigTest,
     ParsesTheLiveEnabledFlag)
{
    auto r = parse_live(with(good_live(), "\"enabled\": false", "\"enabled\": true"));
    ASSERT_TRUE(r.is_ok()) << r.error().describe();
    EXPECT_TRUE(r.value().live.enabled);
}

// --- costs -------------------------------------------------------------------

TEST(CostConfigTest,
     ParsesEveryChargeExactly)
{
    auto r = parse(good_live(), good_costs());
    ASSERT_TRUE(r.is_ok()) << r.error().describe();
    const CostConfig& costs = r.value().costs;

    EXPECT_EQ(costs.brokerage_delivery.ppb(), 1'000'000);  // 0.1%
    EXPECT_EQ(costs.stt_rate.ppb(), 1'000'000);            // 0.1%
    EXPECT_EQ(costs.exchange_txn_rate.ppb(), 29'700);      // 0.00297%
    EXPECT_EQ(costs.sebi_fee_rate.ppb(), 1'000);           // 0.0001%
    EXPECT_EQ(costs.stamp_duty_rate.ppb(), 150'000);       // 0.015%
    EXPECT_EQ(costs.gst_rate.ppb(), 180'000'000);          // 18%
    EXPECT_EQ(costs.dp_charge_per_sell_scrip.raw(), 1350);

    ASSERT_TRUE(costs.brokerage_max_per_order.has_value());
    EXPECT_EQ(costs.brokerage_max_per_order->raw(), 2000);
}

TEST(CostConfigTest,
     TreatsTheBrokerageCapAsOptional)
{
    auto r = parse(good_live(), with(good_costs(), "\"brokerage_max_per_order\": \"20.00\",", ""));
    ASSERT_TRUE(r.is_ok()) << r.error().describe();
    EXPECT_FALSE(r.value().costs.brokerage_max_per_order.has_value());
}

TEST(CostConfigTest,
     AcceptsZeroBrokerage)
{
    auto r = parse(good_live(),
                   with(good_costs(),
                        "\"brokerage_delivery_percent\": \"0.1\"",
                        "\"brokerage_delivery_percent\": \"0\""));
    ASSERT_TRUE(r.is_ok()) << r.error().describe();
    EXPECT_TRUE(r.value().costs.brokerage_delivery.is_zero());
}

TEST(CostConfigTest,
     RefusesNegativeChargesAndMissingRates)
{
    EXPECT_TRUE(parse(good_live(),
                      with(good_costs(), "\"stt_percent\": \"0.1\"", "\"stt_percent\": \"-0.1\""))
                    .is_err());
    EXPECT_TRUE(parse(good_live(),
                      with(good_costs(),
                           "\"dp_charge_per_sell_scrip\": \"13.50\"",
                           "\"dp_charge_per_sell_scrip\": \"-1.00\""))
                    .is_err());
    EXPECT_TRUE(parse(good_live(), with(good_costs(), "\"gst_percent\": \"18\",", "")).is_err());
}

TEST(CostConfigTest,
     RefusesAnUnrecognisedCostKey)
{
    auto r = parse(good_live(),
                   with(good_costs(),
                        "\"gst_percent\": \"18\"",
                        "\"gst_percent\": \"18\", \"service_tax_percent\": \"5\""));
    ASSERT_TRUE(r.is_err());
    EXPECT_NE(r.error().message.find("service_tax_percent"), std::string::npos);
}

// --- the shipped config files parse ------------------------------------------

// Guards against the repo's own config/live.json and config/costs.json drifting out of
// step with the parser. PROJECT_SOURCE_DIR is defined by the top-level CMakeLists.
TEST(LiveConfigTest,
     TheShippedConfigFilesAreValid)
{
    const std::string root = std::string(PROJECT_SOURCE_DIR);
    auto r = LiveConfigParser::parse_files(root + "/config/live.json", root + "/config/costs.json");
    ASSERT_TRUE(r.is_ok()) << r.error().describe();

    // The shipped config must never ship with live trading switched on.
    EXPECT_FALSE(r.value().live.enabled);
    EXPECT_NE(r.value().mode, Mode::LIVE);
}
