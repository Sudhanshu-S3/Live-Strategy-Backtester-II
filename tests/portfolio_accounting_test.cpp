#include <gtest/gtest.h>

#include <memory>
#include <string>

#include "core/EventBus.h"
#include "core/Log.h"
#include "core/PortfolioManager.h"
#include "events/Event.h"

using namespace hft_system;

class PortfolioAccountingTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        Log::init();
        bus       = std::make_shared<EventBus>();
        portfolio = std::make_shared<PortfolioManager>(bus, "Portfolio", 100000.0);
    }

    void TearDown() override
    {
        Log::shutdown();
    }

    // Publish events in order and wait until all are processed.
    std::map<std::string,
             double>
    run(std::initializer_list<std::shared_ptr<Event>> events)
    {
        bus->start();
        for (const auto& e : events)
        {
            bus->publish(e);
        }
        bus->stop();  // drains
        return portfolio->get_pnl_summary();
    }

    static std::shared_ptr<Event> fill(OrderDirection d,
                                       double         qty,
                                       double         price,
                                       double         commission)
    {
        return std::make_shared<FillEvent>("BTC", d, qty, price, commission);
    }

    static std::shared_ptr<Event> bar(double close)
    {
        return std::make_shared<MarketEvent>("BTC", close, close, close, close, 1.0);
    }

    std::shared_ptr<EventBus>         bus;
    std::shared_ptr<PortfolioManager> portfolio;
};

// The old code valued a short at +qty * entry on top of the proceeds already added to cash.
TEST_F(PortfolioAccountingTest,
       ShortPositionIsALiabilityNotAnAsset)
{
    auto s = run({bar(100.0), fill(OrderDirection::SELL, 1.0, 100.0, 0.10)});
    EXPECT_DOUBLE_EQ(s["cash"], 100000.0 + 100.0 - 0.10);
    EXPECT_DOUBLE_EQ(s["equity"], 100000.0 - 0.10);  // cash - 1 * 100 (old code: 100199.90)
    EXPECT_EQ(s["open_positions"], 1.0);
    EXPECT_EQ(s["invariant_violations"], 0.0);
}

TEST_F(PortfolioAccountingTest,
       FlipClosesThenOpensTheRemainder)
{
    // Long 1 @ 100, then sell 3 @ 110: realize +10 on 1, and open a 2-lot short at 110.
    auto s = run({fill(OrderDirection::BUY, 1.0, 100.0, 0.0),
                  fill(OrderDirection::SELL, 3.0, 110.0, 0.0),
                  bar(105.0)});
    EXPECT_DOUBLE_EQ(s["realized_pnl"], 10.0);
    EXPECT_DOUBLE_EQ(s["total_trades"], 1.0);
    EXPECT_DOUBLE_EQ(s["unrealized_pnl"],
                     -2.0 * (105.0 - 110.0));  // short 2 from 110, now 105: +10
    EXPECT_DOUBLE_EQ(s["equity"], 100000.0 + 10.0 + 10.0);
    EXPECT_EQ(s["invariant_violations"], 0.0);
}

TEST_F(PortfolioAccountingTest,
       EquityIsMarkedToTheLatestPrice)
{
    auto s = run({fill(OrderDirection::BUY, 2.0, 100.0, 0.20), bar(103.0)});
    EXPECT_DOUBLE_EQ(s["cash"], 100000.0 - 200.0 - 0.20);
    EXPECT_DOUBLE_EQ(s["equity"], 100000.0 - 200.0 - 0.20 + 2.0 * 103.0);
    EXPECT_DOUBLE_EQ(s["unrealized_pnl"], 6.0);
    EXPECT_EQ(s["fills"], 1.0);
}
