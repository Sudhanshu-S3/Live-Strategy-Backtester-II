#include "live/risk/guards/Guards.h"

#include <filesystem>
#include <fstream>

#include "gtest/gtest.h"

using namespace hft_system::live;

namespace
{
    const IstDate kToday{2026, 9, 28};

    class TempStateDir
    {
    public:
        explicit TempStateDir(const std::string& name)
            : path_((std::filesystem::temp_directory_path() / ("guards_" + name)).string())
        {
            std::filesystem::remove_all(path_);
            std::filesystem::create_directories(path_);
        }

        ~TempStateDir()
        {
            std::filesystem::remove_all(path_);
        }

        std::string file(const std::string& name) const
        {
            return (std::filesystem::path(path_) / name).string();
        }

        void touch(const std::string& name) const
        {
            std::ofstream out(file(name));
            out << "x\n";
        }

    private:
        std::string path_;
    };

    LiveConfig config_for_guards()
    {
        LiveConfig c;
        c.instrument.trading_symbol      = "TESTCO";
        c.instrument.tick_size           = Paise(5);
        c.risk.capital_cap               = Paise(100'000);
        c.risk.drawdown_floor            = Paise(80'000);
        c.risk.max_order_notional        = Paise(100'000);
        c.risk.price_band                = Rate::parse_percent("2").value();
        c.risk.max_ltp_age_seconds       = 120;
        c.costs.brokerage_delivery       = Rate::zero();
        c.costs.stt_rate                 = Rate::zero();
        c.costs.exchange_txn_rate        = Rate::zero();
        c.costs.sebi_fee_rate            = Rate::zero();
        c.costs.stamp_duty_rate          = Rate::zero();
        c.costs.gst_rate                 = Rate::zero();
        c.costs.dp_charge_per_sell_scrip = Paise::zero();
        return c;
    }

    // A context in which every guard allows the order, so each test can break exactly one thing.
    struct Fixture
    {
        TempStateDir dir;
        LiveConfig   config = config_for_guards();
        CostModel    cost_model{config.costs};
        GuardContext context;

        explicit Fixture(const std::string& name) : dir(name)
        {
            context.config     = &config;
            context.cost_model = &cost_model;
            context.now        = instant_of_ist(kToday, IstTimeOfDay{12, 0, 0});
            context.today      = kToday;

            context.request.trading_symbol     = "TESTCO";
            context.request.side               = Side::BUY;
            context.request.quantity           = 5;
            context.request.limit_price        = Paise(10'000);  // 100.00, on the 5-paisa grid
            context.request.order_reference_id = make_order_reference(kToday, Side::BUY, "TESTCO");

            context.ltp.trading_symbol = "TESTCO";
            context.ltp.price          = Paise(10'000);
            context.ltp.as_of          = context.now;

            context.available_funds          = Paise(100'000);
            context.settled_holding_quantity = 0;
            context.total_holding_quantity   = 0;
            context.equity                   = Paise(100'000);
            context.kill_file                = dir.file("KILL");
            context.halt_file                = dir.file("HALT");
        }
    };
}  // namespace

// Every guard must allow the baseline, otherwise the negative tests below prove nothing.
TEST(GuardsTest,
     TheBaselineContextPassesEveryGuard)
{
    Fixture    f("baseline");
    GuardChain chain   = make_default_guard_chain();
    auto       outcome = chain.run(f.context);
    EXPECT_TRUE(outcome.allowed) << outcome.describe();
    EXPECT_EQ(outcome.verdicts.size(), 7u);
    for (const Verdict& verdict : outcome.verdicts)
    {
        EXPECT_FALSE(verdict.reason.empty()) << verdict.guard_name << " gave no reason";
    }
}

// --- KillSwitchGuard ---------------------------------------------------------

TEST(KillSwitchGuardTest,
     RejectsWhenTheFileExists)
{
    Fixture f("kill");
    EXPECT_TRUE(KillSwitchGuard().check(f.context).allowed());
    f.dir.touch("KILL");
    auto verdict = KillSwitchGuard().check(f.context);
    EXPECT_FALSE(verdict.allowed());
    EXPECT_NE(verdict.reason.find("kill switch"), std::string::npos);
}

TEST(KillSwitchGuardTest,
     RejectsWhenNoPathIsConfigured)
{
    Fixture f("kill_nopath");
    f.context.kill_file.clear();
    EXPECT_FALSE(KillSwitchGuard().check(f.context).allowed());
}

// --- DrawdownGuard -----------------------------------------------------------

TEST(DrawdownGuardTest,
     RejectsWhenHaltExistsOrEquityIsBelowTheFloor)
{
    Fixture f("drawdown");
    EXPECT_TRUE(DrawdownGuard().check(f.context).allowed());

    f.context.equity = Paise(79'999);  // floor is 80000
    auto below       = DrawdownGuard().check(f.context);
    EXPECT_FALSE(below.allowed());
    EXPECT_NE(below.reason.find("drawdown floor"), std::string::npos);

    f.context.equity = Paise(100'000);
    f.dir.touch("HALT");
    EXPECT_FALSE(DrawdownGuard().check(f.context).allowed());
}

TEST(DrawdownGuardTest,
     AllowsExactlyAtTheFloor)
{
    Fixture f("drawdown_edge");
    f.context.equity = f.config.risk.drawdown_floor;
    EXPECT_TRUE(DrawdownGuard().check(f.context).allowed())
        << "the floor is a breach only below it";
}

// --- SegmentGuard ------------------------------------------------------------

TEST(SegmentGuardTest,
     RejectsASymbolThatIsNotTheConfiguredInstrument)
{
    Fixture f("segment");
    EXPECT_TRUE(SegmentGuard().check(f.context).allowed());

    f.context.request.trading_symbol = "SOMETHINGELSE";
    EXPECT_FALSE(SegmentGuard().check(f.context).allowed());

    f.context.request.trading_symbol.clear();
    EXPECT_FALSE(SegmentGuard().check(f.context).allowed());
}

// --- PositionGuard -----------------------------------------------------------

TEST(PositionGuardTest,
     RefusesASecondPosition)
{
    Fixture f("position");
    EXPECT_TRUE(PositionGuard().check(f.context).allowed());

    f.context.total_holding_quantity = 5;
    auto verdict                     = PositionGuard().check(f.context);
    EXPECT_FALSE(verdict.allowed());
    EXPECT_NE(verdict.reason.find("one open position"), std::string::npos);
}

// Unsettled T1 stock cannot be delivered, so it does not count towards a sell.
TEST(PositionGuardTest,
     RefusesToSellUnsettledStock)
{
    Fixture f("position_sell");
    f.context.request.side             = Side::SELL;
    f.context.request.quantity         = 5;
    f.context.total_holding_quantity   = 5;
    f.context.settled_holding_quantity = 0;  // all T1

    auto verdict = PositionGuard().check(f.context);
    EXPECT_FALSE(verdict.allowed());
    EXPECT_NE(verdict.reason.find("settled"), std::string::npos);

    f.context.settled_holding_quantity = 5;
    EXPECT_TRUE(PositionGuard().check(f.context).allowed());
}

TEST(PositionGuardTest,
     RefusesToSellMoreThanIsHeld)
{
    Fixture f("position_oversell");
    f.context.request.side             = Side::SELL;
    f.context.request.quantity         = 10;
    f.context.settled_holding_quantity = 5;
    f.context.total_holding_quantity   = 5;
    EXPECT_FALSE(PositionGuard().check(f.context).allowed());
}

// --- OneOrderPerDayGuard -----------------------------------------------------

TEST(OneOrderPerDayGuardTest,
     RejectsWhenOurTagIsAlreadyAtTheBroker)
{
    Fixture f("one_order");
    EXPECT_TRUE(OneOrderPerDayGuard().check(f.context).allowed());

    BrokerOrder existing;
    existing.broker_order_id    = "PAPER-000001";
    existing.order_reference_id = f.context.request.order_reference_id;
    existing.state              = OrderState::FILLED;
    f.context.orders_today.push_back(existing);

    auto verdict = OneOrderPerDayGuard().check(f.context);
    EXPECT_FALSE(verdict.allowed());
    EXPECT_NE(verdict.reason.find(f.context.request.order_reference_id), std::string::npos);
}

// Any order today, even someone else's tag, uses up the day's single order.
TEST(OneOrderPerDayGuardTest,
     RejectsWhenAnyOrderExistsToday)
{
    Fixture     f("one_order_any");
    BrokerOrder other;
    other.broker_order_id    = "PAPER-000009";
    other.order_reference_id = "somethingelse123";
    f.context.orders_today.push_back(other);
    EXPECT_FALSE(OneOrderPerDayGuard().check(f.context).allowed());
}

TEST(OneOrderPerDayGuardTest,
     RejectsAnEmptyTag)
{
    Fixture f("one_order_notag");
    f.context.request.order_reference_id.clear();
    EXPECT_FALSE(OneOrderPerDayGuard().check(f.context).allowed());
}

// --- PriceSanityGuard --------------------------------------------------------

TEST(PriceSanityGuardTest,
     RejectsAStaleLivePrice)
{
    Fixture f("price_stale");
    EXPECT_TRUE(PriceSanityGuard().check(f.context).allowed());

    f.context.ltp.as_of = f.context.now - std::chrono::seconds{121};  // limit is 120
    auto verdict        = PriceSanityGuard().check(f.context);
    EXPECT_FALSE(verdict.allowed());
    EXPECT_NE(verdict.reason.find("old"), std::string::npos);
}

TEST(PriceSanityGuardTest,
     AllowsAPriceExactlyAtTheAgeLimit)
{
    Fixture f("price_age_edge");
    f.context.ltp.as_of = f.context.now - std::chrono::seconds{120};
    EXPECT_TRUE(PriceSanityGuard().check(f.context).allowed());
}

TEST(PriceSanityGuardTest,
     RejectsAPriceTimestampedInTheFuture)
{
    Fixture f("price_future");
    f.context.ltp.as_of = f.context.now + std::chrono::seconds{60};
    auto verdict        = PriceSanityGuard().check(f.context);
    EXPECT_FALSE(verdict.allowed());
    EXPECT_NE(verdict.reason.find("future"), std::string::npos);
}

TEST(PriceSanityGuardTest,
     RejectsALimitOutsideTheBand)
{
    Fixture f("price_band");
    // Band is 2% of 100.00 = 2.00, so 103.00 is outside it.
    f.context.request.limit_price = Paise(10'300);
    auto verdict                  = PriceSanityGuard().check(f.context);
    EXPECT_FALSE(verdict.allowed());
    EXPECT_NE(verdict.reason.find("band"), std::string::npos);

    // 101.95 is inside, and on the tick grid.
    f.context.request.limit_price = Paise(10'195);
    EXPECT_TRUE(PriceSanityGuard().check(f.context).allowed());
}

TEST(PriceSanityGuardTest,
     RejectsAPriceOffTheTickGrid)
{
    Fixture f("price_tick");
    f.context.request.limit_price = Paise(10'003);  // not a multiple of 5 paise
    auto verdict                  = PriceSanityGuard().check(f.context);
    EXPECT_FALSE(verdict.allowed());
    EXPECT_NE(verdict.reason.find("tick"), std::string::npos);
}

// The tick size comes from config or the instrument master, never a hardcoded guess.
TEST(PriceSanityGuardTest,
     RejectsAZeroTickSizeRatherThanAssumingOne)
{
    Fixture f("price_no_tick");
    f.config.instrument.tick_size = Paise::zero();
    EXPECT_FALSE(PriceSanityGuard().check(f.context).allowed());
}

TEST(PriceSanityGuardTest,
     RejectsWhenThereIsNoUsableLivePrice)
{
    Fixture f("price_none");
    f.context.ltp.price = Paise::zero();
    EXPECT_FALSE(PriceSanityGuard().check(f.context).allowed());
}

// --- CashGuard ---------------------------------------------------------------

TEST(CashGuardTest,
     AllowsAnAffordableBuy)
{
    Fixture f("cash");
    EXPECT_TRUE(CashGuard().check(f.context).allowed());
}

// Constraint 3: the binding limit is min(broker funds, capital cap).
TEST(CashGuardTest,
     RespectsWhicheverOfFundsAndCapIsSmaller)
{
    Fixture f("cash_min");
    f.context.request.quantity    = 9;
    f.context.request.limit_price = Paise(10'000);  // 900.00 turnover

    f.context.available_funds = Paise(100'000);
    f.config.risk.capital_cap = Paise(50'000);  // cap binds
    auto capped               = CashGuard().check(f.context);
    EXPECT_FALSE(capped.allowed());
    EXPECT_NE(capped.reason.find("capital cap"), std::string::npos);

    f.config.risk.capital_cap = Paise(100'000);
    f.context.available_funds = Paise(50'000);  // funds bind
    auto broke                = CashGuard().check(f.context);
    EXPECT_FALSE(broke.allowed());
    EXPECT_NE(broke.reason.find("broker funds"), std::string::npos);
}

// The fees are what tip an otherwise-affordable order over the line.
TEST(CashGuardTest,
     CountsFeesNotJustTurnover)
{
    Fixture f("cash_fees");
    f.context.request.quantity    = 10;
    f.context.request.limit_price = Paise(10'000);  // exactly 1000.00 turnover
    f.context.available_funds     = Paise(100'000);

    // With no charges it exactly fits.
    EXPECT_TRUE(CashGuard().check(f.context).allowed());

    // Add any charge at all and it no longer does.
    f.config.costs.stt_rate = Rate::parse_percent("0.1").value();
    CostModel with_fees(f.config.costs);
    f.context.cost_model = &with_fees;
    auto verdict         = CashGuard().check(f.context);
    EXPECT_FALSE(verdict.allowed());
    EXPECT_NE(verdict.reason.find("charges"), std::string::npos);
}

TEST(CashGuardTest,
     AllowsASellSinceItBringsMoneyIn)
{
    Fixture f("cash_sell");
    f.context.request.side    = Side::SELL;
    f.context.available_funds = Paise::zero();  // no cash at all
    EXPECT_TRUE(CashGuard().check(f.context).allowed());
}

TEST(CashGuardTest,
     RejectsTurnoverAboveThePerOrderNotionalLimit)
{
    Fixture f("cash_notional");
    f.config.risk.max_order_notional = Paise(10'000);  // 100.00
    f.context.request.quantity       = 5;              // 500.00 turnover
    auto verdict                     = CashGuard().check(f.context);
    EXPECT_FALSE(verdict.allowed());
    EXPECT_NE(verdict.reason.find("notional"), std::string::npos);
}

TEST(CashGuardTest,
     RejectsANonPositiveQuantity)
{
    Fixture f("cash_qty");
    f.context.request.quantity = 0;
    EXPECT_FALSE(CashGuard().check(f.context).allowed());
}

// --- the chain ---------------------------------------------------------------

TEST(GuardChainTest,
     FailsIfAnySingleGuardFails)
{
    Fixture    f("chain");
    GuardChain chain = make_default_guard_chain();
    ASSERT_TRUE(chain.run(f.context).allowed);

    f.dir.touch("KILL");
    auto outcome = chain.run(f.context);
    EXPECT_FALSE(outcome.allowed);
    EXPECT_EQ(outcome.rejections().size(), 1u);
    EXPECT_EQ(outcome.rejections()[0]->guard_name, std::string("KillSwitchGuard"));
}

TEST(GuardChainTest,
     CollectsAllRejectionsRatherThanStoppingAtTheFirst)
{
    Fixture f("chain_all");
    f.dir.touch("KILL");
    f.dir.touch("HALT");
    f.context.request.limit_price = Paise(10'003);  // off-tick too

    auto outcome = make_default_guard_chain().run(f.context);
    EXPECT_FALSE(outcome.allowed);
    EXPECT_GE(outcome.rejections().size(), 3u) << outcome.describe();
}

TEST(VerdictTest,
     DescribesItselfWithOutcomeNameAndReason)
{
    const Verdict allowed = Verdict::allow("SomeGuard", "all good");
    EXPECT_NE(allowed.describe().find("ALLOW"), std::string::npos);
    EXPECT_NE(allowed.describe().find("SomeGuard"), std::string::npos);
    EXPECT_NE(allowed.describe().find("all good"), std::string::npos);

    const Verdict rejected = Verdict::reject("SomeGuard", "nope");
    EXPECT_NE(rejected.describe().find("REJECT"), std::string::npos);
}

// A default-constructed Verdict must be a rejection: fail safe, not fail open.
TEST(VerdictTest,
     DefaultsToRejecting)
{
    Verdict verdict;
    EXPECT_FALSE(verdict.allowed());
}
