#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <future>
#include <memory>
#include <string>

#include "core/EventBus.h"
#include "core/Log.h"
#include "data/HistoricCSVDataHandler.h"
#include "events/Event.h"
#include "strategy/OrderBookImbalanceStrategy.h"
#include "strategy/StrategyManager.h"

using namespace hft_system;
using namespace std::chrono_literals;

class CsvOhlcSignalTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        Log::init();
    }

    void TearDown() override
    {
        Log::shutdown();
    }
};

// CSV rows carry real OHLC. The bar-based imbalance strategy needs high != low, so if the data
// handler collapses a row to its close price, no SIGNAL can ever be produced.
TEST_F(CsvOhlcSignalTest,
       RealOhlcReachesStrategyAndProducesASignal)
{
    auto            bus = std::make_shared<EventBus>();
    StrategyManager strategy_manager(bus, "StrategyManager");
    strategy_manager.add_strategy(
        std::make_unique<OrderBookImbalanceStrategy>("TEST_BTC", 10, 1.2));

    // First data row of test_market_data.csv: O=16450.75 H=16550.00 L=16420.25 C=16500.00 V=150
    std::promise<void> first_bar_checked;
    std::atomic<bool>  first_bar_seen{false};
    bus->subscribe(EventType::MARKET,
                   [&](const Event& e)
                   {
                       const auto& bar = static_cast<const MarketEvent&>(e);
                       if (first_bar_seen.exchange(true))
                       {
                           return;
                       }
                       EXPECT_DOUBLE_EQ(bar.open, 16450.75);
                       EXPECT_DOUBLE_EQ(bar.high, 16550.00);
                       EXPECT_DOUBLE_EQ(bar.low, 16420.25);
                       EXPECT_DOUBLE_EQ(bar.close, 16500.00);
                       EXPECT_DOUBLE_EQ(bar.volume, 150.0);
                       first_bar_checked.set_value();
                   });

    std::promise<void> signal_seen;
    std::atomic<int>   signals{0};
    bus->subscribe(EventType::SIGNAL,
                   [&](const Event&)
                   {
                       if (signals.fetch_add(1) == 0)
                       {
                           signal_seen.set_value();
                       }
                   });

    HistoricCSVDataHandler data(
        bus, "TEST_BTC", std::string(PROJECT_SOURCE_DIR) + "/tests/data/test_market_data.csv");
    bus->start();
    data.start();

    auto bar_status    = first_bar_checked.get_future().wait_for(2s);
    auto signal_status = signal_seen.get_future().wait_for(2s);
    data.stop();
    bus->stop();

    ASSERT_EQ(bar_status, std::future_status::ready) << "no MARKET event received";
    ASSERT_EQ(signal_status, std::future_status::ready)
        << "CSV -> OrderBookImbalanceStrategy produced no SIGNAL";
    EXPECT_GE(signals.load(), 1);
}
