#ifndef HFT_SYSTEM_RECORDEDBARSOURCE_H
#define HFT_SYSTEM_RECORDEDBARSOURCE_H

#include <atomic>
#include <cstddef>
#include <string>
#include <vector>

#include "BarSource.h"

namespace hft_system
{

    // Plays back a recorded session (the bar CSV a live run writes to data/sessions/) as if it
    // were arriving live: the first `warm_up_rows` rows are history, then one bar per next().
    // For running the bot over a real session when the market is closed, with no network.
    class RecordedBarSource : public BarSource
    {
    public:
        // Throws std::runtime_error if the file cannot be read or holds no bars.
        RecordedBarSource(const std::string& path,
                          std::size_t        warm_up_rows);

        // The usual split for a session recording: every row before the last row's IST date is
        // history, the last day is the session.
        static std::size_t rows_before_last_day(const std::string& path);

        std::vector<OhlcvBar> history() override;
        std::vector<OhlcvBar> next() override;

        void request_stop() override
        {
            stop_.store(true);
        }

        std::size_t size() const
        {
            return rows_.size();
        }

        const OhlcvBar& last_bar() const
        {
            return rows_.back();
        }

    private:
        static std::vector<OhlcvBar> read(const std::string& path);

        std::vector<OhlcvBar> rows_;
        std::size_t           warm_up_rows_;
        std::size_t           next_ = 0;
        std::atomic<bool>     stop_{false};
    };

    // "2026-09-28 09:15 IST" for an epoch second: IST is a fixed +05:30.
    std::string format_ist_minute(long long epoch_seconds);

}  // namespace hft_system

#endif  // HFT_SYSTEM_RECORDEDBARSOURCE_H
