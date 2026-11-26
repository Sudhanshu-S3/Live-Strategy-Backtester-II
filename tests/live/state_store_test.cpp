#include <filesystem>
#include <string>

#include "gtest/gtest.h"
#include "live/state/StateStore.h"

using namespace hft_system::live;

namespace
{
    class TempDb
    {
    public:
        explicit TempDb(const std::string& name)
            : path_((std::filesystem::temp_directory_path() / ("statestore_" + name + ".sqlite3"))
                        .string())
        {
            remove_all();
        }

        ~TempDb()
        {
            remove_all();
        }

        const std::string& path() const
        {
            return path_;
        }

    private:
        void remove_all() const
        {
            std::filesystem::remove(path_);
            // WAL leaves these behind.
            std::filesystem::remove(path_ + "-wal");
            std::filesystem::remove(path_ + "-shm");
        }

        std::string path_;
    };

    const IstDate kToday{2026, 9, 28};

    Instant noon()
    {
        return instant_of_ist(kToday, IstTimeOfDay{12, 0, 0});
    }

    RunRecord a_run()
    {
        RunRecord run;
        run.trading_date = kToday;
        run.started_at   = noon();
        run.mode         = "paper";
        return run;
    }

    OrderRecord an_order(std::int64_t       run_id,
                         const std::string& reference)
    {
        OrderRecord order;
        order.run_id             = run_id;
        order.trading_date       = kToday;
        order.placed_at          = noon();
        order.order_reference_id = reference;
        order.broker_order_id    = "PAPER-000001";
        order.trading_symbol     = "TESTCO";
        order.side               = "BUY";
        order.quantity           = 6;
        order.limit_price        = Paise(16'405);
        order.state              = "FILLED";
        order.status_message     = "filled 6 of 6";
        return order;
    }
}  // namespace

TEST(StateStoreTest,
     CreatesItsSchemaOnAFreshDatabase)
{
    TempDb     db("fresh");
    StateStore store;
    ASSERT_TRUE(store.open(db.path()).is_ok());
    EXPECT_TRUE(store.is_open());
    EXPECT_EQ(store.schema_version(), 1);

    for (const char* table : {"runs", "decisions", "orders", "fills", "equity_snapshots"})
    {
        auto count = store.count(table);
        ASSERT_TRUE(count.is_ok()) << table;
        EXPECT_EQ(count.value(), 0) << table;
    }
}

TEST(StateStoreTest,
     ReopeningDoesNotClobberExistingData)
{
    TempDb db("reopen");
    {
        StateStore store;
        ASSERT_TRUE(store.open(db.path()).is_ok());
        ASSERT_TRUE(store.begin_run(a_run()).is_ok());
    }
    StateStore reopened;
    ASSERT_TRUE(reopened.open(db.path()).is_ok());
    EXPECT_EQ(reopened.schema_version(), 1);
    EXPECT_EQ(reopened.count("runs").value(), 1);
}

TEST(StateStoreTest,
     RoundTripsARunThroughToItsOutcome)
{
    TempDb     db("run");
    StateStore store;
    ASSERT_TRUE(store.open(db.path()).is_ok());

    auto run_id = store.begin_run(a_run());
    ASSERT_TRUE(run_id.is_ok());

    // An unfinished run is not reported as the last finished one.
    auto before = store.last_finished_run();
    ASSERT_TRUE(before.is_ok());
    EXPECT_FALSE(before.value().has_value());

    ASSERT_TRUE(store.finish_run(run_id.value(), "ORDER_PLACED", "BUY 6 at 164.05").is_ok());

    auto after = store.last_finished_run();
    ASSERT_TRUE(after.is_ok());
    ASSERT_TRUE(after.value().has_value());
    EXPECT_EQ(after.value()->id, run_id.value());
    EXPECT_EQ(after.value()->outcome, "ORDER_PLACED");
    EXPECT_EQ(after.value()->mode, "paper");
    EXPECT_EQ(after.value()->trading_date, kToday);
}

TEST(StateStoreTest,
     RoundTripsADecisionIncludingItsReasoning)
{
    TempDb     db("decision");
    StateStore store;
    ASSERT_TRUE(store.open(db.path()).is_ok());
    auto run_id = store.begin_run(a_run());
    ASSERT_TRUE(run_id.is_ok());

    DecisionRecord decision;
    decision.run_id         = run_id.value();
    decision.trading_date   = kToday;
    decision.decided_at     = noon();
    decision.trading_symbol = "TESTCO";
    decision.signal         = "ENTER_LONG";
    decision.previous_close = Paise(16'402);
    decision.sma            = Paise(17'710);
    decision.sma_length     = 50;
    decision.order_intended = true;
    decision.order_allowed  = true;
    decision.reason         = "close above SMA";
    decision.guard_verdicts = "ALLOW CashGuard: fits\nALLOW PriceSanityGuard: fresh";
    ASSERT_TRUE(store.record_decision(decision).is_ok());

    auto read = store.decisions_on(kToday);
    ASSERT_TRUE(read.is_ok());
    ASSERT_EQ(read.value().size(), 1u);
    const DecisionRecord& back = read.value()[0];
    EXPECT_EQ(back.signal, "ENTER_LONG");
    EXPECT_EQ(back.previous_close.raw(), 16'402);
    EXPECT_EQ(back.sma.raw(), 17'710);
    EXPECT_EQ(back.sma_length, 50);
    EXPECT_TRUE(back.order_intended);
    EXPECT_TRUE(back.order_allowed);
    EXPECT_EQ(back.reason, "close above SMA");
    EXPECT_NE(back.guard_verdicts.find("CashGuard"), std::string::npos);
}

// Money must survive the round trip exactly. Stored as INTEGER paise, never REAL.
TEST(StateStoreTest,
     StoresMoneyExactlyAsIntegerPaise)
{
    TempDb     db("money");
    StateStore store;
    ASSERT_TRUE(store.open(db.path()).is_ok());
    auto run_id = store.begin_run(a_run());
    ASSERT_TRUE(run_id.is_ok());

    for (std::int64_t paise : {1LL, 7LL, 99LL, 100LL, 16'405LL, 100'000LL})
    {
        EquitySnapshot snapshot;
        snapshot.run_id         = run_id.value();
        snapshot.taken_at       = noon();
        snapshot.cash           = Paise(paise);
        snapshot.holdings_value = Paise(paise * 2);
        snapshot.equity         = Paise(paise * 3);
        ASSERT_TRUE(store.record_equity(snapshot).is_ok());

        auto latest = store.latest_equity();
        ASSERT_TRUE(latest.is_ok());
        ASSERT_TRUE(latest.value().has_value());
        EXPECT_EQ(latest.value()->cash.raw(), paise);
        EXPECT_EQ(latest.value()->holdings_value.raw(), paise * 2);
        EXPECT_EQ(latest.value()->equity.raw(), paise * 3);
    }
}

// --- idempotency ------------------------------------------------------------

TEST(StateStoreTest,
     FindsAnOrderByItsDeterministicTag)
{
    TempDb     db("tag");
    StateStore store;
    ASSERT_TRUE(store.open(db.path()).is_ok());
    auto run_id = store.begin_run(a_run());
    ASSERT_TRUE(run_id.is_ok());

    const std::string tag = make_order_reference(kToday, Side::BUY, "TESTCO");
    EXPECT_FALSE(store.has_order_with_reference(tag).value());

    ASSERT_TRUE(store.record_order(an_order(run_id.value(), tag)).is_ok());
    EXPECT_TRUE(store.has_order_with_reference(tag).value());

    auto found = store.find_order_by_reference(tag);
    ASSERT_TRUE(found.is_ok());
    ASSERT_TRUE(found.value().has_value());
    EXPECT_EQ(found.value()->quantity, 6);
    EXPECT_EQ(found.value()->limit_price.raw(), 16'405);
    EXPECT_EQ(found.value()->side, "BUY");
}

// The database itself is the last line of defence for "running twice must not create two
// orders": order_reference_id is UNIQUE, so even if every check above it passed, the insert
// fails.
TEST(StateStoreTest,
     RefusesToRecordTheSameTagTwice)
{
    TempDb     db("duplicate_tag");
    StateStore store;
    ASSERT_TRUE(store.open(db.path()).is_ok());
    auto run_id = store.begin_run(a_run());
    ASSERT_TRUE(run_id.is_ok());

    const std::string tag = make_order_reference(kToday, Side::BUY, "TESTCO");
    ASSERT_TRUE(store.record_order(an_order(run_id.value(), tag)).is_ok());

    auto second = store.record_order(an_order(run_id.value(), tag));
    ASSERT_TRUE(second.is_err());
    EXPECT_EQ(second.error().code, ErrorCode::GUARD_REJECTED);
    EXPECT_NE(second.error().message.find("already recorded"), std::string::npos);
    EXPECT_EQ(store.count("orders").value(), 1);
}

// Yesterday's tag must not look like today's, or the one-order-per-day rule would refuse to
// trade ever again.
TEST(StateStoreTest,
     SeparatesOrdersByTradingDate)
{
    TempDb     db("by_date");
    StateStore store;
    ASSERT_TRUE(store.open(db.path()).is_ok());
    auto run_id = store.begin_run(a_run());
    ASSERT_TRUE(run_id.is_ok());

    OrderRecord yesterday =
        an_order(run_id.value(), make_order_reference(IstDate{2026, 9, 25}, Side::BUY, "TESTCO"));
    yesterday.trading_date = IstDate{2026, 9, 25};
    ASSERT_TRUE(store.record_order(yesterday).is_ok());

    EXPECT_EQ(store.orders_on(IstDate{2026, 9, 25}).value().size(), 1u);
    EXPECT_TRUE(store.orders_on(kToday).value().empty());

    // And today's tag is free.
    EXPECT_FALSE(
        store.has_order_with_reference(make_order_reference(kToday, Side::BUY, "TESTCO")).value());
}

TEST(StateStoreTest,
     UpdatesAnOrdersState)
{
    TempDb     db("update");
    StateStore store;
    ASSERT_TRUE(store.open(db.path()).is_ok());
    auto run_id = store.begin_run(a_run());
    ASSERT_TRUE(run_id.is_ok());

    const std::string tag   = make_order_reference(kToday, Side::BUY, "TESTCO");
    OrderRecord       order = an_order(run_id.value(), tag);
    order.state             = "OPEN";
    ASSERT_TRUE(store.record_order(order).is_ok());

    ASSERT_TRUE(store.update_order_state(tag, "CANCELLED", "timed out").is_ok());
    auto found = store.find_order_by_reference(tag);
    ASSERT_TRUE(found.is_ok());
    ASSERT_TRUE(found.value().has_value());
    EXPECT_EQ(found.value()->state, "CANCELLED");
    EXPECT_EQ(found.value()->status_message, "timed out");

    EXPECT_EQ(store.update_order_state("no-such-tag", "FILLED", "").error().code,
              ErrorCode::NOT_FOUND);
}

// --- fills and referential integrity ----------------------------------------

TEST(StateStoreTest,
     AccumulatesPartialFillsAgainstOneOrder)
{
    TempDb     db("fills");
    StateStore store;
    ASSERT_TRUE(store.open(db.path()).is_ok());
    auto run_id = store.begin_run(a_run());
    ASSERT_TRUE(run_id.is_ok());
    auto order_id = store.record_order(
        an_order(run_id.value(), make_order_reference(kToday, Side::BUY, "TESTCO")));
    ASSERT_TRUE(order_id.is_ok());

    for (std::int64_t quantity : {2LL, 3LL, 1LL})
    {
        FillRecord fill;
        fill.order_id  = order_id.value();
        fill.filled_at = noon();
        fill.quantity  = quantity;
        fill.price     = Paise(16'400);
        fill.charges   = Paise(5);
        ASSERT_TRUE(store.record_fill(fill).is_ok());
    }
    EXPECT_EQ(store.count("fills").value(), 3);
}

// Foreign keys are enabled explicitly, because SQLite leaves them off by default and a fill
// pointing at a non-existent order is exactly the sort of quiet corruption that makes
// reconciliation impossible later.
TEST(StateStoreTest,
     RefusesAFillForAnOrderThatDoesNotExist)
{
    TempDb     db("fk");
    StateStore store;
    ASSERT_TRUE(store.open(db.path()).is_ok());

    FillRecord orphan;
    orphan.order_id  = 424242;
    orphan.filled_at = noon();
    orphan.quantity  = 1;
    orphan.price     = Paise(100);
    orphan.charges   = Paise::zero();
    EXPECT_TRUE(store.record_fill(orphan).is_err());
    EXPECT_EQ(store.count("fills").value(), 0);
}

TEST(StateStoreTest,
     ReportsAnUnknownTableRatherThanBuildingTheQuery)
{
    TempDb     db("table_name");
    StateStore store;
    ASSERT_TRUE(store.open(db.path()).is_ok());
    auto result = store.count("orders; DROP TABLE orders");
    ASSERT_TRUE(result.is_err());
    EXPECT_EQ(result.error().code, ErrorCode::INVALID_REQUEST);
    EXPECT_EQ(store.count("orders").value(), 0);  // and the table is still there
}

TEST(StateStoreTest,
     FailsCleanlyWhenNotOpen)
{
    StateStore store;
    EXPECT_FALSE(store.is_open());
    EXPECT_EQ(store.schema_version(), 0);
    EXPECT_TRUE(store.begin_run(a_run()).is_err());
}

// Timestamps go in as IST ISO-8601 with an explicit offset, and must survive the round trip.
TEST(StateStoreTest,
     StoresTimestampsAsIstWithAnExplicitOffset)
{
    TempDb     db("timestamps");
    StateStore store;
    ASSERT_TRUE(store.open(db.path()).is_ok());
    auto run_id = store.begin_run(a_run());
    ASSERT_TRUE(run_id.is_ok());
    ASSERT_TRUE(store.finish_run(run_id.value(), "NO_ACTION", "").is_ok());

    auto last = store.last_finished_run();
    ASSERT_TRUE(last.is_ok());
    ASSERT_TRUE(last.value().has_value());
    EXPECT_EQ(format_ist(last.value()->started_at), "2026-09-28 12:00:00 IST");
}
