#ifndef HFT_SYSTEM_DONCHIANBREAKOUTSTRATEGY_H
#define HFT_SYSTEM_DONCHIANBREAKOUTSTRATEGY_H

#include <deque>
#include <optional>
#include <string>

#include "Strategy.h"

namespace hft_system
{

    // Donchian channel breakout: the long-only core of the Turtle Traders' System 1
    // (Richard Dennis and William Eckhardt, 1983; rules published in Curtis Faith,
    // "Way of the Turtle", 2007). A trend-following system for daily OHLCV bars.
    //
    // On each completed bar:
    //  - Flat: BUY when the close breaks above the highest high of the previous
    //    `entry_lookback` bars. If `volume_multiple` > 0, the bar's volume must also be at
    //    least that multiple of the average volume over the same bars.
    //  - Long: SELL when the close falls below the lowest low of the previous `exit_lookback`
    //    bars, or below the protective stop fixed at entry:
    //    entry close - `atr_stop_multiple` x ATR. A multiple of 0 disables the stop.
    //
    // ATR is Wilder's Average True Range over `atr_length` bars. The channels exclude the
    // current bar, so a bar can only break out of a range that existed before it.
    //
    // Deliberate differences from the original Turtle rules:
    //  - Breakouts are confirmed on the close rather than on an intraday touch of the channel,
    //    because the engine sees completed bars. Pair with execution.fill_at = "next_open".
    //  - Long only; the Turtles also traded short.
    //  - No pyramiding (adding units every 1/2 N) and no "skip after a winning breakout" filter.
    //  - The stop is measured from the signal bar's close, since strategies do not see fills.
    class DonchianBreakoutStrategy : public Strategy
    {
    public:
        // Throws std::invalid_argument for a lookback or ATR length below 1, or a negative
        // multiple: a backtest must run the rules that were configured, not a silently
        // corrected version of them.
        DonchianBreakoutStrategy(std::string symbol,
                                 int         entry_lookback,
                                 int         exit_lookback,
                                 int         atr_length,
                                 double      atr_stop_multiple,
                                 double      volume_multiple);

        std::unique_ptr<SignalEvent> calculate_signal(const MarketEvent& event) override;

        // Builds the channels and the ATR from a bar without evaluating the rules, so history can
        // never put the strategy in a position the engine did not take.
        void warm_up(const MarketEvent& event) override;

        bool in_position() const
        {
            return in_position_;
        }

        bool atr_ready() const
        {
            return tr_count_ >= atr_length_;
        }

        double atr() const
        {
            return atr_;
        }

        double stop_price() const
        {
            return stop_price_;
        }

    private:
        struct Bar
        {
            double high;
            double low;
            double close;
            double volume;
        };

        // The bar if it is ours and could be real; nullopt (with a warning if malformed) otherwise.
        std::optional<Bar>           accept(const MarketEvent& event) const;
        void                         update_atr(const Bar& bar);
        void                         remember(const Bar& bar);
        std::unique_ptr<SignalEvent> evaluate(const Bar& bar);

        std::string symbol_;
        int         entry_lookback_;
        int         exit_lookback_;
        int         atr_length_;
        double      atr_stop_multiple_;
        double      volume_multiple_;

        // Completed bars before the current one, oldest first, at most max(entry, exit) long.
        std::deque<Bar> history_;

        // Wilder ATR state.
        bool   have_prev_close_ = false;
        double prev_close_      = 0.0;
        int    tr_count_        = 0;
        double tr_sum_          = 0.0;
        double atr_             = 0.0;

        bool   in_position_ = false;
        double stop_price_  = 0.0;
    };

}  // namespace hft_system

#endif  // HFT_SYSTEM_DONCHIANBREAKOUTSTRATEGY_H
