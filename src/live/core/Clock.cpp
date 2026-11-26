#include "../../../include/live/core/Clock.h"

#include <array>
#include <cstdio>

namespace hft_system::live
{
    namespace
    {
        // Days since 1970-01-01 from a proleptic Gregorian date, and its inverse.
        // These are Howard Hinnant's well-known civil-calendar algorithms, used
        // instead of the C library's timezone handling on purpose: IST is a fixed
        // offset, and depending on the host's TZ database (or its TZ env var) would
        // make the bot's idea of a trading day depend on machine configuration.
        std::int64_t days_from_civil(int y,
                                     int m,
                                     int d)
        {
            y                      -= m <= 2;
            const std::int64_t era  = (y >= 0 ? y : y - 399) / 400;
            const unsigned     yoe  = static_cast<unsigned>(y - era * 400);              // [0, 399]
            const unsigned     doy = (153u * (m + (m > 2 ? -3 : 9)) + 2u) / 5u + d - 1;  // [0, 365]
            const unsigned     doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;  // [0, 146096]
            return era * 146097 + static_cast<std::int64_t>(doe) - 719468;
        }

        struct Civil
        {
            int year;
            int month;
            int day;
        };

        Civil civil_from_days(std::int64_t z)
        {
            z                      += 719468;
            const std::int64_t era  = (z >= 0 ? z : z - 146096) / 146097;
            const unsigned     doe  = static_cast<unsigned>(z - era * 146097);  // [0, 146096]
            const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;  // [0, 399]
            const std::int64_t y   = static_cast<std::int64_t>(yoe) + era * 400;
            const unsigned     doy = doe - (365 * yoe + yoe / 4 - yoe / 100);            // [0, 365]
            const unsigned     mp  = (5 * doy + 2) / 153;                                // [0, 11]
            const unsigned     d   = doy - (153 * mp + 2) / 5 + 1;                       // [1, 31]
            const unsigned     m   = mp + (mp < 10 ? 3 : -9);                            // [1, 12]
            return Civil{static_cast<int>(y + (m <= 2)), static_cast<int>(m), static_cast<int>(d)};
        }

        int days_in_month(int year,
                          int month)
        {
            static constexpr std::array<int, 13> lengths{
                0, 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
            if (month < 1 || month > 12)
            {
                return 0;
            }
            if (month == 2)
            {
                const bool leap = (year % 4 == 0 && year % 100 != 0) || (year % 400 == 0);
                return leap ? 29 : 28;
            }
            return lengths[static_cast<std::size_t>(month)];
        }

        // Splits an instant into IST days-since-epoch plus seconds within that day.
        struct IstSplit
        {
            std::int64_t days;
            int          seconds_of_day;
        };

        IstSplit split_ist(Instant instant)
        {
            const auto since_epoch =
                std::chrono::duration_cast<std::chrono::seconds>(instant.time_since_epoch()) +
                kIstOffset;

            std::int64_t total = since_epoch.count();
            std::int64_t days  = total / 86400;
            std::int64_t rem   = total % 86400;
            if (rem < 0)
            {
                // Floor the division so that pre-1970 instants do not land on the
                // wrong side of midnight.
                --days;
                rem += 86400;
            }
            return IstSplit{days, static_cast<int>(rem)};
        }

        // Parses exactly `count` digits starting at `pos`, or fails.
        bool read_digits(std::string_view text,
                         std::size_t      pos,
                         std::size_t      count,
                         int&             out)
        {
            if (pos + count > text.size())
            {
                return false;
            }
            int value = 0;
            for (std::size_t i = 0; i < count; ++i)
            {
                const char c = text[pos + i];
                if (c < '0' || c > '9')
                {
                    return false;
                }
                value = value * 10 + (c - '0');
            }
            out = value;
            return true;
        }
    }  // namespace

    // --- IstDate ---------------------------------------------------------------

    bool IstDate::is_valid() const
    {
        if (month < 1 || month > 12)
        {
            return false;
        }
        const int limit = days_in_month(year, month);
        return day >= 1 && day <= limit;
    }

    std::string IstDate::to_string() const
    {
        char buffer[16];
        std::snprintf(buffer, sizeof(buffer), "%04d-%02d-%02d", year, month, day);
        return std::string(buffer);
    }

    Result<IstDate> IstDate::parse(std::string_view text)
    {
        IstDate date;
        if (text.size() !=
            10 ||
            text[4] !=
            '-' ||
            text[7] !=
            '-' ||
            !read_digits(text, 0, 4, date.year) ||
            !read_digits(text, 5, 2, date.month) ||
            !read_digits(text, 8, 2, date.day))
        {
            return Result<IstDate>::fail(
                ErrorCode::PARSE, "date '" + std::string(text) + "' is not in YYYY-MM-DD form");
        }
        if (!date.is_valid())
        {
            return Result<IstDate>::fail(
                ErrorCode::PARSE, "date '" + std::string(text) + "' is not a real calendar date");
        }
        return Result<IstDate>::ok(date);
    }

    // --- IstTimeOfDay ----------------------------------------------------------

    bool IstTimeOfDay::is_valid() const
    {
        return hour >=
               0 &&
               hour <=
               23 &&
               minute >=
               0 &&
               minute <=
               59 &&
               second >=
               0 &&
               second <= 59;
    }

    int IstTimeOfDay::seconds_since_midnight() const
    {
        return hour * 3600 + minute * 60 + second;
    }

    std::string IstTimeOfDay::to_string() const
    {
        char buffer[16];
        std::snprintf(buffer, sizeof(buffer), "%02d:%02d:%02d", hour, minute, second);
        return std::string(buffer);
    }

    Result<IstTimeOfDay> IstTimeOfDay::parse(std::string_view text)
    {
        IstTimeOfDay time;
        const bool   has_seconds = text.size() == 8;
        const bool   shape_ok =
            (text.size() == 5 || has_seconds) && text[2] == ':' && (!has_seconds || text[5] == ':');

        if (!shape_ok ||
            !read_digits(text, 0, 2, time.hour) ||
            !read_digits(text, 3, 2, time.minute) ||
            (has_seconds && !read_digits(text, 6, 2, time.second)))
        {
            return Result<IstTimeOfDay>::fail(
                ErrorCode::PARSE,
                "time '" + std::string(text) + "' is not in HH:MM or HH:MM:SS form");
        }
        if (!time.is_valid())
        {
            return Result<IstTimeOfDay>::fail(
                ErrorCode::PARSE, "time '" + std::string(text) + "' is not a real time of day");
        }
        return Result<IstTimeOfDay>::ok(time);
    }

    // --- conversions -----------------------------------------------------------

    IstDate ist_date_of(Instant instant)
    {
        const Civil civil = civil_from_days(split_ist(instant).days);
        return IstDate{civil.year, civil.month, civil.day};
    }

    IstTimeOfDay ist_time_of(Instant instant)
    {
        const int secs = split_ist(instant).seconds_of_day;
        return IstTimeOfDay{secs / 3600, (secs % 3600) / 60, secs % 60};
    }

    Instant instant_of_ist(IstDate      date,
                           IstTimeOfDay time)
    {
        const std::int64_t days = days_from_civil(date.year, date.month, date.day);
        const std::int64_t seconds =
            days * 86400 + time.seconds_since_midnight() - kIstOffset.count();
        return Instant{std::chrono::seconds{seconds}};
    }

    std::string format_ist(Instant instant)
    {
        return ist_date_of(instant).to_string() + " " + ist_time_of(instant).to_string() + " IST";
    }

    std::string format_ist_iso(Instant instant)
    {
        return ist_date_of(instant).to_string() + "T" + ist_time_of(instant).to_string() + "+05:30";
    }

    int ist_weekday(Instant instant)
    {
        // 1970-01-01 was a Thursday, which is weekday 4 counting Sunday as 0.
        const std::int64_t days    = split_ist(instant).days;
        std::int64_t       weekday = (days + 4) % 7;
        if (weekday < 0)
        {
            weekday += 7;
        }
        return static_cast<int>(weekday);
    }

    int ist_weekday(IstDate date)
    {
        std::int64_t weekday = (days_from_civil(date.year, date.month, date.day) + 4) % 7;
        if (weekday < 0)
        {
            weekday += 7;
        }
        return static_cast<int>(weekday);
    }

    bool is_weekend(IstDate date)
    {
        const int weekday = ist_weekday(date);
        return weekday == 0 || weekday == 6;
    }

    Instant SystemClock::now() const
    {
        return std::chrono::system_clock::now();
    }

}  // namespace hft_system::live
