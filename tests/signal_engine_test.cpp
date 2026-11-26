// The backtester's signal side, and replaying a recorded session.

#include <gtest/gtest.h>
#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>

#include "core/Log.h"
#include "data/RecordedBarSource.h"
#include "strategy/DonchianBreakoutStrategy.h"
#include "strategy/SignalEngine.h"

using namespace hft_system;

namespace
{
    StrategyConfig donchian()
    {
        StrategyConfig config;
        config.name                  = "DONCHIAN_BREAKOUT";
        config.symbol                = "SYNTH";
        config.params.entry_lookback = 5;
        config.params.exit_lookback  = 3;
        config.params.atr_length     = 3;
        return config;
    }

    MarketEvent bar(double open,
                    double high,
                    double low,
                    double close)
    {
        return MarketEvent("SYNTH", open, high, low, close, 1000);
    }
}  // namespace

class SignalEngineTest : public ::testing::Test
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

TEST_F(SignalEngineTest,
       GivesTheSameSignalsAsTheStrategyInABacktest)
{
    SignalEngine             engine({donchian()});
    DonchianBreakoutStrategy reference("SYNTH", 5, 3, 3, 2.0, 0.0);
    const MarketEvent        bars[] = {bar(100, 101, 99, 100),
                                       bar(100, 101, 99, 100),
                                       bar(100, 101, 99, 100),
                                       bar(100, 101, 99, 100),
                                       bar(100, 101, 99, 100),
                                       bar(101, 103, 100.5, 102),
                                       bar(102, 104, 101, 103),
                                       bar(99.5, 100, 98, 98.5)};
    for (const MarketEvent& b : bars)
    {
        const auto signals  = engine.on_bar(b);
        const auto expected = reference.calculate_signal(b);
        ASSERT_EQ(signals.size(), expected ? 1u : 0u);
        if (expected)
        {
            EXPECT_EQ(signals[0].side, expected->direction);
        }
    }
}

TEST_F(SignalEngineTest,
       WarmUpBuildsIndicatorsButNeverSignals)
{
    SignalEngine engine({donchian()});
    for (int i = 0; i < 5; ++i)
    {
        engine.warm_up(bar(100, 101, 99, 100));
    }
    engine.warm_up(bar(101, 103, 100.5, 102));                      // a breakout, but history
    EXPECT_TRUE(engine.on_bar(bar(102, 103.5, 102, 103)).empty());  // 103 is not above 103
    const auto signals = engine.on_bar(bar(103, 104.5, 103, 104));
    ASSERT_EQ(signals.size(), 1u);
    EXPECT_EQ(signals[0].side, OrderDirection::BUY);
    EXPECT_EQ(signals[0].symbol, "SYNTH");
}

TEST_F(SignalEngineTest,
       RefusesAnUnknownStrategy)
{
    StrategyConfig config = donchian();
    config.name           = "DONCHAIN_BREAKOUT";
    EXPECT_THROW(SignalEngine({config}), std::invalid_argument);
}

TEST(RecordedBarSourceTest,
     PlaysTheLastDayAsTheSessionAfterItsHistory)
{
    const auto path = std::filesystem::temp_directory_path() /
                      ("recording_" + std::to_string(::getpid()) + ".csv");
    {
        std::ofstream file(path);
        file << "timestamp,open,high,low,close,volume\n"
             << "1790307900,163.16,163.16,161.76,161.76,744635\n"   // 2026-09-25 09:15 IST
             << "1790308200,161.89,162.25,161.67,162.24,226227\n"   // 2026-09-25 09:20 IST
             << "1790567100,164.02,164.39,163.51,163.75,469748\n"   // 2026-09-28 09:15 IST
             << "1790567400,163.76,163.76,163.05,163.15,301241\n";  // 2026-09-28 09:20 IST
    }
    ASSERT_EQ(RecordedBarSource::rows_before_last_day(path.string()), 2u);

    RecordedBarSource source(path.string(), 2);
    const auto        history = source.history();
    ASSERT_EQ(history.size(), 2u);
    EXPECT_EQ(history[0].label, "2026-09-25 09:15 IST");
    EXPECT_EQ(history[1].close, "162.24");  // the exact text, as recorded

    const auto first = source.next();
    ASSERT_EQ(first.size(), 1u);
    EXPECT_EQ(first[0].label, "2026-09-28 09:15 IST");
    EXPECT_EQ(first[0].volume, "469748");
    source.request_stop();
    EXPECT_TRUE(source.next().empty());
    std::filesystem::remove(path);
}

TEST(RecordedBarSourceTest,
     RefusesAMissingOrEmptyRecording)
{
    EXPECT_THROW(RecordedBarSource("/nonexistent/recording.csv", 0), std::runtime_error);
    const auto path =
        std::filesystem::temp_directory_path() / ("empty_" + std::to_string(::getpid()) + ".csv");
    std::ofstream(path) << "timestamp,open,high,low,close,volume\n";
    EXPECT_THROW(RecordedBarSource(path.string(), 0), std::runtime_error);
    std::filesystem::remove(path);
}
