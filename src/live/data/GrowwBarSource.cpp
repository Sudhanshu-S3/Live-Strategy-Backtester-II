#include "../../../include/live/data/GrowwBarSource.h"

#include <algorithm>
#include <iostream>
#include <thread>

#include "../../../include/live/broker/GrowwEndpoints.h"

namespace hft_system::live
{
    namespace
    {
        // Retries allowed for the last request after the close before giving up on it.
        constexpr int kFinalPollAttempts = 5;

        bool is_unrecoverable(ErrorCode code)
        {
            return code ==
                   ErrorCode::AUTH_REJECTED ||
                   code ==
                   ErrorCode::TOKEN_MISSING ||
                   code ==
                   ErrorCode::TOKEN_EXPIRED ||
                   code ==
                   ErrorCode::TOKEN_UNREADABLE ||
                   code ==
                   ErrorCode::INVALID_REQUEST ||
                   code == ErrorCode::PARSE;
        }
    }  // namespace

    GrowwBarSource::GrowwBarSource(std::shared_ptr<GrowwDataClient> client,
                                   std::shared_ptr<IClock>          clock,
                                   Settings                         settings,
                                   Sleeper                          sleep,
                                   Notifier                         notify)
        : client_(std::move(client))
        , clock_(std::move(clock))
        , settings_(std::move(settings))
        , sleep_(std::move(sleep))
        , notify_(std::move(notify))
    {
        if (!sleep_)
        {
            sleep_ = [](std::chrono::milliseconds duration)
            { std::this_thread::sleep_for(duration); };
        }
        if (!notify_)
        {
            notify_ = [](const std::string& message)
            { std::cerr << "[groww] " << message << "\n"; };
        }

        started_at_    = clock_->now();
        session_date_  = ist_date_of(started_at_);
        session_open_  = instant_of_ist(session_date_, settings_.session.open);
        session_close_ = instant_of_ist(session_date_, settings_.session.close);
    }

    Status GrowwBarSource::validate(const Settings& settings)
    {
        if (settings.trading_symbol.empty())
        {
            return fail_status(ErrorCode::INVALID_REQUEST, "no trading symbol");
        }
        const int max_days = groww::max_range_days(settings.interval_minutes);
        if (max_days < 0 || settings.interval_minutes >= groww::kIntervalDailyMinutes)
        {
            return fail_status(
                ErrorCode::INVALID_REQUEST,
                "interval must be one of Groww's intraday intervals: 1, 5, 10, 60 or 240 minutes");
        }
        if (settings.history_days < 0 || settings.history_days > max_days)
        {
            return fail_status(ErrorCode::INVALID_REQUEST,
                               "history for " +
                                   std::to_string(settings.interval_minutes) +
                                   "-minute bars must be 0 to " +
                                   std::to_string(max_days) +
                                   " days (Groww's documented range)");
        }
        if (settings.poll_interval < std::chrono::seconds{1})
        {
            return fail_status(ErrorCode::INVALID_REQUEST,
                               "poll interval must be at least 1 second");
        }
        if (settings.settle < std::chrono::seconds{0})
        {
            return fail_status(ErrorCode::INVALID_REQUEST, "settle delay cannot be negative");
        }
        if (!(settings.session.open < settings.session.close))
        {
            return fail_status(ErrorCode::INVALID_REQUEST, "session must open before it closes");
        }
        return ok_status();
    }

    hft_system::OhlcvBar GrowwBarSource::to_ohlcv(const DecimalBar& bar)
    {
        hft_system::OhlcvBar out;
        out.start_epoch_seconds =
            std::chrono::duration_cast<std::chrono::seconds>(bar.start.time_since_epoch()).count();
        out.label  = format_ist(bar.start);
        out.open   = bar.open;
        out.high   = bar.high;
        out.low    = bar.low;
        out.close  = bar.close;
        out.volume = std::to_string(bar.volume);
        return out;
    }

    Status GrowwBarSource::to_per_bar_volume(std::vector<DecimalBar>& bars)
    {
        std::optional<IstDate> day;
        std::int64_t           previous_total = 0;
        for (DecimalBar& bar : bars)
        {
            const IstDate      date  = ist_date_of(bar.start);
            const std::int64_t total = bar.volume;
            if (day && *day == date)
            {
                if (total < previous_total)
                {
                    return fail_status(ErrorCode::PARSE,
                                       "volume fell from " +
                                           std::to_string(previous_total) +
                                           " to " +
                                           std::to_string(total) +
                                           " at " +
                                           format_ist(bar.start) +
                                           ", so Groww's candle volume is not a running total; "
                                           "set volume_is_cumulative to false");
                }
                bar.volume = total - previous_total;
            }
            day            = date;
            previous_total = total;
        }
        return ok_status();
    }

    Result<std::vector<DecimalBar>> GrowwBarSource::fetch(Instant from,
                                                          Instant to)
    {
        // Real time, not the injected clock: this protects Groww's rate limit even when a
        // rehearsal runs a whole session in seconds.
        if (last_request_)
        {
            const auto since = std::chrono::steady_clock::now() - *last_request_;
            if (since < settings_.min_request_gap)
            {
                std::this_thread::sleep_for(settings_.min_request_gap - since);
            }
        }
        last_request_ = std::chrono::steady_clock::now();
        return client_->get_candles_exact(
            settings_.trading_symbol, from, to, settings_.interval_minutes);
    }

    bool GrowwBarSource::in_session(const DecimalBar& bar) const
    {
        const IstDate date = ist_date_of(bar.start);
        return bar.start >=
               instant_of_ist(date, settings_.session.open) &&
               bar.start < instant_of_ist(date, settings_.session.close);
    }

    Instant GrowwBarSource::settled_at(const DecimalBar& bar) const
    {
        // The last bar of a session can be cut short by the close (a 60-minute bar from 15:15).
        const Instant close = instant_of_ist(ist_date_of(bar.start), settings_.session.close);
        const Instant end =
            std::min(bar.start + std::chrono::minutes{settings_.interval_minutes}, close);
        return end + settings_.settle;
    }

    Status GrowwBarSource::load_history()
    {
        history_.clear();
        if (settings_.history_days == 0)
        {
            return ok_status();
        }

        const Instant from    = instant_of_ist(session_date_, IstTimeOfDay{0, 0, 0}) -
                                std::chrono::hours{24 * settings_.history_days};
        auto          fetched = fetch(from, started_at_);
        if (fetched.is_err())
        {
            return Status(fetched.error());
        }

        std::vector<DecimalBar> bars;
        for (const DecimalBar& bar : fetched.value())
        {
            if (in_session(bar))
            {
                bars.push_back(bar);
            }
        }
        std::sort(bars.begin(),
                  bars.end(),
                  [](const DecimalBar& a, const DecimalBar& b) { return a.start < b.start; });
        if (settings_.volume_is_cumulative)
        {
            auto converted = to_per_bar_volume(bars);
            if (converted.is_err())
            {
                return converted;
            }
        }
        // Only what had settled when the run started is history.
        bars.erase(
            std::remove_if(bars.begin(),
                           bars.end(),
                           [&](const DecimalBar& bar) { return settled_at(bar) > started_at_; }),
            bars.end());
        for (const DecimalBar& bar : bars)
        {
            history_.push_back(to_ohlcv(bar));
        }
        if (!bars.empty())
        {
            last_start_ = bars.back().start;
        }
        return ok_status();
    }

    std::vector<hft_system::OhlcvBar> GrowwBarSource::history()
    {
        return history_;
    }

    Result<std::vector<hft_system::OhlcvBar>> GrowwBarSource::poll(Instant now)
    {
        // Nothing can have completed before the open, and a range that ends before it
        // starts is a request Groww rejects.
        if (now <= session_open_)
        {
            return Result<std::vector<hft_system::OhlcvBar>>::ok({});
        }

        auto fetched = fetch(session_open_, now);
        if (fetched.is_err())
        {
            return Result<std::vector<hft_system::OhlcvBar>>(fetched.error());
        }

        // The whole session so far, so every bar's volume is differenced against the bar
        // before it, exactly as the history was.
        std::vector<DecimalBar> session;
        for (const DecimalBar& bar : fetched.value())
        {
            if (in_session(bar) && ist_date_of(bar.start) == session_date_)
            {
                session.push_back(bar);
            }
        }
        std::sort(session.begin(),
                  session.end(),
                  [](const DecimalBar& a, const DecimalBar& b) { return a.start < b.start; });
        if (settings_.volume_is_cumulative)
        {
            auto converted = to_per_bar_volume(session);
            if (converted.is_err())
            {
                return Result<std::vector<hft_system::OhlcvBar>>(converted.error());
            }
        }

        std::vector<hft_system::OhlcvBar> out;
        for (const DecimalBar& bar : session)
        {
            const bool complete = settled_at(bar) <= now;
            const bool unseen   = !last_start_ || bar.start > *last_start_;
            if (!complete || !unseen)
            {
                continue;
            }
            // A bar that closed before the run began is past data: never traded, but dealt
            // with, so the wait for the next bar starts after it.
            if (settled_at(bar) > started_at_)
            {
                out.push_back(to_ohlcv(bar));
            }
            last_start_ = bar.start;
        }
        return Result<std::vector<hft_system::OhlcvBar>>::ok(out);
    }

    Instant GrowwBarSource::next_expected_completion() const
    {
        const auto interval   = std::chrono::minutes{settings_.interval_minutes};
        Instant    next_start = session_open_;
        if (last_start_ && *last_start_ >= session_open_)
        {
            next_start = *last_start_ + interval;
        }
        if (next_start >= session_close_)
        {
            return session_close_ + settings_.settle;
        }
        return std::min(next_start + interval, session_close_) + settings_.settle;
    }

    void GrowwBarSource::wait_until(Instant target)
    {
        while (!stop_.load())
        {
            const Instant now = clock_->now();
            if (now >= target)
            {
                return;
            }
            auto slice = std::chrono::ceil<std::chrono::milliseconds>(target - now);
            // Short slices, so a stop request is noticed within half a second.
            sleep_(std::clamp(slice, std::chrono::milliseconds{1}, std::chrono::milliseconds{500}));
        }
    }

    std::vector<hft_system::OhlcvBar> GrowwBarSource::next()
    {
        const Instant final_poll_at = session_close_ + settings_.settle;

        while (!stop_.load() && !finished_)
        {
            const Instant now          = clock_->now();
            const bool    session_over = now >= final_poll_at;

            if (now < session_open_)
            {
                wait_until(next_expected_completion());
                continue;
            }

            auto polled = poll(now);
            if (polled.is_err())
            {
                const Error& error = polled.error();
                ++consecutive_failures_;
                if (is_unrecoverable(error.code) ||
                    (session_over && consecutive_failures_ >= kFinalPollAttempts))
                {
                    failure_ = error;
                    notify_("giving up: " + error.describe());
                    return {};
                }
                notify_("could not fetch bars (" +
                        error.describe() +
                        "); retrying in " +
                        std::to_string(settings_.poll_interval.count()) +
                        "s");
                wait_until(now + settings_.poll_interval);
                continue;
            }
            consecutive_failures_ = 0;

            if (session_over)
            {
                finished_ = true;  // this was the last request of the session
            }
            if (!polled.value().empty())
            {
                return polled.value();
            }
            if (finished_)
            {
                return {};
            }

            // Sleep until the next bar should be complete; once it is overdue, poll steadily.
            const Instant expected = next_expected_completion();
            const Instant target =
                expected > now ? expected : std::min(now + settings_.poll_interval, final_poll_at);
            wait_until(std::min(target, final_poll_at));
        }
        return {};
    }

    void GrowwBarSource::request_stop()
    {
        stop_.store(true);
    }

}  // namespace hft_system::live
