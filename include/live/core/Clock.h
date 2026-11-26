#ifndef HFT_SYSTEM_LIVE_CLOCK_H
#define HFT_SYSTEM_LIVE_CLOCK_H

#include <chrono>
#include <compare>
#include <cstdint>
#include <string>
#include <string_view>

#include "Result.h"

namespace hft_system::live
{

    // An absolute point in time, held in UTC. Rule 10 says all timestamps are
    // explicit IST, and the way to honour that is to store instants in a single
    // unambiguous scale and render them in IST at every boundary, rather than
    // keeping "local" times around and hoping everyone agrees what local means.
    //
    // So: Instant is UTC, and every human-facing or broker-facing rendering goes
    // through the ist_* functions below, which always state the offset.
    using Instant = std::chrono::system_clock::time_point;

    // India Standard Time is UTC+05:30 all year round. There is no daylight saving,
    // which is why a fixed offset is correct here and no timezone database is needed.
    inline constexpr std::chrono::seconds kIstOffset{5 * 3600 + 30 * 60};

    // A calendar date in IST. Not an instant: "2026-09-26" in IST covers a different
    // span of UTC than the same date elsewhere, and the trading calendar is defined
    // in IST dates.
    struct IstDate
    {
        int year  = 1970;
        int month = 1;  // 1-12
        int day   = 1;  // 1-31

        // "2026-09-26"
        std::string to_string() const;

        // Parses exactly "YYYY-MM-DD". Rejects anything else, including real-looking
        // but invalid dates such as 2026-02-30, because a holiday file with a typo in
        // it must fail loudly rather than quietly shift a trading day.
        static Result<IstDate> parse(std::string_view text);

        bool is_valid() const;

        auto operator<= > (const IstDate&) const = default;
        bool operator==(const IstDate&) const    = default;
    };

    // A wall-clock time of day in IST, to the second.
    struct IstTimeOfDay
    {
        int hour   = 0;  // 0-23
        int minute = 0;  // 0-59
        int second = 0;  // 0-59

        // "09:45:00"
        std::string to_string() const;

        // Parses "HH:MM" or "HH:MM:SS".
        static Result<IstTimeOfDay> parse(std::string_view text);

        bool is_valid() const;

        // Seconds since IST midnight, which is what makes market-hours comparisons
        // a plain integer comparison.
        int seconds_since_midnight() const;

        auto operator<= > (const IstTimeOfDay&) const = default;
        bool operator==(const IstTimeOfDay&) const    = default;
    };

    // --- conversions between Instant (UTC) and IST civil time -------------------

    IstDate      ist_date_of(Instant instant);
    IstTimeOfDay ist_time_of(Instant instant);

    // The instant at which the given IST date and time occurs.
    Instant instant_of_ist(IstDate      date,
                           IstTimeOfDay time);

    // "2026-09-26 09:45:00 IST" — the only format this system logs or reports times
    // in, so that no log line is ever ambiguous about its timezone.
    std::string format_ist(Instant instant);

    // ISO 8601 with the explicit offset, for SQLite and JSON payloads:
    // "2026-09-26T09:45:00+05:30". Sorts correctly as text for a fixed offset.
    std::string format_ist_iso(Instant instant);

    // Day of week in IST. 0 = Sunday .. 6 = Saturday, matching struct tm.
    int ist_weekday(Instant instant);
    int ist_weekday(IstDate date);

    // True for Saturday and Sunday. Exchange holidays are a separate concern: they
    // come from the holiday file, because they cannot be computed.
    bool is_weekend(IstDate date);

    // --- the clock abstraction -------------------------------------------------

    // Injectable so that every time-dependent guard (stale LTP, market hours, token
    // expiry) can be tested at a chosen instant instead of "whenever the suite ran".
    class IClock
    {
    public:
        virtual ~IClock()           = default;
        virtual Instant now() const = 0;
    };

    class SystemClock : public IClock
    {
    public:
        Instant now() const override;
    };

    // A clock that does not move unless the test moves it.
    class FixedClock : public IClock
    {
    public:
        explicit FixedClock(Instant now) : now_(now) {}

        // Convenience for tests: a fixed IST wall-clock moment.
        FixedClock(IstDate      date,
                   IstTimeOfDay time)
            : now_(instant_of_ist(date,
                                  time))
        {
        }

        Instant now() const override
        {
            return now_;
        }

        void set(Instant now)
        {
            now_ = now;
        }

        void advance(std::chrono::seconds by)
        {
            now_ += by;
        }

    private:
        Instant now_;
    };

}  // namespace hft_system::live

#endif  // HFT_SYSTEM_LIVE_CLOCK_H
