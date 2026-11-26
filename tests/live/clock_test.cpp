#include "live/core/Clock.h"

#include <chrono>

#include "gtest/gtest.h"

using namespace hft_system::live;

namespace
{
    // All expected values in this file were computed independently (Python's
    // zoneinfo-free fixed-offset arithmetic) rather than derived from the code under
    // test, so a bug in our own civil-calendar maths cannot make a test pass.
    Instant at_epoch(std::int64_t seconds)
    {
        return Instant{std::chrono::seconds{seconds}};
    }

    std::int64_t epoch_of(Instant instant)
    {
        return std::chrono::duration_cast<std::chrono::seconds>(instant.time_since_epoch()).count();
    }
}  // namespace

// --- UTC to IST civil time ---------------------------------------------------

TEST(ClockIstTest,
     UnixEpochIsHalfPastFiveInIst)
{
    // IST is UTC+05:30, so the Unix epoch is 05:30 on 1 Jan 1970 in Kolkata.
    const Instant epoch = at_epoch(0);
    EXPECT_EQ(ist_date_of(epoch).to_string(), "1970-01-01");
    EXPECT_EQ(ist_time_of(epoch).to_string(), "05:30:00");
}

TEST(ClockIstTest,
     ConvertsAKnownTradingMoment)
{
    // 2026-09-26 09:45:00 IST is epoch 1790396100.
    const Instant instant = at_epoch(1790396100);
    EXPECT_EQ(ist_date_of(instant).to_string(), "2026-09-26");
    EXPECT_EQ(ist_time_of(instant).to_string(), "09:45:00");
}

TEST(ClockIstTest,
     HandlesInstantsBeforeTheEpoch)
{
    // One second before IST midnight on 1970-01-01 is still 1969 in Kolkata. This is
    // the case that a truncating (rather than flooring) division gets wrong.
    const Instant instant = at_epoch(-19801);
    EXPECT_EQ(ist_date_of(instant).to_string(), "1969-12-31");
    EXPECT_EQ(ist_time_of(instant).to_string(), "23:59:59");
}

// --- IST civil time back to UTC ----------------------------------------------

TEST(ClockIstTest,
     IstMidnightIsBeforeTheUnixEpoch)
{
    // 1970-01-01 00:00:00 IST happened 5h30m before the epoch.
    const Instant instant = instant_of_ist(IstDate{1970, 1, 1}, IstTimeOfDay{0, 0, 0});
    EXPECT_EQ(epoch_of(instant), -19800);
}

TEST(ClockIstTest,
     RoundTripsCivilTimeThroughInstants)
{
    const struct
    {
        IstDate      date;
        IstTimeOfDay time;
    } cases[] = {
        {  {1970, 1, 1},    {0, 0, 0}},
        {{1999, 12, 31}, {23, 59, 59}},
        { {2024, 2, 29},   {12, 0, 0}}, // leap day
        { {2026, 9, 26},   {9, 45, 0}},
        {  {2026, 1, 1},  {5, 29, 59}},
        { {2030, 6, 15},  {15, 30, 0}},
    };

    for (const auto& c : cases)
    {
        const Instant instant = instant_of_ist(c.date, c.time);
        EXPECT_EQ(ist_date_of(instant), c.date) << c.date.to_string();
        EXPECT_EQ(ist_time_of(instant), c.time) << c.date.to_string() << " " << c.time.to_string();
    }
}

// The IST day boundary sits at 18:30 UTC the previous day. Off-by-one here would put
// a run on the wrong trading date, which is how a "one order per day" guard silently
// becomes two.
TEST(ClockIstTest,
     MidnightBoundaryFallsOnTheCorrectDate)
{
    EXPECT_EQ(ist_date_of(at_epoch(1790361000)).to_string(), "2026-09-26");  // exactly IST midnight
    EXPECT_EQ(ist_time_of(at_epoch(1790361000)).to_string(), "00:00:00");

    EXPECT_EQ(ist_date_of(at_epoch(1790360999)).to_string(), "2026-09-25");  // one second earlier
    EXPECT_EQ(ist_time_of(at_epoch(1790360999)).to_string(), "23:59:59");

    EXPECT_EQ(ist_date_of(at_epoch(1790447399)).to_string(),
              "2026-09-26");  // last second of the day
    EXPECT_EQ(ist_time_of(at_epoch(1790447399)).to_string(), "23:59:59");
}

// --- formatting --------------------------------------------------------------

TEST(ClockFormatTest,
     AlwaysStatesTheTimezone)
{
    const Instant instant = at_epoch(1790396100);
    EXPECT_EQ(format_ist(instant), "2026-09-26 09:45:00 IST");
    EXPECT_EQ(format_ist_iso(instant), "2026-09-26T09:45:00+05:30");
}

// --- weekdays ----------------------------------------------------------------

TEST(ClockWeekdayTest,
     MatchesKnownCalendarDays)
{
    // 0 = Sunday .. 6 = Saturday
    EXPECT_EQ(ist_weekday(IstDate{1970, 1, 1}), 4);   // Thursday
    EXPECT_EQ(ist_weekday(IstDate{2026, 9, 26}), 6);  // Saturday
    EXPECT_EQ(ist_weekday(IstDate{2026, 9, 27}), 0);  // Sunday
    EXPECT_EQ(ist_weekday(IstDate{2026, 9, 28}), 1);  // Monday
    EXPECT_EQ(ist_weekday(IstDate{2024, 2, 29}), 4);  // Thursday, leap day
    EXPECT_EQ(ist_weekday(IstDate{2026, 10, 2}), 5);  // Friday
}

TEST(ClockWeekdayTest,
     AgreesWhetherAskedByDateOrInstant)
{
    EXPECT_EQ(ist_weekday(at_epoch(1790396100)), ist_weekday(IstDate{2026, 9, 26}));
    EXPECT_EQ(ist_weekday(at_epoch(0)), ist_weekday(IstDate{1970, 1, 1}));
}

TEST(ClockWeekdayTest,
     IdentifiesWeekends)
{
    EXPECT_TRUE(is_weekend(IstDate{2026, 9, 26}));   // Saturday
    EXPECT_TRUE(is_weekend(IstDate{2026, 9, 27}));   // Sunday
    EXPECT_FALSE(is_weekend(IstDate{2026, 9, 28}));  // Monday
    EXPECT_FALSE(is_weekend(IstDate{2026, 10, 2}));  // Friday
}

// --- parsing dates -----------------------------------------------------------

TEST(IstDateParseTest,
     ParsesIsoDates)
{
    auto d = IstDate::parse("2026-09-26");
    ASSERT_TRUE(d.is_ok());
    EXPECT_EQ(d.value().year, 2026);
    EXPECT_EQ(d.value().month, 9);
    EXPECT_EQ(d.value().day, 26);
}

// A typo in the holiday file must fail loudly, not quietly shift a trading day.
TEST(IstDateParseTest,
     RejectsImpossibleDates)
{
    for (const char* bad : {"2026-02-30",
                            "2026-13-01",
                            "2026-00-10",
                            "2026-01-00",
                            "2026-01-32",
                            "2026-02-29"})  // 2026 is not a leap year
    {
        auto d = IstDate::parse(bad);
        EXPECT_TRUE(d.is_err()) << "should have rejected " << bad;
    }
}

TEST(IstDateParseTest,
     AcceptsRealLeapDays)
{
    EXPECT_TRUE(IstDate::parse("2024-02-29").is_ok());
    EXPECT_TRUE(IstDate::parse("2000-02-29").is_ok());
    EXPECT_TRUE(IstDate::parse("2400-02-29").is_ok());
    EXPECT_TRUE(IstDate::parse("1900-02-29").is_err());  // century, not a leap year
}

TEST(IstDateParseTest,
     RejectsMalformedText)
{
    for (const char* bad : {"",
                            "2026-9-26",
                            "26-09-2026",
                            "2026/09/26",
                            "2026-09-26 ",
                            "2026-09-2",
                            "abcd-ef-gh",
                            "2026-09-26T00:00:00"})
    {
        EXPECT_TRUE(IstDate::parse(bad).is_err()) << "should have rejected '" << bad << "'";
    }
}

TEST(IstDateParseTest,
     RoundTripsThroughToString)
{
    for (const char* text : {"1970-01-01", "2024-02-29", "2026-09-26", "2030-12-31"})
    {
        EXPECT_EQ(IstDate::parse(text).value().to_string(), text);
    }
}

// --- parsing times -----------------------------------------------------------

TEST(IstTimeParseTest,
     ParsesBothHourMinuteAndWithSeconds)
{
    auto a = IstTimeOfDay::parse("09:45");
    ASSERT_TRUE(a.is_ok());
    EXPECT_EQ(a.value().hour, 9);
    EXPECT_EQ(a.value().minute, 45);
    EXPECT_EQ(a.value().second, 0);

    auto b = IstTimeOfDay::parse("15:30:15");
    ASSERT_TRUE(b.is_ok());
    EXPECT_EQ(b.value().second, 15);
}

TEST(IstTimeParseTest,
     RejectsOutOfRangeAndMalformed)
{
    for (const char* bad : {"",
                            "9:45",
                            "24:00",
                            "09:60",
                            "09:45:60",
                            "0945",
                            "09-45",
                            "09:45:0",
                            "09:45:00:00",
                            "ab:cd"})
    {
        EXPECT_TRUE(IstTimeOfDay::parse(bad).is_err()) << "should have rejected '" << bad << "'";
    }
}

TEST(IstTimeParseTest,
     ComputesSecondsSinceMidnight)
{
    EXPECT_EQ((IstTimeOfDay{0, 0, 0}).seconds_since_midnight(), 0);
    EXPECT_EQ((IstTimeOfDay{9, 15, 0}).seconds_since_midnight(), 33300);   // market open
    EXPECT_EQ((IstTimeOfDay{9, 45, 0}).seconds_since_midnight(), 35100);   // default run time
    EXPECT_EQ((IstTimeOfDay{15, 30, 0}).seconds_since_midnight(), 55800);  // market close
    EXPECT_EQ((IstTimeOfDay{23, 59, 59}).seconds_since_midnight(), 86399);
}

// Market-hours checks are integer comparisons on seconds-since-midnight, so this
// ordering property is the thing they actually rely on.
TEST(IstTimeParseTest,
     OrdersChronologically)
{
    EXPECT_LT((IstTimeOfDay{9, 15, 0}), (IstTimeOfDay{9, 45, 0}));
    EXPECT_LT((IstTimeOfDay{9, 45, 0}), (IstTimeOfDay{15, 30, 0}));
    EXPECT_GT((IstTimeOfDay{15, 30, 0}), (IstTimeOfDay{9, 15, 0}));
    EXPECT_EQ((IstTimeOfDay{9, 45, 0}), (IstTimeOfDay{9, 45, 0}));
}

TEST(IstDateTest,
     OrdersChronologically)
{
    EXPECT_LT((IstDate{2026, 9, 25}), (IstDate{2026, 9, 26}));
    EXPECT_LT((IstDate{2026, 8, 31}), (IstDate{2026, 9, 1}));
    EXPECT_LT((IstDate{2025, 12, 31}), (IstDate{2026, 1, 1}));
}

// --- the clock abstraction ---------------------------------------------------

TEST(FixedClockTest,
     DoesNotMoveOnItsOwn)
{
    FixedClock    clock(at_epoch(1790396100));
    const Instant first  = clock.now();
    const Instant second = clock.now();
    EXPECT_EQ(first, second);
    EXPECT_EQ(format_ist(first), "2026-09-26 09:45:00 IST");
}

TEST(FixedClockTest,
     MovesOnlyWhenAsked)
{
    FixedClock clock(at_epoch(1790396100));
    clock.advance(std::chrono::seconds{60});
    EXPECT_EQ(format_ist(clock.now()), "2026-09-26 09:46:00 IST");

    clock.set(at_epoch(0));
    EXPECT_EQ(format_ist(clock.now()), "1970-01-01 05:30:00 IST");
}

TEST(FixedClockTest,
     CanBeBuiltFromIstWallClockTime)
{
    FixedClock clock(IstDate{2026, 9, 28}, IstTimeOfDay{9, 45, 0});
    EXPECT_EQ(format_ist(clock.now()), "2026-09-28 09:45:00 IST");
    EXPECT_EQ(ist_weekday(clock.now()), 1);  // Monday
}

TEST(SystemClockTest,
     ReturnsSomethingPlausible)
{
    SystemClock        clock;
    const std::int64_t epoch = epoch_of(clock.now());
    // Somewhere between 2020 and 2100: enough to catch a units mix-up (seconds vs
    // milliseconds vs nanoseconds) without being time-bomb brittle.
    EXPECT_GT(epoch, 1577836800LL);
    EXPECT_LT(epoch, 4102444800LL);
}
