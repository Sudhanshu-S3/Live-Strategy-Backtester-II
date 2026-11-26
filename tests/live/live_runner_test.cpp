#include <filesystem>
#include <fstream>
#include <memory>
#include <string>

#include "gtest/gtest.h"
#include "live/app/LiveRunner.h"
#include "live/broker/PaperBroker.h"
#include "support/FakeMarketData.h"

using namespace hft_system::live;
using hft_system::live::testing::FakeMarketData;

namespace
{
    constexpr const char* kSymbol = "TESTCO";

    // A Monday inside market hours, so session checks pass by default.
    const IstDate      kToday{2026, 9, 28};
    const IstTimeOfDay kNoon{12, 0, 0};

    // Each test gets its own state directory, removed afterwards.
    class TempDir
    {
    public:
        explicit TempDir(const std::string& name)
            : path_((std::filesystem::temp_directory_path() / ("liverunner_" + name)).string())
        {
            std::filesystem::remove_all(path_);
            std::filesystem::create_directories(path_);
        }

        ~TempDir()
        {
            std::filesystem::remove_all(path_);
        }

        std::string file(const std::string& name) const
        {
            return (std::filesystem::path(path_) / name).string();
        }

        const std::string& path() const
        {
            return path_;
        }

        void write(const std::string& name,
                   const std::string& contents) const
        {
            std::ofstream out(file(name), std::ios::trunc);
            out << contents;
        }

    private:
        std::string path_;
    };

    LiveConfig make_config(const TempDir& dir)
    {
        LiveConfig c;
        c.mode                      = Mode::PAPER;
        c.instrument.trading_symbol = kSymbol;
        c.instrument.tick_size      = Paise(5);       // 5-paisa tick

        c.risk.capital_cap         = Paise(100'000);  // 1000.00
        c.risk.drawdown_floor      = Paise(80'000);   // 800.00
        c.risk.max_order_notional  = Paise(100'000);
        c.risk.price_band          = Rate::parse_percent("2").value();
        c.risk.max_ltp_age_seconds = 120;

        c.strategy.sma_length = 3;
        c.market_hours.open   = IstTimeOfDay{9, 15, 0};
        c.market_hours.close  = IstTimeOfDay{15, 30, 0};

        c.paths.state_dir    = dir.path();
        c.paths.token_file   = dir.file("token.json");
        c.paths.holiday_file = dir.file("holidays.txt");
        c.paths.database     = dir.file("bot.sqlite3");

        c.execution.poll_interval_seconds = 1;
        c.execution.order_timeout_seconds = 2;
        c.execution.min_order_interval_ms = 1000;

        c.paper.slippage      = Rate::zero();
        c.paper.starting_cash = Paise(100'000);

        c.costs.brokerage_delivery       = Rate::zero();
        c.costs.stt_rate                 = Rate::zero();
        c.costs.exchange_txn_rate        = Rate::zero();
        c.costs.sebi_fee_rate            = Rate::zero();
        c.costs.stamp_duty_rate          = Rate::zero();
        c.costs.gst_rate                 = Rate::zero();
        c.costs.dp_charge_per_sell_scrip = Paise::zero();
        return c;
    }

    // Closes that put the previous close above SMA(3): an entry signal.
    std::vector<Bar> rising_bars()
    {
        std::vector<Bar> bars;
        const int closes[] = {10'000, 10'000, 15'000};  // 100.00, 100.00, 150.00 -> SMA 116.67
        Instant   day      = instant_of_ist(IstDate{2026, 9, 23}, IstTimeOfDay{0, 0, 0});
        for (int close : closes)
        {
            Bar bar;
            bar.date = ist_date_of(day);
            bar.open = bar.high = bar.low = bar.close = Paise(close);
            bar.volume                                = 1000;
            bars.push_back(bar);
            day += std::chrono::hours{24};
        }
        return bars;
    }

    // Closes that put the previous close below SMA(3): a flat/exit signal.
    std::vector<Bar> falling_bars()
    {
        std::vector<Bar> bars = rising_bars();
        bars[0].close = bars[0].open = bars[0].high = bars[0].low = Paise(15'000);
        bars[2].close = bars[2].open = bars[2].high = bars[2].low = Paise(10'000);
        return bars;
    }

    struct Harness
    {
        TempDir                         dir;
        LiveConfig                      config;
        std::shared_ptr<FakeMarketData> data  = std::make_shared<FakeMarketData>();
        std::shared_ptr<FixedClock>     clock = std::make_shared<FixedClock>(kToday, kNoon);
        std::shared_ptr<PaperBroker>    broker;
        std::shared_ptr<StateStore>     store = std::make_shared<StateStore>();

        explicit Harness(const std::string& name)
            : dir(name)
            , config(make_config(dir))
        {
            // An empty but present holiday file: the file must exist, since a missing one means
            // "we do not know" rather than "no holidays".
            dir.write("holidays.txt", "# no holidays\n");

            data->set_bars(kSymbol, rising_bars());
            data->set_ltp(kSymbol, Paise(15'000), clock->now());  // live price 150.00

            broker = std::make_shared<PaperBroker>(config, data, clock, dir.file("paper.json"));
            EXPECT_TRUE(store->open(config.paths.database).is_ok());
        }

        LiveRunner runner()
        {
            return LiveRunner(config, broker, clock, store);
        }
    };
}  // namespace

// --- the bot knows its own state ---------------------------------------------

// The point of the runner: nobody tells it whether it is holding. It asks the broker.
TEST(LiveRunnerTest,
     PlacesAnEntryOrderWhenFlatAndTheTrendIsUp)
{
    Harness h("entry");
    auto    report = h.runner().run_once();

    EXPECT_EQ(report.outcome, RunReport::Outcome::ORDER_PLACED) << report.summary;
    EXPECT_EQ(report.decision.signal, TrendSignal::ENTER_LONG);
    EXPECT_FALSE(report.broker_order_id.empty());
    EXPECT_EQ(report.exit_code(), 0);

    // It sized the order itself, from the live price and the budget.
    auto orders = h.store->orders_on(kToday);
    ASSERT_TRUE(orders.is_ok());
    ASSERT_EQ(orders.value().size(), 1u);
    EXPECT_EQ(orders.value()[0].side, "BUY");
    EXPECT_GT(orders.value()[0].quantity, 0);
}

TEST(LiveRunnerTest,
     DoesNothingWhenFlatAndTheTrendIsDown)
{
    Harness h("no_action");
    h.data->set_bars(kSymbol, falling_bars());
    h.data->set_ltp(kSymbol, Paise(10'000), h.clock->now());

    auto report = h.runner().run_once();
    EXPECT_EQ(report.outcome, RunReport::Outcome::NO_ACTION) << report.summary;
    EXPECT_EQ(report.decision.signal, TrendSignal::STAY_FLAT);
    EXPECT_TRUE(report.broker_order_id.empty());
    EXPECT_EQ(report.exit_code(), 0);

    // A decision is still recorded. "Why did it do nothing on Tuesday" must be answerable.
    auto decisions = h.store->decisions_on(kToday);
    ASSERT_TRUE(decisions.is_ok());
    ASSERT_EQ(decisions.value().size(), 1u);
    EXPECT_EQ(decisions.value()[0].signal, "STAY_FLAT");
    EXPECT_FALSE(decisions.value()[0].order_intended);
    EXPECT_FALSE(decisions.value()[0].reason.empty());
}

// --- one order per day ------------------------------------------------------

// After buying, a second run in the same day does not want another order at all: the bot asks
// the broker, sees it is holding, and the trend filter says STAY_LONG. The duplicate is
// prevented one level above the guards, which is the better place for it.
TEST(LiveRunnerTest,
     ASecondRunAfterBuyingWantsNoFurtherOrder)
{
    Harness h("second_run");

    auto first = h.runner().run_once();
    ASSERT_EQ(first.outcome, RunReport::Outcome::ORDER_PLACED) << first.summary;

    auto second = h.runner().run_once();
    EXPECT_EQ(second.outcome, RunReport::Outcome::NO_ACTION) << second.summary;
    EXPECT_EQ(second.decision.signal, TrendSignal::STAY_LONG);
    EXPECT_TRUE(second.broker_order_id.empty());

    // Still exactly one order on record.
    auto orders = h.store->orders_on(kToday);
    ASSERT_TRUE(orders.is_ok());
    EXPECT_EQ(orders.value().size(), 1u);
}

// And when the bot IS still flat but an order already exists today — the first one rested
// unfilled — the one-order-per-day guard is what stops a second one.
TEST(LiveRunnerTest,
     RefusesASecondOrderWhenOneAlreadyExistsToday)
{
    Harness h("duplicate");

    // Seed a resting order carrying today's exact tag: limit well below the market, so it does
    // not fill and the account stays flat.
    PlaceLimitOrderRequest resting;
    resting.trading_symbol     = kSymbol;
    resting.side               = Side::BUY;
    resting.quantity           = 1;
    resting.limit_price        = Paise(10'000);  // market is 150.00
    resting.order_reference_id = make_order_reference(kToday, Side::BUY, kSymbol);
    ASSERT_TRUE(h.broker->place_limit_order(resting).is_ok());
    ASSERT_EQ(h.broker->holding_quantity(kSymbol), 0) << "the seeded order should have rested";

    auto report = h.runner().run_once();
    EXPECT_EQ(report.outcome, RunReport::Outcome::BLOCKED_BY_GUARD) << report.summary;
    EXPECT_NE(report.exit_code(), 0);
    EXPECT_TRUE(h.store->orders_on(kToday).value().empty()) << "nothing new should be recorded";

    bool named = false;
    for (const Verdict* rejection : report.guard_outcome.rejections())
    {
        if (rejection->guard_name == "OneOrderPerDayGuard")
        {
            named = true;
            EXPECT_NE(rejection->reason.find(resting.order_reference_id), std::string::npos);
        }
    }
    EXPECT_TRUE(named) << report.guard_outcome.describe();
}

// --- flags ------------------------------------------------------------------

TEST(LiveRunnerTest,
     StopsAndCancelsWhenTheKillSwitchIsPresent)
{
    Harness h("kill");

    // Leave a resting order for the kill switch to cancel: a limit below the market.
    PlaceLimitOrderRequest resting;
    resting.trading_symbol     = kSymbol;
    resting.side               = Side::BUY;
    resting.quantity           = 1;
    resting.limit_price        = Paise(10'000);  // market is 150.00, so this rests
    resting.order_reference_id = make_order_reference(kToday, Side::BUY, kSymbol);
    auto placed                = h.broker->place_limit_order(resting);
    ASSERT_TRUE(placed.is_ok());
    ASSERT_EQ(h.broker->get_order_status(placed.value()).value().state, OrderState::OPEN);

    h.dir.write("KILL", "stop\n");

    auto report = h.runner().run_once();
    EXPECT_EQ(report.outcome, RunReport::Outcome::HALTED) << report.summary;
    EXPECT_NE(report.exit_code(), 0);
    EXPECT_NE(report.summary.find("KILL"), std::string::npos);

    // And it cancelled our own open order.
    EXPECT_EQ(h.broker->get_order_status(placed.value()).value().state, OrderState::CANCELLED);
}

TEST(LiveRunnerTest,
     RefusesToTradeWhenHaltIsPresent)
{
    Harness h("halt");
    h.dir.write("HALT", "manual halt\n");

    auto report = h.runner().run_once();
    EXPECT_EQ(report.outcome, RunReport::Outcome::HALTED) << report.summary;
    EXPECT_NE(report.exit_code(), 0);
    EXPECT_NE(report.summary.find("HALT"), std::string::npos);
}

// A drawdown breach must CREATE the halt file, so that the refusal persists until a human
// looks at it.
TEST(LiveRunnerTest,
     CreatesTheHaltFileWhenEquityBreachesTheFloor)
{
    Harness h("drawdown");
    h.config.risk.drawdown_floor = Paise(200'000);  // floor above the starting equity
    h.broker = std::make_shared<PaperBroker>(h.config, h.data, h.clock, h.dir.file("paper.json"));

    LiveRunner runner(h.config, h.broker, h.clock, h.store);
    auto       report = runner.run_once();

    EXPECT_EQ(report.outcome, RunReport::Outcome::HALTED) << report.summary;
    EXPECT_NE(report.exit_code(), 0);
    EXPECT_TRUE(std::filesystem::exists(h.dir.file("HALT")))
        << "a drawdown breach must leave a HALT file behind";

    // And the next run refuses because of the file, not the equity.
    auto again = runner.run_once();
    EXPECT_EQ(again.outcome, RunReport::Outcome::HALTED);
}

// --- session checks ---------------------------------------------------------

TEST(LiveRunnerTest,
     DoesNotTradeAtTheWeekend)
{
    Harness h("weekend");
    h.clock->set(instant_of_ist(IstDate{2026, 9, 26}, kNoon));  // a Saturday

    auto report = h.runner().run_once();
    EXPECT_EQ(report.outcome, RunReport::Outcome::NOT_TRADING) << report.summary;
    EXPECT_EQ(report.exit_code(), 0);  // not an error, just not a trading day
}

TEST(LiveRunnerTest,
     DoesNotTradeOnAnExchangeHoliday)
{
    Harness h("holiday");
    h.dir.write("holidays.txt", "# exchange holidays\n2026-09-28  # the day under test\n");

    auto report = h.runner().run_once();
    EXPECT_EQ(report.outcome, RunReport::Outcome::NOT_TRADING) << report.summary;
    EXPECT_NE(report.detail.find("holiday"), std::string::npos);
}

// A missing holiday file must not be read as "there are no holidays".
TEST(LiveRunnerTest,
     RefusesToTradeWhenTheHolidayFileIsMissing)
{
    Harness h("no_holiday_file");
    std::filesystem::remove(h.dir.file("holidays.txt"));

    auto report = h.runner().run_once();
    EXPECT_EQ(report.outcome, RunReport::Outcome::NOT_TRADING) << report.summary;
}

TEST(LiveRunnerTest,
     DoesNotTradeOutsideMarketHours)
{
    for (IstTimeOfDay when : {
             IstTimeOfDay{ 8, 0, 0},
             IstTimeOfDay{16, 0, 0}
    })
    {
        Harness h("hours");
        h.clock->set(instant_of_ist(kToday, when));
        h.data->set_ltp(kSymbol, Paise(15'000), h.clock->now());

        auto report = h.runner().run_once();
        EXPECT_EQ(report.outcome, RunReport::Outcome::NOT_TRADING) << when.to_string();
    }
}

// --- live data as a safety input --------------------------------------------

// The signal comes from completed bars, but a stale live price still blocks the order: there
// is nothing trustworthy to price the limit against.
TEST(LiveRunnerTest,
     BlocksTheOrderWhenTheLivePriceIsStale)
{
    Harness h("stale");
    h.data->set_ltp(kSymbol,
                    Paise(15'000),
                    h.clock->now() - std::chrono::seconds{600});  // 10 minutes old, limit is 120s

    auto report = h.runner().run_once();
    EXPECT_EQ(report.outcome, RunReport::Outcome::BLOCKED_BY_GUARD) << report.summary;
    EXPECT_NE(report.exit_code(), 0);

    bool price_guard_rejected = false;
    for (const Verdict* rejection : report.guard_outcome.rejections())
    {
        if (rejection->guard_name == "PriceSanityGuard")
        {
            price_guard_rejected = true;
            EXPECT_NE(rejection->reason.find("old"), std::string::npos);
        }
    }
    EXPECT_TRUE(price_guard_rejected) << report.guard_outcome.describe();
}

TEST(LiveRunnerTest,
     FailsWhenThereIsNoLivePriceAtAll)
{
    Harness h("no_price");
    h.data->fail_ltp_with(ErrorCode::TIMEOUT, "simulated timeout");

    auto report = h.runner().run_once();
    EXPECT_EQ(report.outcome, RunReport::Outcome::FAILED) << report.summary;
    EXPECT_NE(report.exit_code(), 0);
}

// The limit price must be derived from the LIVE price, not from the signal bar's close.
TEST(LiveRunnerTest,
     PricesTheLimitFromTheLivePriceNotTheSignalBar)
{
    Harness h("limit_from_live");
    // Signal bar close is 150.00, but the live market is at 160.00.
    h.data->set_ltp(kSymbol, Paise(16'000), h.clock->now());

    auto report = h.runner().run_once();
    ASSERT_EQ(report.outcome, RunReport::Outcome::ORDER_PLACED) << report.summary;

    auto orders = h.store->orders_on(kToday);
    ASSERT_TRUE(orders.is_ok());
    ASSERT_EQ(orders.value().size(), 1u);
    const Paise limit = orders.value()[0].limit_price;

    // Near the live 160.00, not the bar's 150.00.
    EXPECT_GE(limit.raw(), 16'000);
    EXPECT_LE(limit.raw(), 16'100);
    EXPECT_TRUE(is_on_tick(limit, h.config.instrument.tick_size));
}

// --- sizing and the cap -----------------------------------------------------

// Constraint 3: never spend more than min(broker funds, capital cap), fees included.
TEST(LiveRunnerTest,
     SizesWithinTheCapitalCapIncludingFees)
{
    Harness h("sizing");
    h.config.costs.brokerage_delivery = Rate::parse_percent("0.1").value();
    h.config.costs.stt_rate           = Rate::parse_percent("0.1").value();
    h.config.risk.capital_cap         = Paise(50'000);  // 500.00
    h.config.risk.max_order_notional  = Paise(50'000);
    h.broker = std::make_shared<PaperBroker>(h.config, h.data, h.clock, h.dir.file("paper.json"));

    LiveRunner runner(h.config, h.broker, h.clock, h.store);
    auto       report = runner.run_once();
    ASSERT_EQ(report.outcome, RunReport::Outcome::ORDER_PLACED) << report.summary;

    auto orders = h.store->orders_on(kToday);
    ASSERT_TRUE(orders.is_ok());
    ASSERT_EQ(orders.value().size(), 1u);

    CostModel model(h.config.costs);
    auto cost = model.compute(Side::BUY, orders.value()[0].limit_price, orders.value()[0].quantity);
    ASSERT_TRUE(cost.is_ok());
    EXPECT_LE(cost.value().net_debit_for_buy().raw(), 50'000)
        << "spent more than the cap once fees were counted";
}

TEST(LiveRunnerTest,
     BlocksWhenNotEvenOneShareIsAffordable)
{
    Harness h("unaffordable");
    h.data->set_ltp(kSymbol, Paise(500'000), h.clock->now());  // 5000.00 a share

    std::vector<Bar> bars = rising_bars();
    for (Bar& bar : bars)
    {
        bar.close = bar.open = bar.high = bar.low = Paise(490'000);
    }
    bars[2].close = Paise(500'000);  // above the SMA, so an entry is wanted
    h.data->set_bars(kSymbol, bars);

    auto report = h.runner().run_once();
    EXPECT_EQ(report.outcome, RunReport::Outcome::BLOCKED_BY_GUARD) << report.summary;
    EXPECT_NE(report.exit_code(), 0);
}

// --- the audit trail --------------------------------------------------------

TEST(LiveRunnerTest,
     RecordsARunAndAnEquitySnapshotEveryTime)
{
    Harness h("audit");
    auto    report = h.runner().run_once();
    ASSERT_EQ(report.outcome, RunReport::Outcome::ORDER_PLACED) << report.summary;

    EXPECT_EQ(h.store->count("runs").value(), 1);
    EXPECT_EQ(h.store->count("decisions").value(), 1);
    EXPECT_EQ(h.store->count("orders").value(), 1);
    EXPECT_GE(h.store->count("equity_snapshots").value(), 1);

    auto last = h.store->last_finished_run();
    ASSERT_TRUE(last.is_ok());
    ASSERT_TRUE(last.value().has_value());
    EXPECT_EQ(last.value()->outcome, "ORDER_PLACED");
    EXPECT_EQ(last.value()->mode, "paper");
    EXPECT_EQ(last.value()->trading_date, kToday);
}

TEST(LiveRunnerTest,
     RecordsEveryGuardVerdictWithTheDecision)
{
    Harness h("verdicts");
    auto    report = h.runner().run_once();
    ASSERT_EQ(report.outcome, RunReport::Outcome::ORDER_PLACED) << report.summary;

    // All seven guards ran and all seven are on record.
    EXPECT_EQ(report.guard_outcome.verdicts.size(), 7u);

    auto decisions = h.store->decisions_on(kToday);
    ASSERT_TRUE(decisions.is_ok());
    ASSERT_EQ(decisions.value().size(), 1u);
    const std::string verdicts = decisions.value()[0].guard_verdicts;
    for (const char* guard : {"KillSwitchGuard",
                              "DrawdownGuard",
                              "SegmentGuard",
                              "OneOrderPerDayGuard",
                              "PositionGuard",
                              "PriceSanityGuard",
                              "CashGuard"})
    {
        EXPECT_NE(verdicts.find(guard), std::string::npos) << "missing " << guard;
    }
}

TEST(LiveRunnerTest,
     RecordsAFillWhenTheOrderFills)
{
    Harness h("fills");
    auto    report = h.runner().run_once();
    ASSERT_EQ(report.outcome, RunReport::Outcome::ORDER_PLACED) << report.summary;
    EXPECT_GE(h.store->count("fills").value(), 1);
}

// --- dry_run ----------------------------------------------------------------

TEST(LiveRunnerTest,
     DryRunSendsNothingButStillDecidesAndRecords)
{
    Harness h("dry_run");
    h.config.mode = Mode::DRY_RUN;
    h.broker = std::make_shared<PaperBroker>(h.config, h.data, h.clock, h.dir.file("paper.json"));

    LiveRunner runner(h.config, h.broker, h.clock, h.store);
    auto       report = runner.run_once();

    EXPECT_EQ(report.outcome, RunReport::Outcome::NO_ACTION) << report.summary;
    EXPECT_NE(report.summary.find("would have placed"), std::string::npos);
    EXPECT_TRUE(report.broker_order_id.empty());
    EXPECT_EQ(h.store->count("orders").value(), 0) << "dry_run must not record an order";
    EXPECT_EQ(h.store->count("decisions").value(), 1) << "but it must record the decision";
}

// --- an empty guard chain must not approve anything -------------------------

// The single most dangerous possible failure of GuardChain would be approving an order because
// it had no guards to run.
TEST(GuardChainTest,
     RefusesRatherThanApprovingWhenEmpty)
{
    GuardChain   empty;
    GuardContext context;
    auto         outcome = empty.run(context);
    EXPECT_FALSE(outcome.allowed);
    ASSERT_FALSE(outcome.verdicts.empty());
    EXPECT_NE(outcome.verdicts[0].reason.find("no guards"), std::string::npos);
}

// The log should show every fault, not just the first one found, so that fixing one config
// value does not simply reveal the next.
TEST(GuardChainTest,
     ReportsEveryRejectionNotJustTheFirst)
{
    Harness h("all_rejections");

    // Two independent problems: an order already exists today, and the live price is stale.
    PlaceLimitOrderRequest resting;
    resting.trading_symbol     = kSymbol;
    resting.side               = Side::BUY;
    resting.quantity           = 1;
    resting.limit_price        = Paise(10'000);
    resting.order_reference_id = "seededorder1234";
    ASSERT_TRUE(h.broker->place_limit_order(resting).is_ok());

    h.data->set_ltp(kSymbol, Paise(15'000), h.clock->now() - std::chrono::seconds{600});

    auto report = h.runner().run_once();
    EXPECT_EQ(report.outcome, RunReport::Outcome::BLOCKED_BY_GUARD) << report.summary;

    // All seven guards reported, and at least the two expected ones objected.
    EXPECT_EQ(report.guard_outcome.verdicts.size(), 7u);
    EXPECT_GE(report.guard_outcome.rejections().size(), 2u) << report.guard_outcome.describe();

    bool stale = false, duplicate = false;
    for (const Verdict* rejection : report.guard_outcome.rejections())
    {
        if (rejection->guard_name == "PriceSanityGuard")
        {
            stale = true;
        }
        if (rejection->guard_name == "OneOrderPerDayGuard")
        {
            duplicate = true;
        }
    }
    EXPECT_TRUE(stale) << report.guard_outcome.describe();
    EXPECT_TRUE(duplicate) << report.guard_outcome.describe();
}

// --- the holiday file -------------------------------------------------------

TEST(HolidayFileTest,
     ParsesDatesAndIgnoresCommentsAndBlanks)
{
    TempDir dir("holidays");
    dir.write("h.txt", "# NSE holidays 2026\n\n2026-01-26  # Republic Day\n2026-03-06\n\n");

    auto holidays = read_holiday_file(dir.file("h.txt"));
    ASSERT_TRUE(holidays.is_ok()) << holidays.error().describe();
    ASSERT_EQ(holidays.value().size(), 2u);
    EXPECT_EQ(holidays.value()[0].to_string(), "2026-01-26");
    EXPECT_EQ(holidays.value()[1].to_string(), "2026-03-06");
}

TEST(HolidayFileTest,
     RejectsAMissingFileAndABadDate)
{
    TempDir dir("holidays_bad");
    EXPECT_TRUE(read_holiday_file(dir.file("nope.txt")).is_err());

    dir.write("bad.txt", "2026-02-30\n");
    auto result = read_holiday_file(dir.file("bad.txt"));
    ASSERT_TRUE(result.is_err());
    EXPECT_EQ(result.error().code, ErrorCode::PARSE);
}
