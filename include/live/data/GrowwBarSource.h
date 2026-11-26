#ifndef HFT_SYSTEM_LIVE_GROWWBARSOURCE_H
#define HFT_SYSTEM_LIVE_GROWWBARSOURCE_H

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "../../data/BarSource.h"
#include "../broker/GrowwDataClient.h"
#include "../config/LiveConfig.h"
#include "../core/Clock.h"
#include "../core/Result.h"

namespace hft_system::live
{

    // Live intraday bars from Groww, as a BarSource for the backtester engine.
    //
    // It polls the candle endpoint and hands a bar over only once the bar's interval has
    // ended, plus a short settling delay: never the bar that is still forming. Bars that had
    // already completed when the run started are history. The engine warms strategies up on
    // them and trades nothing on them, so every trade in a run was decided on a bar that
    // closed after the run began.
    //
    // Read-only: its GrowwDataClient can only issue GETs. It covers one session, the one on
    // the clock's date when it is constructed.
    class GrowwBarSource : public hft_system::BarSource
    {
    public:
        struct Settings
        {
            std::string               trading_symbol;
            int                       interval_minutes = 5;
            MarketHours               session;            // IST, from config/live.json
            int                       history_days = 5;   // calendar days of earlier bars
            std::chrono::seconds      poll_interval{15};  // while a bar is overdue
            std::chrono::seconds      settle{10};         // after a bar ends, before it is trusted
            std::chrono::milliseconds min_request_gap{250};  // real time; far under Groww's limits
            // Groww's intraday candle volume is the day's running total, not the bar's own
            // (observed 2026-09-29; see docs/groww-api.md). When set, each bar's volume is
            // turned into its own by differencing against the previous bar of the same day.
            bool                      volume_is_cumulative = true;
        };

        // How the source waits. Real time by default; a test or a rehearsal advances a clock.
        using Sleeper  = std::function<void(std::chrono::milliseconds)>;
        // Where it reports retries and failures. stderr by default.
        using Notifier = std::function<void(const std::string&)>;

        GrowwBarSource(std::shared_ptr<GrowwDataClient> client,
                       std::shared_ptr<IClock>          clock,
                       Settings                         settings,
                       Sleeper                          sleep  = {},
                       Notifier                         notify = {});

        // Intraday intervals only (1, 5, 10, 60, 240), history within the interval's documented
        // range, a session that opens before it closes.
        static Status validate(const Settings& settings);

        // Fetches the history now, so a bad token or a bad symbol fails before the run starts.
        Status load_history();

        std::vector<hft_system::OhlcvBar> history() override;
        std::vector<hft_system::OhlcvBar> next() override;
        void                              request_stop() override;

        // Set when next() stopped on an error it cannot recover from, such as a rejected token.
        std::optional<Error> failure() const
        {
            return failure_;
        }

        // True once request_stop() has been called (Ctrl-C).
        bool stop_requested() const
        {
            return stop_.load();
        }

        // --- exposed for tests ------------------------------------------------------

        // One request: the session's bars that are complete by `now`, closed after the run
        // started, and not handed over before. Oldest first.
        Result<std::vector<hft_system::OhlcvBar>> poll(Instant now);

        // When the next bar is due to be complete and settled.
        Instant next_expected_completion() const;

        static hft_system::OhlcvBar to_ohlcv(const DecimalBar& bar);

        // Turns running-total volumes into per-bar volumes, in place. `bars` must be sorted by
        // start. The first bar of each day keeps its total, which includes the pre-open
        // auction. A total that goes down within a day means the data is not cumulative after
        // all, and is an error rather than a guess.
        static Status to_per_bar_volume(std::vector<DecimalBar>& bars);

    private:
        Result<std::vector<DecimalBar>> fetch(Instant from,
                                              Instant to);
        bool                            in_session(const DecimalBar& bar) const;
        Instant settled_at(const DecimalBar& bar) const;  // the bar's end plus the settle delay
        void    wait_until(Instant target);

        std::shared_ptr<GrowwDataClient> client_;
        std::shared_ptr<IClock>          clock_;
        Settings                         settings_;
        Sleeper                          sleep_;
        Notifier                         notify_;

        Instant started_at_;
        IstDate session_date_;
        Instant session_open_;
        Instant session_close_;

        std::vector<hft_system::OhlcvBar> history_;
        std::optional<Instant>
            last_start_;  // the newest bar dealt with: handed over, or skipped as past
        std::optional<std::chrono::steady_clock::time_point> last_request_;
        std::atomic<bool>                                    stop_{false};
        bool                                                 finished_             = false;
        int                                                  consecutive_failures_ = 0;
        std::optional<Error>                                 failure_;
    };

}  // namespace hft_system::live

#endif  // HFT_SYSTEM_LIVE_GROWWBARSOURCE_H
