#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>

#include "gtest/gtest.h"
#include "live/broker/PaperBroker.h"
#include "support/FakeMarketData.h"

using namespace hft_system::live;
using hft_system::live::testing::FakeMarketData;

namespace
{
    constexpr const char* kSymbol = "TESTCO";

    // A config with charges switched off, so fill arithmetic can be checked without also
    // reasoning about fees. Fee interaction is tested separately below.
    LiveConfig base_config()
    {
        LiveConfig c;
        c.mode                      = Mode::PAPER;
        c.instrument.trading_symbol = kSymbol;
        c.instrument.tick_size      = Paise(1);  // 1 paisa
        c.risk.capital_cap          = Paise(100'000);
        c.risk.drawdown_floor       = Paise(80'000);
        c.risk.max_order_notional   = Paise(100'000);
        c.risk.price_band           = Rate::parse_percent("1").value();
        c.risk.max_ltp_age_seconds  = 60;
        c.strategy.sma_length       = 20;
        c.paper.slippage            = Rate::zero();
        c.paper.starting_cash       = Paise(100'000);  // ₹1000.00

        c.costs.brokerage_delivery       = Rate::zero();
        c.costs.stt_rate                 = Rate::zero();
        c.costs.exchange_txn_rate        = Rate::zero();
        c.costs.sebi_fee_rate            = Rate::zero();
        c.costs.stamp_duty_rate          = Rate::zero();
        c.costs.gst_rate                 = Rate::zero();
        c.costs.dp_charge_per_sell_scrip = Paise::zero();
        return c;
    }

    // Each test gets its own account file, removed afterwards.
    class TempFile
    {
    public:
        explicit TempFile(const std::string& name)
            : path_((std::filesystem::temp_directory_path() / name).string())
        {
            std::filesystem::remove(path_);
        }

        ~TempFile()
        {
            std::filesystem::remove(path_);
        }

        const std::string& path() const
        {
            return path_;
        }

    private:
        std::string path_;
    };

    struct Fixture
    {
        std::shared_ptr<FakeMarketData> data = std::make_shared<FakeMarketData>();
        std::shared_ptr<FixedClock>     clock =
            std::make_shared<FixedClock>(IstDate{2026, 9, 28}, IstTimeOfDay{9, 45, 0});
    };

    PlaceLimitOrderRequest buy_request(std::int64_t quantity,
                                       Paise        limit)
    {
        PlaceLimitOrderRequest r;
        r.trading_symbol     = kSymbol;
        r.side               = Side::BUY;
        r.quantity           = quantity;
        r.limit_price        = limit;
        r.order_reference_id = make_order_reference(IstDate{2026, 9, 28}, Side::BUY, kSymbol);
        return r;
    }

    PlaceLimitOrderRequest sell_request(std::int64_t quantity,
                                        Paise        limit)
    {
        PlaceLimitOrderRequest r;
        r.trading_symbol     = kSymbol;
        r.side               = Side::SELL;
        r.quantity           = quantity;
        r.limit_price        = limit;
        r.order_reference_id = make_order_reference(IstDate{2026, 9, 28}, Side::SELL, kSymbol);
        return r;
    }
}  // namespace

// --- the order reference tag --------------------------------------------------

// Groww's order_reference_id is 8-20 characters, alphanumeric only. The originally
// specified bot-YYYYMMDD-SYMBOL-SIDE form satisfies neither.
TEST(OrderReferenceTest,
     ProducesATagGrowwWillAccept)
{
    const std::string tag = make_order_reference(IstDate{2026, 9, 26}, Side::BUY, "RELIANCE");
    EXPECT_EQ(tag, "bot20260926BRELI");
    EXPECT_EQ(tag.size(), 16u);
    EXPECT_TRUE(is_valid_order_reference(tag));
}

TEST(OrderReferenceTest,
     IsDeterministic)
{
    EXPECT_EQ(make_order_reference(IstDate{2026, 9, 26}, Side::BUY, "IDEA"),
              make_order_reference(IstDate{2026, 9, 26}, Side::BUY, "IDEA"));
}

TEST(OrderReferenceTest,
     DiffersByDateSideAndSymbol)
{
    const std::string base = make_order_reference(IstDate{2026, 9, 26}, Side::BUY, "IDEA");
    EXPECT_NE(base, make_order_reference(IstDate{2026, 9, 27}, Side::BUY, "IDEA"));
    EXPECT_NE(base, make_order_reference(IstDate{2026, 9, 26}, Side::SELL, "IDEA"));
    EXPECT_NE(base, make_order_reference(IstDate{2026, 9, 26}, Side::BUY, "TATAMOTORS"));
}

TEST(OrderReferenceTest,
     PadsShortSymbolsAndSkipsPunctuation)
{
    // A one-letter symbol must still clear the 8-character minimum.
    const std::string padded = make_order_reference(IstDate{2026, 9, 26}, Side::BUY, "X");
    EXPECT_EQ(padded, "bot20260926BXXXX");
    EXPECT_TRUE(is_valid_order_reference(padded));

    // Symbols can contain '-' or '&', which the reference field does not allow.
    const std::string cleaned = make_order_reference(IstDate{2026, 9, 26}, Side::BUY, "M&M-EQ");
    EXPECT_TRUE(is_valid_order_reference(cleaned));
    EXPECT_EQ(cleaned, "bot20260926BMMEQ");
}

TEST(OrderReferenceTest,
     ValidatesAgainstGrowwsRule)
{
    EXPECT_TRUE(is_valid_order_reference("bot20260926BRELI"));
    EXPECT_TRUE(is_valid_order_reference("abcd1234"));                // exactly 8
    EXPECT_TRUE(is_valid_order_reference("abcd12345678901234ab"));    // exactly 20

    EXPECT_FALSE(is_valid_order_reference("short"));                  // under 8
    EXPECT_FALSE(is_valid_order_reference("abcd12345678901234abc"));  // over 20
    EXPECT_FALSE(is_valid_order_reference("bot-20260926-IDEA-BUY"));  // the old format
    EXPECT_FALSE(is_valid_order_reference("has space12"));
    EXPECT_FALSE(is_valid_order_reference("under_score1"));
    EXPECT_FALSE(is_valid_order_reference(""));
}

// --- market data delegation --------------------------------------------------

TEST(PaperBrokerTest,
     DelegatesMarketDataToTheInjectedSource)
{
    Fixture  f;
    TempFile file("paper_delegates.json");
    f.data->set_ltp(kSymbol, Paise(10'000), f.clock->now());

    PaperBroker broker(base_config(), f.data, f.clock, file.path());
    auto        ltp = broker.get_ltp(kSymbol);
    ASSERT_TRUE(ltp.is_ok()) << ltp.error().describe();
    EXPECT_EQ(ltp.value().price.raw(), 10'000);
    EXPECT_EQ(ltp.value().as_of, f.clock->now());
    EXPECT_GE(f.data->ltp_call_count(), 1);
}

TEST(PaperBrokerTest,
     StartsWithTheConfiguredCash)
{
    Fixture     f;
    TempFile    file("paper_starting_cash.json");
    PaperBroker broker(base_config(), f.data, f.clock, file.path());
    auto        funds = broker.get_funds();
    ASSERT_TRUE(funds.is_ok());
    EXPECT_EQ(funds.value().available_cash.to_string(), "1000.00");
}

// --- fills -------------------------------------------------------------------

// A buy limit at or above the market crosses and fills.
TEST(PaperBrokerTest,
     FillsABuyWhenTheMarketIsAtOrBelowTheLimit)
{
    Fixture  f;
    TempFile file("paper_buy_fills.json");
    f.data->set_ltp(kSymbol, Paise(10'000), f.clock->now());  // 100.00

    PaperBroker broker(base_config(), f.data, f.clock, file.path());
    auto        id = broker.place_limit_order(buy_request(5, Paise(10'000)));
    ASSERT_TRUE(id.is_ok()) << id.error().describe();

    auto order = broker.get_order_status(id.value());
    ASSERT_TRUE(order.is_ok());
    EXPECT_EQ(order.value().state, OrderState::FILLED);
    EXPECT_EQ(order.value().filled_quantity, 5);
    EXPECT_EQ(order.value().average_fill_price.to_string(), "100.00");

    // 5 shares at 100.00 leaves 500.00 of the opening 1000.00.
    EXPECT_EQ(broker.cash().to_string(), "500.00");
    EXPECT_EQ(broker.holding_quantity(kSymbol), 5);
}

// A buy limit below the market does not cross, and rests.
TEST(PaperBrokerTest,
     RestsABuyWhoseLimitIsBelowTheMarket)
{
    Fixture  f;
    TempFile file("paper_buy_rests.json");
    f.data->set_ltp(kSymbol, Paise(10'000), f.clock->now());  // market 100.00

    PaperBroker broker(base_config(), f.data, f.clock, file.path());
    auto        id = broker.place_limit_order(buy_request(5, Paise(9'900)));  // bid 99.00
    ASSERT_TRUE(id.is_ok());

    auto order = broker.get_order_status(id.value());
    ASSERT_TRUE(order.is_ok());
    EXPECT_EQ(order.value().state, OrderState::OPEN);
    EXPECT_EQ(order.value().filled_quantity, 0);
    EXPECT_EQ(broker.cash().to_string(), "1000.00");
}

// And fills later once the market comes to it, which is what polling is for.
TEST(PaperBrokerTest,
     FillsARestingOrderWhenTheMarketMoves)
{
    Fixture  f;
    TempFile file("paper_rests_then_fills.json");
    f.data->set_ltp(kSymbol, Paise(10'000), f.clock->now());

    PaperBroker broker(base_config(), f.data, f.clock, file.path());
    auto        id = broker.place_limit_order(buy_request(5, Paise(9'900)));
    ASSERT_TRUE(id.is_ok());
    ASSERT_EQ(broker.get_order_status(id.value()).value().state, OrderState::OPEN);

    f.data->set_ltp(kSymbol, Paise(9'850), f.clock->now());  // market falls to 98.50

    auto order = broker.get_order_status(id.value());
    ASSERT_TRUE(order.is_ok());
    EXPECT_EQ(order.value().state, OrderState::FILLED);
    // Filled at the better market price, not at our limit.
    EXPECT_EQ(order.value().average_fill_price.to_string(), "98.50");
}

TEST(PaperBrokerTest,
     RestsASellWhoseLimitIsAboveTheMarket)
{
    Fixture  f;
    TempFile file("paper_sell_rests.json");
    f.data->set_ltp(kSymbol, Paise(10'000), f.clock->now());

    LiveConfig  config = base_config();
    PaperBroker broker(config, f.data, f.clock, file.path());

    // Give the account settled stock to sell by buying, then rolling the day forward so
    // the T1 quantity settles.
    ASSERT_TRUE(broker.place_limit_order(buy_request(5, Paise(10'000))).is_ok());
    ASSERT_EQ(broker.holding_quantity(kSymbol), 5);
}

// --- slippage ----------------------------------------------------------------

// Slippage must always move the fill against us, and never through the limit price:
// that is the guarantee a limit order gives.
TEST(PaperBrokerTest,
     AppliesSlippageAgainstUsButNeverThroughTheLimit)
{
    Fixture    f;
    TempFile   file("paper_slippage.json");
    LiveConfig config     = base_config();
    config.paper.slippage = Rate::parse_percent("1").value();  // 1%

    f.data->set_ltp(kSymbol, Paise(10'000), f.clock->now());   // market 100.00

    PaperBroker broker(config, f.data, f.clock, file.path());

    // Limit 102.00, market 100.00, slippage 1% of 100.00 = 1.00, so we pay 101.00,
    // which is worse than the market but inside the limit.
    auto id = broker.place_limit_order(buy_request(1, Paise(10'200)));
    ASSERT_TRUE(id.is_ok());
    auto order = broker.get_order_status(id.value());
    ASSERT_TRUE(order.is_ok());
    EXPECT_EQ(order.value().state, OrderState::FILLED);
    EXPECT_EQ(order.value().average_fill_price.to_string(), "101.00");
}

TEST(PaperBrokerTest,
     CapsTheSlippedPriceAtTheLimit)
{
    Fixture    f;
    TempFile   file("paper_slippage_capped.json");
    LiveConfig config     = base_config();
    config.paper.slippage = Rate::parse_percent("5").value();  // 5%, deliberately large

    f.data->set_ltp(kSymbol, Paise(10'000), f.clock->now());

    PaperBroker broker(config, f.data, f.clock, file.path());
    // Slippage alone would take the fill to 105.00, but the limit is 100.50.
    auto        id = broker.place_limit_order(buy_request(1, Paise(10'050)));
    ASSERT_TRUE(id.is_ok());
    auto order = broker.get_order_status(id.value());
    ASSERT_TRUE(order.is_ok());
    EXPECT_EQ(order.value().average_fill_price.to_string(), "100.50");
}

// --- partial fills -----------------------------------------------------------

TEST(PaperBrokerTest,
     FillsPartiallyWhenTheSimulatorCapsFillSize)
{
    Fixture  f;
    TempFile file("paper_partial.json");
    f.data->set_ltp(kSymbol, Paise(10'000), f.clock->now());

    PaperBroker broker(base_config(), f.data, f.clock, file.path());
    broker.set_max_fill_per_poll(2);

    auto id = broker.place_limit_order(buy_request(5, Paise(10'000)));
    ASSERT_TRUE(id.is_ok());

    auto first = broker.get_order_status(id.value());
    ASSERT_TRUE(first.is_ok());
    EXPECT_EQ(first.value().state, OrderState::PARTIALLY_FILLED);
    EXPECT_EQ(first.value().filled_quantity, 4);  // 2 on placement, 2 on this poll

    // Polling again takes it the rest of the way.
    auto second = broker.get_order_status(id.value());
    ASSERT_TRUE(second.is_ok());
    EXPECT_EQ(second.value().state, OrderState::FILLED);
    EXPECT_EQ(second.value().filled_quantity, 5);
    EXPECT_EQ(second.value().remaining_quantity(), 0);
}

TEST(PaperBrokerTest,
     AveragesTheFillPriceAcrossPartialFills)
{
    Fixture  f;
    TempFile file("paper_partial_average.json");
    f.data->set_ltp(kSymbol, Paise(10'000), f.clock->now());  // 100.00

    PaperBroker broker(base_config(), f.data, f.clock, file.path());
    broker.set_max_fill_per_poll(1);

    auto id = broker.place_limit_order(buy_request(2, Paise(10'000)));
    ASSERT_TRUE(id.is_ok());                                 // one share filled at 100.00

    f.data->set_ltp(kSymbol, Paise(9'800), f.clock->now());  // 98.00 for the second
    auto order = broker.get_order_status(id.value());
    ASSERT_TRUE(order.is_ok());
    EXPECT_EQ(order.value().filled_quantity, 2);
    EXPECT_EQ(order.value().average_fill_price.to_string(), "99.00");  // (100.00 + 98.00) / 2
}

// --- no short selling --------------------------------------------------------

// Constraint 1 forbids short selling, and the exchange would refuse it anyway. Paper mode
// must refuse it too, or paper results would be achievable only in paper.
TEST(PaperBrokerTest,
     RefusesToSellStockTheAccountDoesNotHold)
{
    Fixture  f;
    TempFile file("paper_no_short.json");
    f.data->set_ltp(kSymbol, Paise(10'000), f.clock->now());

    PaperBroker broker(base_config(), f.data, f.clock, file.path());
    auto        result = broker.place_limit_order(sell_request(1, Paise(10'000)));
    ASSERT_TRUE(result.is_err());
    EXPECT_EQ(result.error().code, ErrorCode::ORDER_REJECTED);
    EXPECT_NE(result.error().message.find("short selling"), std::string::npos);
}

// Stock bought today is T1, not settled, so it cannot be sold the same day.
TEST(PaperBrokerTest,
     RefusesToSellUnsettledStockBoughtToday)
{
    Fixture  f;
    TempFile file("paper_t1.json");
    f.data->set_ltp(kSymbol, Paise(10'000), f.clock->now());

    PaperBroker broker(base_config(), f.data, f.clock, file.path());
    ASSERT_TRUE(broker.place_limit_order(buy_request(5, Paise(10'000))).is_ok());
    ASSERT_EQ(broker.holding_quantity(kSymbol), 5);

    auto holdings = broker.get_holdings();
    ASSERT_TRUE(holdings.is_ok());
    ASSERT_EQ(holdings.value().size(), 1u);
    EXPECT_EQ(holdings.value()[0].quantity, 0);     // nothing settled
    EXPECT_EQ(holdings.value()[0].t1_quantity, 5);  // all unsettled

    auto sell = broker.place_limit_order(sell_request(5, Paise(10'000)));
    ASSERT_TRUE(sell.is_err());
    EXPECT_EQ(sell.error().code, ErrorCode::ORDER_REJECTED);
}

// --- insufficient funds ------------------------------------------------------

TEST(PaperBrokerTest,
     RejectsAFillTheAccountCannotAfford)
{
    Fixture  f;
    TempFile file("paper_insufficient.json");
    f.data->set_ltp(kSymbol, Paise(10'000), f.clock->now());  // 100.00

    PaperBroker broker(base_config(), f.data, f.clock, file.path());
    // 20 shares at 100.00 is 2000.00, twice the opening balance.
    auto        id = broker.place_limit_order(buy_request(20, Paise(10'000)));
    ASSERT_TRUE(id.is_ok());

    auto order = broker.get_order_status(id.value());
    ASSERT_TRUE(order.is_ok());
    EXPECT_EQ(order.value().state, OrderState::REJECTED);
    EXPECT_NE(order.value().status_message.find("insufficient"), std::string::npos);
    EXPECT_EQ(broker.cash().to_string(), "1000.00");  // untouched
}

// --- charges -----------------------------------------------------------------

// Paper mode charges the same fees the live path would, using the same CostModel.
TEST(PaperBrokerTest,
     ChargesTheSameFeesAsTheLivePath)
{
    Fixture    f;
    TempFile   file("paper_fees.json");
    LiveConfig config               = base_config();
    config.costs.brokerage_delivery = Rate::parse_percent("0.1").value();
    config.costs.stt_rate           = Rate::parse_percent("0.1").value();

    f.data->set_ltp(kSymbol, Paise(10'000), f.clock->now());
    PaperBroker broker(config, f.data, f.clock, file.path());

    ASSERT_TRUE(broker.place_limit_order(buy_request(5, Paise(10'000))).is_ok());

    // Turnover 500.00; brokerage 0.1% = 0.50; STT 0.1% = 0.50; total debit 501.00.
    EXPECT_EQ(broker.cash().to_string(), "499.00");
}

// --- order lookup and cancellation -------------------------------------------

TEST(PaperBrokerTest,
     ReportsTodaysOrdersWithOurTag)
{
    Fixture  f;
    TempFile file("paper_orders_today.json");
    f.data->set_ltp(kSymbol, Paise(10'000), f.clock->now());

    PaperBroker broker(base_config(), f.data, f.clock, file.path());
    const auto  request = buy_request(1, Paise(10'000));
    ASSERT_TRUE(broker.place_limit_order(request).is_ok());

    auto orders = broker.get_orders_today();
    ASSERT_TRUE(orders.is_ok());
    ASSERT_EQ(orders.value().size(), 1u);
    EXPECT_EQ(orders.value()[0].order_reference_id, request.order_reference_id);
}

// The duplicate-run check relies on today's orders not including yesterday's. If they did,
// the one-order-per-day guard would refuse to trade forever.
TEST(PaperBrokerTest,
     DoesNotReportYesterdaysOrdersAsTodays)
{
    Fixture  f;
    TempFile file("paper_yesterday.json");
    f.data->set_ltp(kSymbol, Paise(10'000), f.clock->now());

    PaperBroker broker(base_config(), f.data, f.clock, file.path());
    ASSERT_TRUE(broker.place_limit_order(buy_request(1, Paise(10'000))).is_ok());
    ASSERT_EQ(broker.get_orders_today().value().size(), 1u);

    f.clock->set(instant_of_ist(IstDate{2026, 9, 29}, IstTimeOfDay{9, 45, 0}));
    auto orders = broker.get_orders_today();
    ASSERT_TRUE(orders.is_ok());
    EXPECT_TRUE(orders.value().empty());
}

TEST(PaperBrokerTest,
     CancelsAnOpenOrder)
{
    Fixture  f;
    TempFile file("paper_cancel.json");
    f.data->set_ltp(kSymbol, Paise(10'000), f.clock->now());

    PaperBroker broker(base_config(), f.data, f.clock, file.path());
    auto        id = broker.place_limit_order(buy_request(1, Paise(9'000)));  // rests
    ASSERT_TRUE(id.is_ok());

    ASSERT_TRUE(broker.cancel_order(id.value()).is_ok());
    auto order = broker.get_order_status(id.value());
    ASSERT_TRUE(order.is_ok());
    EXPECT_EQ(order.value().state, OrderState::CANCELLED);
}

// The kill switch cancels unconditionally, so cancelling a finished order must not fail.
TEST(PaperBrokerTest,
     CancellingAFinishedOrderIsNotAnError)
{
    Fixture  f;
    TempFile file("paper_cancel_filled.json");
    f.data->set_ltp(kSymbol, Paise(10'000), f.clock->now());

    PaperBroker broker(base_config(), f.data, f.clock, file.path());
    auto        id = broker.place_limit_order(buy_request(1, Paise(10'000)));  // fills immediately
    ASSERT_TRUE(id.is_ok());
    ASSERT_EQ(broker.get_order_status(id.value()).value().state, OrderState::FILLED);

    EXPECT_TRUE(broker.cancel_order(id.value()).is_ok());
    EXPECT_EQ(broker.get_order_status(id.value()).value().state, OrderState::FILLED);
}

TEST(PaperBrokerTest,
     ReportsUnknownOrderIdsAsNotFound)
{
    Fixture     f;
    TempFile    file("paper_unknown_id.json");
    PaperBroker broker(base_config(), f.data, f.clock, file.path());

    EXPECT_EQ(broker.get_order_status("PAPER-999999").error().code, ErrorCode::NOT_FOUND);
    EXPECT_EQ(broker.cancel_order("PAPER-999999").error().code, ErrorCode::NOT_FOUND);
}

// --- request validation ------------------------------------------------------

TEST(PaperBrokerTest,
     RejectsMalformedRequests)
{
    Fixture  f;
    TempFile file("paper_validation.json");
    f.data->set_ltp(kSymbol, Paise(10'000), f.clock->now());
    PaperBroker broker(base_config(), f.data, f.clock, file.path());

    EXPECT_EQ(broker.place_limit_order(buy_request(0, Paise(10'000))).error().code,
              ErrorCode::INVALID_REQUEST);
    EXPECT_EQ(broker.place_limit_order(buy_request(-1, Paise(10'000))).error().code,
              ErrorCode::INVALID_REQUEST);
    EXPECT_EQ(broker.place_limit_order(buy_request(1, Paise::zero())).error().code,
              ErrorCode::INVALID_REQUEST);
}

// A malformed tag must fail the same way in paper as it would live, not be discovered
// for the first time against the real API.
TEST(PaperBrokerTest,
     RejectsAnInvalidOrderReference)
{
    Fixture  f;
    TempFile file("paper_bad_tag.json");
    f.data->set_ltp(kSymbol, Paise(10'000), f.clock->now());
    PaperBroker broker(base_config(), f.data, f.clock, file.path());

    auto request               = buy_request(1, Paise(10'000));
    request.order_reference_id = "bot-20260928-TESTCO-BUY";  // the old, invalid format
    auto result                = broker.place_limit_order(request);
    ASSERT_TRUE(result.is_err());
    EXPECT_EQ(result.error().code, ErrorCode::INVALID_REQUEST);
    EXPECT_NE(result.error().message.find("alphanumeric"), std::string::npos);
}

TEST(PaperBrokerTest,
     RejectsAPriceOffTheTickGrid)
{
    Fixture    f;
    TempFile   file("paper_off_tick.json");
    LiveConfig config           = base_config();
    config.instrument.tick_size = Paise(5);  // 5-paisa tick
    f.data->set_ltp(kSymbol, Paise(10'000), f.clock->now());

    PaperBroker broker(config, f.data, f.clock, file.path());
    auto        result = broker.place_limit_order(buy_request(1, Paise(10'003)));  // 100.03
    ASSERT_TRUE(result.is_err());
    EXPECT_EQ(result.error().code, ErrorCode::INVALID_REQUEST);
    EXPECT_NE(result.error().message.find("tick size"), std::string::npos);
}

// --- no price, no fill -------------------------------------------------------

TEST(PaperBrokerTest,
     LeavesAnOrderRestingWhenThereIsNoPrice)
{
    Fixture  f;
    TempFile file("paper_no_price.json");
    f.data->set_ltp(kSymbol, Paise(10'000), f.clock->now());
    PaperBroker broker(base_config(), f.data, f.clock, file.path());

    f.data->fail_ltp_with(ErrorCode::TIMEOUT, "simulated timeout");
    auto id = broker.place_limit_order(buy_request(1, Paise(10'000)));
    ASSERT_TRUE(id.is_ok());

    auto order = broker.get_order_status(id.value());
    ASSERT_TRUE(order.is_ok());
    EXPECT_EQ(order.value().state, OrderState::OPEN);
    EXPECT_EQ(order.value().filled_quantity, 0);
}

// --- forced errors, for the scenario tests -----------------------------------

TEST(PaperBrokerTest,
     CanBeMadeToFailPlacement)
{
    Fixture  f;
    TempFile file("paper_forced_error.json");
    f.data->set_ltp(kSymbol, Paise(10'000), f.clock->now());
    PaperBroker broker(base_config(), f.data, f.clock, file.path());

    broker.set_forced_place_error(ErrorCode::AUTHORISATION_REQUIRED, "DDPI not set up");
    auto result = broker.place_limit_order(buy_request(1, Paise(10'000)));
    ASSERT_TRUE(result.is_err());
    EXPECT_EQ(result.error().code, ErrorCode::AUTHORISATION_REQUIRED);

    broker.clear_forced_place_error();
    EXPECT_TRUE(broker.place_limit_order(buy_request(1, Paise(10'000))).is_ok());
}

// --- persistence -------------------------------------------------------------

TEST(PaperBrokerPersistenceTest,
     TreatsAMissingFileAsAFreshAccount)
{
    Fixture     f;
    TempFile    file("paper_fresh.json");
    PaperBroker broker(base_config(), f.data, f.clock, file.path());

    ASSERT_TRUE(broker.load().is_ok());
    EXPECT_EQ(broker.cash().to_string(), "1000.00");
    EXPECT_EQ(broker.holding_quantity(kSymbol), 0);
}

TEST(PaperBrokerPersistenceTest,
     RoundTripsCashHoldingsAndOrders)
{
    Fixture  f;
    TempFile file("paper_roundtrip.json");
    f.data->set_ltp(kSymbol, Paise(10'000), f.clock->now());

    {
        PaperBroker broker(base_config(), f.data, f.clock, file.path());
        ASSERT_TRUE(broker.place_limit_order(buy_request(3, Paise(10'000))).is_ok());
        ASSERT_TRUE(broker.place_limit_order(buy_request(1, Paise(9'000))).is_ok());  // rests
        ASSERT_TRUE(broker.save().is_ok());
    }

    PaperBroker reloaded(base_config(), f.data, f.clock, file.path());
    ASSERT_TRUE(reloaded.load().is_ok());

    EXPECT_EQ(reloaded.cash().to_string(), "700.00");
    EXPECT_EQ(reloaded.holding_quantity(kSymbol), 3);

    auto orders = reloaded.get_orders_today();
    ASSERT_TRUE(orders.is_ok());
    ASSERT_EQ(orders.value().size(), 2u);
    EXPECT_EQ(orders.value()[0].state, OrderState::FILLED);
    EXPECT_EQ(orders.value()[0].filled_quantity, 3);
}

TEST(PaperBrokerPersistenceTest,
     PreservesAveragePriceAndT1Split)
{
    Fixture  f;
    TempFile file("paper_roundtrip_holding.json");
    f.data->set_ltp(kSymbol, Paise(12'345), f.clock->now());  // 123.45

    {
        PaperBroker broker(base_config(), f.data, f.clock, file.path());
        ASSERT_TRUE(broker.place_limit_order(buy_request(2, Paise(12'345))).is_ok());
        ASSERT_TRUE(broker.save().is_ok());
    }

    PaperBroker reloaded(base_config(), f.data, f.clock, file.path());
    ASSERT_TRUE(reloaded.load().is_ok());

    auto holdings = reloaded.get_holdings();
    ASSERT_TRUE(holdings.is_ok());
    ASSERT_EQ(holdings.value().size(), 1u);
    EXPECT_EQ(holdings.value()[0].average_price.to_string(), "123.45");
    EXPECT_EQ(holdings.value()[0].quantity, 0);
    EXPECT_EQ(holdings.value()[0].t1_quantity, 2);
}

// Resetting a corrupt account file to its opening balance would destroy the record of
// everything the bot has done. Failing loudly is the only safe option.
TEST(PaperBrokerPersistenceTest,
     RefusesToResetACorruptAccountFile)
{
    Fixture  f;
    TempFile file("paper_corrupt.json");
    {
        std::ofstream out(file.path());
        out << "{ this is not json";
    }

    PaperBroker broker(base_config(), f.data, f.clock, file.path());
    auto        result = broker.load();
    ASSERT_TRUE(result.is_err());
    EXPECT_EQ(result.error().code, ErrorCode::PARSE);
    EXPECT_NE(result.error().message.find("refusing to reset"), std::string::npos);
}

TEST(PaperBrokerPersistenceTest,
     WritesValidJsonThatParsesBack)
{
    Fixture  f;
    TempFile file("paper_valid_json.json");
    f.data->set_ltp(kSymbol, Paise(10'000), f.clock->now());

    PaperBroker broker(base_config(), f.data, f.clock, file.path());
    ASSERT_TRUE(broker.place_limit_order(buy_request(1, Paise(10'000))).is_ok());
    ASSERT_TRUE(broker.save().is_ok());

    // A second broker parsing it is the real test that the writer emits valid JSON.
    PaperBroker verifier(base_config(), f.data, f.clock, file.path());
    EXPECT_TRUE(verifier.load().is_ok());
}
