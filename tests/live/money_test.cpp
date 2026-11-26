#include "live/core/Money.h"

#include <limits>

#include "gtest/gtest.h"

using namespace hft_system::live;

// --- parsing rupee amounts ---------------------------------------------------

TEST(PaiseParseTest,
     ParsesWholeAndFractionalRupees)
{
    EXPECT_EQ(Paise::parse_rupees("0").value().raw(), 0);
    EXPECT_EQ(Paise::parse_rupees("1").value().raw(), 100);
    EXPECT_EQ(Paise::parse_rupees("1234").value().raw(), 123400);
    EXPECT_EQ(Paise::parse_rupees("1234.5").value().raw(), 123450);
    EXPECT_EQ(Paise::parse_rupees("1234.50").value().raw(), 123450);
    EXPECT_EQ(Paise::parse_rupees("1234.56").value().raw(), 123456);
    EXPECT_EQ(Paise::parse_rupees("0.05").value().raw(), 5);
    EXPECT_EQ(Paise::parse_rupees(".05").value().raw(), 5);
}

TEST(PaiseParseTest,
     ParsesNegativeAmounts)
{
    EXPECT_EQ(Paise::parse_rupees("-1").value().raw(), -100);
    EXPECT_EQ(Paise::parse_rupees("-0.05").value().raw(), -5);
    EXPECT_EQ(Paise::parse_rupees("+2.50").value().raw(), 250);
}

// The whole reason this type exists: a third decimal place is a mistake we must
// surface, not round away. 10.005 rupees is not representable in paise.
TEST(PaiseParseTest,
     RejectsMorePrecisionThanPaise)
{
    auto r = Paise::parse_rupees("10.005");
    ASSERT_TRUE(r.is_err());
    EXPECT_EQ(r.error().code, ErrorCode::PARSE);
}

TEST(PaiseParseTest,
     RejectsGarbage)
{
    for (const char* bad : {"", " ", "abc", "1.2.3", "1,234", "1 ", "12e3", "--1", "1.", "-"})
    {
        auto r = Paise::parse_rupees(bad);
        EXPECT_TRUE(r.is_err()) << "should have rejected '" << bad << "'";
    }
}

TEST(PaiseParseTest,
     TrailingDotIsRejectedButLeadingDotIsFine)
{
    EXPECT_TRUE(Paise::parse_rupees("1.").is_err());
    EXPECT_TRUE(Paise::parse_rupees(".5").is_ok());
    EXPECT_EQ(Paise::parse_rupees(".5").value().raw(), 50);
}

TEST(PaiseParseTest,
     RejectsOverflow)
{
    auto r = Paise::parse_rupees("99999999999999999999");
    ASSERT_TRUE(r.is_err());
    EXPECT_EQ(r.error().code, ErrorCode::PARSE);
}

// --- formatting --------------------------------------------------------------

TEST(PaiseFormatTest,
     AlwaysTwoDecimalPlaces)
{
    EXPECT_EQ(Paise(0).to_string(), "0.00");
    EXPECT_EQ(Paise(5).to_string(), "0.05");
    EXPECT_EQ(Paise(50).to_string(), "0.50");
    EXPECT_EQ(Paise(100).to_string(), "1.00");
    EXPECT_EQ(Paise(123456).to_string(), "1234.56");
    EXPECT_EQ(Paise(-5).to_string(), "-0.05");
    EXPECT_EQ(Paise(-123456).to_string(), "-1234.56");
}

TEST(PaiseFormatTest,
     RoundTripsThroughParse)
{
    for (std::int64_t raw : {0LL, 1LL, 99LL, 100LL, 100000LL, -1LL, -123456LL})
    {
        const Paise original(raw);
        auto        reparsed = Paise::parse_rupees(original.to_string());
        ASSERT_TRUE(reparsed.is_ok()) << "failed on " << raw;
        EXPECT_EQ(reparsed.value().raw(), raw);
    }
}

TEST(PaiseFormatTest,
     HandlesIntMinWithoutOverflow)
{
    // Negating INT64_MIN is undefined behaviour if done naively, so this is a
    // regression guard on the formatter's use of unsigned magnitude.
    const Paise smallest(std::numeric_limits<std::int64_t>::min());
    EXPECT_FALSE(smallest.to_string().empty());
    EXPECT_EQ(smallest.to_string().front(), '-');
}

// --- arithmetic --------------------------------------------------------------

TEST(PaiseArithmeticTest,
     AddsSubtractsAndNegates)
{
    EXPECT_EQ((Paise(100) + Paise(50)).raw(), 150);
    EXPECT_EQ((Paise(100) - Paise(150)).raw(), -50);
    EXPECT_EQ((-Paise(100)).raw(), -100);

    Paise acc(0);
    acc += Paise(250);
    acc -= Paise(50);
    EXPECT_EQ(acc.raw(), 200);
}

TEST(PaiseArithmeticTest,
     ScalesByIntegerQuantity)
{
    // 7 shares at 142.55 = 997.85
    EXPECT_EQ((Paise(14255) * 7).raw(), 99785);
    EXPECT_EQ((Paise(14255) * 0).raw(), 0);
}

TEST(PaiseArithmeticTest,
     DivisionRoundsAsAsked)
{
    // 100 paise split 3 ways = 33.333...
    EXPECT_EQ(Paise(100).divided_by(3, Rounding::DOWN).raw(), 33);
    EXPECT_EQ(Paise(100).divided_by(3, Rounding::UP).raw(), 34);
    EXPECT_EQ(Paise(100).divided_by(3, Rounding::NEAREST_HALF_UP).raw(), 33);

    // Exact halves go away from zero.
    EXPECT_EQ(Paise(5).divided_by(2, Rounding::NEAREST_HALF_UP).raw(), 3);
    EXPECT_EQ(Paise(-5).divided_by(2, Rounding::NEAREST_HALF_UP).raw(), -3);
}

TEST(PaiseArithmeticTest,
     DivisionRoundsNegativesTowardsTheNamedDirection)
{
    // DOWN means floor, not "truncate toward zero".
    EXPECT_EQ(Paise(-100).divided_by(3, Rounding::DOWN).raw(), -34);
    EXPECT_EQ(Paise(-100).divided_by(3, Rounding::UP).raw(), -33);
}

TEST(PaiseArithmeticTest,
     DivisionByZeroYieldsZeroRatherThanCrashing)
{
    EXPECT_EQ(Paise(100).divided_by(0, Rounding::DOWN).raw(), 0);
}

TEST(PaiseComparisonTest,
     OrdersAndComparesEqual)
{
    EXPECT_TRUE(Paise(100) == Paise(100));
    EXPECT_TRUE(Paise(100) < Paise(101));
    EXPECT_TRUE(Paise(-1) < Paise(0));
    EXPECT_TRUE(Paise(100) >= Paise(100));
    EXPECT_TRUE(Paise(0).is_zero());
    EXPECT_TRUE(Paise(-1).is_negative());
    EXPECT_TRUE(Paise(1).is_positive());
}

// --- rates -------------------------------------------------------------------

TEST(RateTest,
     ParsesThePercentagesFromTheCostsConfig)
{
    EXPECT_EQ(Rate::parse_percent("0.1").value().ppb(), 1'000'000);   // STT, delivery
    EXPECT_EQ(Rate::parse_percent("0.015").value().ppb(), 150'000);   // stamp duty
    EXPECT_EQ(Rate::parse_percent("18").value().ppb(), 180'000'000);  // GST
    EXPECT_EQ(Rate::parse_percent("0").value().ppb(), 0);             // zero brokerage
}

// This is the case that forced parts-per-billion: an exchange transaction charge of
// 0.00325% is 32.5 parts per million, which whole ppm cannot hold.
TEST(RateTest,
     HoldsTheFineGrainedExchangeCharges)
{
    EXPECT_EQ(Rate::parse_percent("0.00325").value().ppb(), 32'500);
    EXPECT_EQ(Rate::parse_percent("0.00297").value().ppb(), 29'700);
    EXPECT_EQ(Rate::parse_percent("0.0001").value().ppb(), 1'000);
}

TEST(RateTest,
     RejectsFinerThanOnePpbAndNegatives)
{
    EXPECT_TRUE(Rate::parse_percent("0.00000001").is_err());
    EXPECT_TRUE(Rate::parse_percent("-1").is_err());
    EXPECT_TRUE(Rate::parse_percent("abc").is_err());
}

TEST(RateTest,
     FormatsBackToPercent)
{
    EXPECT_EQ(Rate(1'000'000).to_percent_string(), "0.1");
    EXPECT_EQ(Rate(150'000).to_percent_string(), "0.015");
    EXPECT_EQ(Rate(180'000'000).to_percent_string(), "18");
    EXPECT_EQ(Rate(32'500).to_percent_string(), "0.00325");
    EXPECT_EQ(Rate(0).to_percent_string(), "0");
}

TEST(RateTest,
     RoundTripsThroughParseAndFormat)
{
    for (const char* percent : {"0.1", "0.015", "18", "0.00325", "0.00297", "0"})
    {
        auto parsed = Rate::parse_percent(percent);
        ASSERT_TRUE(parsed.is_ok()) << percent;
        EXPECT_EQ(parsed.value().to_percent_string(), percent);
    }
}

TEST(ApplyRateTest,
     AppliesAPercentageToAnAmount)
{
    // 0.1% STT on a 1000.00 rupee buy = 1.00 rupee
    EXPECT_EQ(apply_rate(Paise(100000), Rate(1'000'000), Rounding::NEAREST_HALF_UP).raw(), 100);

    // 18% GST on 2.00 rupees of brokerage = 0.36
    EXPECT_EQ(apply_rate(Paise(200), Rate(180'000'000), Rounding::NEAREST_HALF_UP).raw(), 36);

    // A zero rate costs nothing.
    EXPECT_EQ(apply_rate(Paise(100000), Rate::zero(), Rounding::UP).raw(), 0);
}

TEST(ApplyRateTest,
     RoundingModeDecidesSubPaiseOutcomes)
{
    // 0.015% stamp duty on 999.00 = 0.14985 rupees, i.e. 14.985 paise.
    const Paise value(99900);
    const Rate  stamp(150'000);
    EXPECT_EQ(apply_rate(value, stamp, Rounding::DOWN).raw(), 14);
    EXPECT_EQ(apply_rate(value, stamp, Rounding::UP).raw(), 15);
    EXPECT_EQ(apply_rate(value, stamp, Rounding::NEAREST_HALF_UP).raw(), 15);
}

// The fine-grained charges are exactly where a ppm-resolution rate would have drifted:
// on a 1000 rupee order, 0.00325% is 3.25 paise, and the rounding mode has to decide.
TEST(ApplyRateTest,
     KeepsFineGrainedChargesExact)
{
    const Paise thousand_rupees = Paise::from_rupees(1000);
    const Rate  txn             = Rate::parse_percent("0.00325").value();
    EXPECT_EQ(apply_rate(thousand_rupees, txn, Rounding::DOWN).raw(), 3);
    EXPECT_EQ(apply_rate(thousand_rupees, txn, Rounding::UP).raw(), 4);
    EXPECT_EQ(apply_rate(thousand_rupees, txn, Rounding::NEAREST_HALF_UP).raw(), 3);
}

TEST(ApplyRateTest,
     DoesNotOverflowOnLargeAmounts)
{
    // A crore of rupees at 18% still has plenty of headroom in 128-bit intermediates.
    const Paise big = Paise::from_rupees(10'000'000);
    EXPECT_EQ(apply_rate(big, Rate(180'000'000), Rounding::DOWN).raw(), 180'000'000);
}

// --- tick snapping -----------------------------------------------------------

TEST(SnapToTickTest,
     SnapsOntoTheGridInTheRequestedDirection)
{
    const Paise tick(5);  // a 5-paise tick

    // 142.53 is not on a 5-paise grid.
    EXPECT_EQ(snap_to_tick(Paise(14253), tick, Rounding::DOWN).value().raw(), 14250);
    EXPECT_EQ(snap_to_tick(Paise(14253), tick, Rounding::UP).value().raw(), 14255);
    EXPECT_EQ(snap_to_tick(Paise(14253), tick, Rounding::NEAREST_HALF_UP).value().raw(), 14255);
}

TEST(SnapToTickTest,
     LeavesPricesAlreadyOnTheGridAlone)
{
    const Paise tick(5);
    EXPECT_EQ(snap_to_tick(Paise(14250), tick, Rounding::DOWN).value().raw(), 14250);
    EXPECT_EQ(snap_to_tick(Paise(14250), tick, Rounding::UP).value().raw(), 14250);
}

// Rule: the tick size comes from the instrument master or config, never hardcoded.
// A missing tick must therefore be an error, not a silently assumed 1 paise.
TEST(SnapToTickTest,
     RefusesANonPositiveTick)
{
    for (std::int64_t bad_tick : {0LL, -5LL})
    {
        auto r = snap_to_tick(Paise(14253), Paise(bad_tick), Rounding::DOWN);
        ASSERT_TRUE(r.is_err()) << "tick " << bad_tick;
        EXPECT_EQ(r.error().code, ErrorCode::INVALID_REQUEST);
    }
}

TEST(IsOnTickTest,
     DetectsOffGridPrices)
{
    EXPECT_TRUE(is_on_tick(Paise(14250), Paise(5)));
    EXPECT_FALSE(is_on_tick(Paise(14253), Paise(5)));
    EXPECT_TRUE(is_on_tick(Paise(14253), Paise(1)));
    EXPECT_FALSE(is_on_tick(Paise(14253), Paise(0)));
}
