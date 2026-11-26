#include <gtest/gtest.h>

#include <cmath>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>

#include "core/Log.h"
#include "strategy/DonchianBreakoutStrategy.h"

using namespace hft_system;

namespace
{
    const std::string kSymbol = "WIPRO";

    MarketEvent bar(double             open,
                    double             high,
                    double             low,
                    double             close,
                    double             volume = 1000.0,
                    const std::string& symbol = kSymbol)
    {
        return MarketEvent(symbol, open, high, low, close, volume);
    }

    // A quiet range: high 101, low 99, close 100. The true range of each is 2.
    int feed_range(DonchianBreakoutStrategy& strategy,
                   int                       count,
                   double                    volume = 1000.0)
    {
        int signals = 0;
        for (int i = 0; i < count; ++i)
        {
            if (strategy.calculate_signal(bar(100, 101, 99, 100, volume)))
            {
                ++signals;
            }
        }
        return signals;
    }

    // entry 5, exit 3, ATR 3, stop 2 x ATR, no volume filter.
    DonchianBreakoutStrategy make_strategy(double atr_stop_multiple = 2.0,
                                           double volume_multiple   = 0.0,
                                           int    exit_lookback     = 3)
    {
        return DonchianBreakoutStrategy(
            kSymbol, 5, exit_lookback, 3, atr_stop_multiple, volume_multiple);
    }
}  // namespace

class DonchianBreakoutStrategyTest : public ::testing::Test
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

TEST_F(DonchianBreakoutStrategyTest,
       NoSignalBeforeTheChannelIsWarm)
{
    auto strategy = make_strategy();
    EXPECT_EQ(feed_range(strategy, 4), 0);

    // Four earlier bars cannot form a five-bar channel, however large the move.
    EXPECT_EQ(strategy.calculate_signal(bar(100, 151, 100, 150)), nullptr);
    EXPECT_FALSE(strategy.in_position());
}

TEST_F(DonchianBreakoutStrategyTest,
       BuysWhenTheCloseBreaksAboveThePriorHigh)
{
    auto strategy = make_strategy();
    ASSERT_EQ(feed_range(strategy, 5), 0);

    auto signal = strategy.calculate_signal(bar(101, 103, 100.5, 102));
    ASSERT_NE(signal, nullptr);
    EXPECT_EQ(signal->direction, OrderDirection::BUY);
    EXPECT_EQ(signal->symbol, kSymbol);
    EXPECT_TRUE(strategy.in_position());
}

TEST_F(DonchianBreakoutStrategyTest,
       ATouchOfTheChannelIsNotABreakout)
{
    auto strategy = make_strategy();
    ASSERT_EQ(feed_range(strategy, 5), 0);

    EXPECT_EQ(strategy.calculate_signal(bar(100, 101.5, 100, 101)), nullptr);
}

TEST_F(DonchianBreakoutStrategyTest,
       TheChannelIsBuiltFromEarlierBarsOnly)
{
    auto strategy = make_strategy();
    ASSERT_EQ(feed_range(strategy, 5), 0);

    // This bar's own high is 110. Were it part of the channel, a close of 102 could never
    // break out of it.
    auto signal = strategy.calculate_signal(bar(100, 110, 100, 102));
    ASSERT_NE(signal, nullptr);
    EXPECT_EQ(signal->direction, OrderDirection::BUY);
}

TEST_F(DonchianBreakoutStrategyTest,
       TheChannelIsBuiltFromHighsNotCloses)
{
    auto strategy = make_strategy();
    for (int i = 0; i < 5; ++i)
    {
        ASSERT_EQ(strategy.calculate_signal(bar(100, 110, 99, 100)), nullptr);
    }

    // Above every earlier close, but below every earlier high: not a breakout. A strategy fed
    // close-only bars would see high == close and buy here.
    EXPECT_EQ(strategy.calculate_signal(bar(104, 106, 104, 105)), nullptr);
    EXPECT_FALSE(strategy.in_position());
}

TEST_F(DonchianBreakoutStrategyTest,
       DoesNotBuyAgainWhileLong)
{
    auto strategy = make_strategy();
    ASSERT_EQ(feed_range(strategy, 5), 0);
    ASSERT_NE(strategy.calculate_signal(bar(101, 103, 100.5, 102)), nullptr);

    EXPECT_EQ(strategy.calculate_signal(bar(102, 108, 102, 107)), nullptr);
    EXPECT_TRUE(strategy.in_position());
}

TEST_F(DonchianBreakoutStrategyTest,
       SellsWhenTheCloseBreaksBelowTheExitLow)
{
    auto strategy = make_strategy();
    ASSERT_EQ(feed_range(strategy, 5), 0);
    ASSERT_NE(strategy.calculate_signal(bar(101, 103, 100.5, 102)), nullptr);
    // ATR is 2 after the range and 7/3 after the breakout bar, so the stop is 102 - 14/3.
    ASSERT_NEAR(strategy.stop_price(), 102.0 - 14.0 / 3.0, 1e-9);

    // Lowest low of the last three bars is 99; 103 is nowhere near it.
    EXPECT_EQ(strategy.calculate_signal(bar(102, 104, 101, 103)), nullptr);

    // 98.5 is below that 99 low but above the 97.33 stop, so this is the channel exit.
    auto signal = strategy.calculate_signal(bar(99.5, 100, 98, 98.5));
    ASSERT_NE(signal, nullptr);
    EXPECT_EQ(signal->direction, OrderDirection::SELL);
    EXPECT_FALSE(strategy.in_position());
}

TEST_F(DonchianBreakoutStrategyTest,
       SellsAtTheAtrStopBeforeTheChannelBreaks)
{
    auto strategy =
        make_strategy(/*atr_stop_multiple=*/1.0, /*volume_multiple=*/0.0, /*exit_lookback=*/5);
    ASSERT_EQ(feed_range(strategy, 5), 0);
    ASSERT_NE(strategy.calculate_signal(bar(101, 103, 100.5, 102)), nullptr);
    ASSERT_NEAR(strategy.stop_price(), 102.0 - 7.0 / 3.0, 1e-9);

    // 99.5 is above the five-bar low of 99, but below the 99.67 stop.
    auto signal = strategy.calculate_signal(bar(101, 102, 99.2, 99.5));
    ASSERT_NE(signal, nullptr);
    EXPECT_EQ(signal->direction, OrderDirection::SELL);
}

TEST_F(DonchianBreakoutStrategyTest,
       AZeroStopMultipleLeavesOnlyTheChannelExit)
{
    auto strategy =
        make_strategy(/*atr_stop_multiple=*/0.0, /*volume_multiple=*/0.0, /*exit_lookback=*/5);
    ASSERT_EQ(feed_range(strategy, 5), 0);
    ASSERT_NE(strategy.calculate_signal(bar(101, 103, 100.5, 102)), nullptr);

    EXPECT_EQ(strategy.calculate_signal(bar(101, 102, 99.2, 99.5)), nullptr);
    EXPECT_TRUE(strategy.in_position());
}

TEST_F(DonchianBreakoutStrategyTest,
       WilderAtrMatchesAHandComputedSeries)
{
    DonchianBreakoutStrategy strategy(kSymbol, 50, 50, 3, 2.0, 0.0);

    strategy.calculate_signal(bar(9, 10, 8, 9));         // TR 2 (first bar: high - low)
    strategy.calculate_signal(bar(10, 12, 9.5, 11));     // TR 3 (high - previous close 9)
    EXPECT_FALSE(strategy.atr_ready());
    strategy.calculate_signal(bar(11, 11.5, 10.5, 11));  // TR 1
    ASSERT_TRUE(strategy.atr_ready());
    EXPECT_NEAR(strategy.atr(), 2.0, 1e-12);             // seed: (2 + 3 + 1) / 3

    strategy.calculate_signal(bar(12, 14, 11, 13));      // TR 3
    EXPECT_NEAR(strategy.atr(), 7.0 / 3.0, 1e-12);       // (2 * 2 + 3) / 3
    strategy.calculate_signal(bar(12, 13, 9, 10));       // TR 4 (previous close 13 - low 9)
    EXPECT_NEAR(strategy.atr(), 26.0 / 9.0, 1e-12);
    strategy.calculate_signal(bar(15, 16, 15, 15.5));    // TR 6: a gap up from 10
    EXPECT_NEAR(strategy.atr(), 106.0 / 27.0, 1e-12);
}

TEST_F(DonchianBreakoutStrategyTest,
       TheVolumeFilterBlocksAQuietBreakout)
{
    auto strategy = make_strategy(2.0, /*volume_multiple=*/1.5);
    ASSERT_EQ(feed_range(strategy, 5, /*volume=*/1000), 0);

    EXPECT_EQ(strategy.calculate_signal(bar(101, 103, 100.5, 102, /*volume=*/1400)), nullptr);
    EXPECT_FALSE(strategy.in_position());
}

TEST_F(DonchianBreakoutStrategyTest,
       TheVolumeFilterAllowsALoudBreakout)
{
    auto strategy = make_strategy(2.0, /*volume_multiple=*/1.5);
    ASSERT_EQ(feed_range(strategy, 5, /*volume=*/1000), 0);

    auto signal = strategy.calculate_signal(bar(101, 103, 100.5, 102, /*volume=*/1500));
    ASSERT_NE(signal, nullptr);
    EXPECT_EQ(signal->direction, OrderDirection::BUY);
}

TEST_F(DonchianBreakoutStrategyTest,
       IgnoresOtherSymbols)
{
    auto strategy = make_strategy();
    for (int i = 0; i < 5; ++i)
    {
        ASSERT_EQ(strategy.calculate_signal(bar(100, 101, 99, 100, 1000, "INFY")), nullptr);
    }

    EXPECT_EQ(strategy.calculate_signal(bar(101, 103, 100.5, 102, 1000, "INFY")), nullptr);
    EXPECT_FALSE(strategy.atr_ready());
}

TEST_F(DonchianBreakoutStrategyTest,
       SkipsAMalformedBarWithoutUsingIt)
{
    auto strategy = make_strategy();
    ASSERT_EQ(feed_range(strategy, 5), 0);
    const double atr_before = strategy.atr();

    const double nan = std::numeric_limits<double>::quiet_NaN();
    EXPECT_EQ(strategy.calculate_signal(bar(150, 140, 160, 150)), nullptr);  // high below low
    EXPECT_EQ(strategy.calculate_signal(bar(150, 151, 149, 155)), nullptr);  // close above high
    EXPECT_EQ(strategy.calculate_signal(bar(150, nan, 149, 150)), nullptr);
    EXPECT_FALSE(strategy.in_position());
    EXPECT_DOUBLE_EQ(strategy.atr(), atr_before);

    // The channel is still the one the good bars built.
    EXPECT_NE(strategy.calculate_signal(bar(101, 103, 100.5, 102)), nullptr);
}

TEST_F(DonchianBreakoutStrategyTest,
       RejectsParametersThatCannotBeRun)
{
    const double nan = std::numeric_limits<double>::quiet_NaN();
    EXPECT_THROW(DonchianBreakoutStrategy(kSymbol, 0, 10, 20, 2.0, 0.0), std::invalid_argument);
    EXPECT_THROW(DonchianBreakoutStrategy(kSymbol, 20, 0, 20, 2.0, 0.0), std::invalid_argument);
    EXPECT_THROW(DonchianBreakoutStrategy(kSymbol, 20, 10, 0, 2.0, 0.0), std::invalid_argument);
    EXPECT_THROW(DonchianBreakoutStrategy(kSymbol, 20, 10, 20, -1.0, 0.0), std::invalid_argument);
    EXPECT_THROW(DonchianBreakoutStrategy(kSymbol, 20, 10, 20, 2.0, -0.5), std::invalid_argument);
    EXPECT_THROW(DonchianBreakoutStrategy(kSymbol, 20, 10, 20, nan, 0.0), std::invalid_argument);
    EXPECT_NO_THROW(DonchianBreakoutStrategy(kSymbol, 20, 10, 20, 0.0, 0.0));
}
