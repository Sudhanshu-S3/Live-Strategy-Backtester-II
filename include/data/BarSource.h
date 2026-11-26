#ifndef HFT_SYSTEM_BARSOURCE_H
#define HFT_SYSTEM_BARSOURCE_H

#include <string>
#include <vector>

namespace hft_system
{

    // A completed OHLCV bar handed to the engine from outside it.
    //
    // Prices and volume are decimal text, exactly as a CSV row holds them, and the engine
    // converts them exactly as it converts a CSV row. That is what makes a recorded stream
    // replay to the same numbers, bit for bit.
    struct OhlcvBar
    {
        long long   start_epoch_seconds = 0;
        std::string label;  // for logs only, e.g. "2026-09-29 09:20 IST"
        std::string open;
        std::string high;
        std::string low;
        std::string close;
        std::string volume;
    };

    // Where a streamed run's bars come from: a live feed, or anything else that produces bars
    // over time. The engine defines this interface and never depends on an implementation, so
    // a feed can live outside the engine (the Groww one lives with the bot).
    class BarSource
    {
    public:
        virtual ~BarSource() = default;

        // Bars that completed before the run started, oldest first. Strategies build their
        // indicators on them; nothing is traded, valued or reported on them.
        virtual std::vector<OhlcvBar> history() = 0;

        // Blocks until more bars have completed, then returns them oldest first. An empty result
        // means the source is finished: the session ended, stop was requested, or it failed.
        virtual std::vector<OhlcvBar> next() = 0;

        // Makes a blocked next() return promptly. Must be safe to call from any thread,
        // including a signal handler.
        virtual void request_stop() = 0;
    };

}  // namespace hft_system

#endif  // HFT_SYSTEM_BARSOURCE_H
