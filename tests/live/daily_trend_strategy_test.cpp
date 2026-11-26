#include <vector>

#include "gtest/gtest.h"
#include "live/strategy/DailyTrendStrategy.h"

using namespace hft_system::live;

namespace
{
    // Builds a series of consecutive daily bars from close prices given in whole rupees.
    // Dates start at 2026-09-01 and step by one day; only ordering matters to the strategy.
    std::vector<Bar> bars_from_closes(const std::vector<int>& closes_in_rupees)
    {
        std::vector<Bar> bars;
        Instant          day = instant_of_ist(IstDate{2026, 9, 1}, IstTimeOfDay{0, 0, 0});
        for (int rupees : closes_in_rupees)
        {
            Bar bar;
            bar.date   = ist_date_of(day);
            bar.open   = Paise::from_rupees(rupees);
            bar.high   = Paise::from_rupees(rupees);
            bar.low    = Paise::from_rupees(rupees);
            bar.close  = Paise::from_rupees(rupees);
            bar.volume = 1000;
            bars.push_back(bar);
            day += std::chrono::hours{24};
        }
        return bars;
    }
}  // namespace

// --- the rule ----------------------------------------------------------------

TEST(DailyTrendStrategyTest,
     EntersWhenThePreviousCloseIsAboveTheSma)
{
    DailyTrendStrategy strategy(3);
    // closes 10, 10, 40 -> SMA(3) = 20, previous close 40 > 20
    auto decision = strategy.evaluate(bars_from_closes({10, 10, 40}), /*currently_holding=*/false);
    ASSERT_TRUE(decision.is_ok()) << decision.error().describe();
    EXPECT_EQ(decision.value().signal, TrendSignal::ENTER_LONG);
    EXPECT_EQ(decision.value().previous_close.to_string(), "40.00");
    EXPECT_EQ(decision.value().sma.to_string(), "20.00");
    EXPECT_EQ(decision.value().order_side(), Side::BUY);
    EXPECT_TRUE(requires_order(decision.value().signal));
}

TEST(DailyTrendStrategyTest,
     StaysLongWhenAlreadyHoldingAndStillAbove)
{
    DailyTrendStrategy strategy(3);
    auto decision = strategy.evaluate(bars_from_closes({10, 10, 40}), /*currently_holding=*/true);
    ASSERT_TRUE(decision.is_ok());
    EXPECT_EQ(decision.value().signal, TrendSignal::STAY_LONG);
    EXPECT_FALSE(requires_order(decision.value().signal));
}

TEST(DailyTrendStrategyTest,
     ExitsWhenHoldingAndThePreviousCloseIsBelowTheSma)
{
    DailyTrendStrategy strategy(3);
    // closes 40, 40, 10 -> SMA(3) = 30, previous close 10 < 30
    auto decision = strategy.evaluate(bars_from_closes({40, 40, 10}), /*currently_holding=*/true);
    ASSERT_TRUE(decision.is_ok());
    EXPECT_EQ(decision.value().signal, TrendSignal::EXIT_LONG);
    EXPECT_EQ(decision.value().order_side(), Side::SELL);
    EXPECT_TRUE(requires_order(decision.value().signal));
}

TEST(DailyTrendStrategyTest,
     StaysFlatWhenNotHoldingAndBelowTheSma)
{
    DailyTrendStrategy strategy(3);
    auto decision = strategy.evaluate(bars_from_closes({40, 40, 10}), /*currently_holding=*/false);
    ASSERT_TRUE(decision.is_ok());
    EXPECT_EQ(decision.value().signal, TrendSignal::STAY_FLAT);
    EXPECT_FALSE(requires_order(decision.value().signal));
}

// The rule says hold above and exit below, and says nothing about equality, so equality must
// change nothing rather than invent a tie-break. On integer paise an exact tie is a real
// possibility, not a floating point curiosity.
TEST(DailyTrendStrategyTest,
     DoesNothingWhenTheCloseExactlyEqualsTheSma)
{
    DailyTrendStrategy strategy(3);
    const auto         flat = strategy.evaluate(bars_from_closes({20, 20, 20}), false);
    const auto         held = strategy.evaluate(bars_from_closes({20, 20, 20}), true);
    ASSERT_TRUE(flat.is_ok());
    ASSERT_TRUE(held.is_ok());
    EXPECT_EQ(flat.value().previous_close, flat.value().sma);
    EXPECT_EQ(flat.value().signal, TrendSignal::STAY_FLAT);
    EXPECT_EQ(held.value().signal, TrendSignal::STAY_LONG);
    EXPECT_FALSE(requires_order(flat.value().signal));
    EXPECT_FALSE(requires_order(held.value().signal));
}

// --- no look-ahead -----------------------------------------------------------

// The decision must depend only on the bars given, and must be anchored to the LAST of them.
// If an extra, later bar is appended, the decision is allowed to change — but the decision
// computed without it must not have been influenced by it. This checks the anchor directly:
// the reported as_of is always the final bar's date.
TEST(DailyTrendStrategyTest,
     AnchorsTheDecisionToTheLastCompletedBar)
{
    DailyTrendStrategy     strategy(3);
    const std::vector<Bar> bars     = bars_from_closes({10, 10, 40});
    auto                   decision = strategy.evaluate(bars, false);
    ASSERT_TRUE(decision.is_ok());
    EXPECT_EQ(decision.value().as_of, bars.back().date);
    EXPECT_EQ(decision.value().previous_close, bars.back().close);
}

// Appending a future bar changes the answer, which is exactly why the runner must drop
// today's incomplete bar before calling this. This test documents that dependency.
TEST(DailyTrendStrategyTest,
     AnExtraLaterBarChangesTheDecision)
{
    DailyTrendStrategy strategy(3);
    const auto         without    = strategy.evaluate(bars_from_closes({10, 10, 40}), false);
    const auto         with_extra = strategy.evaluate(bars_from_closes({10, 10, 40, 1}), false);
    ASSERT_TRUE(without.is_ok());
    ASSERT_TRUE(with_extra.is_ok());
    EXPECT_EQ(without.value().signal, TrendSignal::ENTER_LONG);
    EXPECT_EQ(with_extra.value().signal, TrendSignal::STAY_FLAT);
    // And the anchor moved with it, proving the decision follows the last bar.
    EXPECT_NE(without.value().as_of, with_extra.value().as_of);
}

// Only the last N closes are used, so history before the window cannot affect the answer.
TEST(DailyTrendStrategyTest,
     UsesOnlyTheLastNClosesForTheSma)
{
    DailyTrendStrategy strategy(3);
    const auto         short_series = strategy.evaluate(bars_from_closes({10, 10, 40}), false);
    const auto         long_series =
        strategy.evaluate(bars_from_closes({9999, 1, 5000, 10, 10, 40}), false);
    ASSERT_TRUE(short_series.is_ok());
    ASSERT_TRUE(long_series.is_ok());
    EXPECT_EQ(short_series.value().sma, long_series.value().sma);
    EXPECT_EQ(short_series.value().signal, long_series.value().signal);
    EXPECT_EQ(long_series.value().bars_available, 6);
}

// --- warm-up and validation --------------------------------------------------

TEST(DailyTrendStrategyTest,
     RefusesToActOnTooFewBars)
{
    DailyTrendStrategy strategy(50);
    auto               decision = strategy.evaluate(bars_from_closes({10, 20, 30}), false);
    ASSERT_TRUE(decision.is_err());
    EXPECT_EQ(decision.error().code, ErrorCode::STALE_DATA);
    EXPECT_NE(decision.error().message.find("50"), std::string::npos);
}

TEST(DailyTrendStrategyTest,
     AcceptsExactlyNBars)
{
    DailyTrendStrategy strategy(3);
    auto               decision = strategy.evaluate(bars_from_closes({10, 20, 30}), false);
    ASSERT_TRUE(decision.is_ok()) << decision.error().describe();
    EXPECT_EQ(decision.value().bars_available, 3);
    EXPECT_EQ(decision.value().sma.to_string(), "20.00");
}

TEST(DailyTrendStrategyTest,
     RefusesAnEmptySeries)
{
    DailyTrendStrategy strategy(3);
    EXPECT_TRUE(strategy.evaluate({}, false).is_err());
}

// A series handed over backwards would invert every signal and look entirely plausible
// doing it, so it is rejected rather than used.
TEST(DailyTrendStrategyTest,
     RejectsBarsThatAreNotInAscendingDateOrder)
{
    DailyTrendStrategy strategy(3);
    std::vector<Bar>   reversed = bars_from_closes({10, 10, 40});
    std::swap(reversed[0], reversed[2]);

    auto decision = strategy.evaluate(reversed, false);
    ASSERT_TRUE(decision.is_err());
    EXPECT_EQ(decision.error().code, ErrorCode::INVALID_REQUEST);
    EXPECT_NE(decision.error().message.find("ascending"), std::string::npos);
}

TEST(DailyTrendStrategyTest,
     RejectsDuplicateDates)
{
    DailyTrendStrategy strategy(3);
    std::vector<Bar>   bars = bars_from_closes({10, 10, 40});
    bars[2].date            = bars[1].date;

    auto decision = strategy.evaluate(bars, false);
    ASSERT_TRUE(decision.is_err());
    EXPECT_EQ(decision.error().code, ErrorCode::INVALID_REQUEST);
}

TEST(DailyTrendStrategyTest,
     RejectsANonPositiveClose)
{
    DailyTrendStrategy strategy(3);
    std::vector<Bar>   bars = bars_from_closes({10, 10, 40});
    bars[1].close           = Paise::zero();
    EXPECT_TRUE(strategy.evaluate(bars, false).is_err());
}

TEST(DailyTrendStrategyTest,
     RejectsAnSmaLengthBelowTwo)
{
    EXPECT_TRUE(DailyTrendStrategy(1).evaluate(bars_from_closes({10, 20, 30}), false).is_err());
    EXPECT_TRUE(DailyTrendStrategy(0).evaluate(bars_from_closes({10, 20, 30}), false).is_err());
}

// --- the SMA itself ----------------------------------------------------------

// Summed in paise and divided once, so there is no accumulated rounding and the comparison
// against the close is exact.
TEST(DailyTrendStrategyTest,
     ComputesTheSmaExactlyInPaise)
{
    DailyTrendStrategy strategy(3);
    std::vector<Bar>   bars = bars_from_closes({0, 0, 0});
    // 10.01 + 10.02 + 10.04 = 30.07; / 3 = 10.0233..., nearest paisa is 10.02
    bars[0].close           = Paise(1001);
    bars[1].close           = Paise(1002);
    bars[2].close           = Paise(1004);

    auto decision = strategy.evaluate(bars, false);
    ASSERT_TRUE(decision.is_ok());
    EXPECT_EQ(decision.value().sma.raw(), 1002);
    // 10.04 > 10.02, so this is an entry.
    EXPECT_EQ(decision.value().signal, TrendSignal::ENTER_LONG);
}

TEST(DailyTrendStrategyTest,
     ReportsAReasonForEverySignal)
{
    DailyTrendStrategy strategy(3);
    for (bool holding : {false, true})
    {
        for (const auto& closes : std::vector<std::vector<int>>{
                 {10, 10, 40},
                 {40, 40, 10},
                 {20, 20, 20}
        })
        {
            auto decision = strategy.evaluate(bars_from_closes(closes), holding);
            ASSERT_TRUE(decision.is_ok());
            EXPECT_FALSE(decision.value().reason.empty());
            // The reason should name the two numbers being compared.
            EXPECT_NE(decision.value().reason.find(decision.value().sma.to_string()),
                      std::string::npos);
        }
    }
}

TEST(TrendSignalTest,
     NamesEverySignal)
{
    EXPECT_STREQ(to_string(TrendSignal::ENTER_LONG), "ENTER_LONG");
    EXPECT_STREQ(to_string(TrendSignal::STAY_LONG), "STAY_LONG");
    EXPECT_STREQ(to_string(TrendSignal::EXIT_LONG), "EXIT_LONG");
    EXPECT_STREQ(to_string(TrendSignal::STAY_FLAT), "STAY_FLAT");

    EXPECT_TRUE(requires_order(TrendSignal::ENTER_LONG));
    EXPECT_TRUE(requires_order(TrendSignal::EXIT_LONG));
    EXPECT_FALSE(requires_order(TrendSignal::STAY_LONG));
    EXPECT_FALSE(requires_order(TrendSignal::STAY_FLAT));
}
