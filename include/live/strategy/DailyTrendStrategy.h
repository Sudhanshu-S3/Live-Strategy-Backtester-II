#ifndef HFT_SYSTEM_LIVE_DAILYTRENDSTRATEGY_H
#define HFT_SYSTEM_LIVE_DAILYTRENDSTRATEGY_H

#include <string>
#include <vector>

#include "../broker/BrokerTypes.h"
#include "../core/Money.h"
#include "../core/Result.h"

namespace hft_system::live
{

    enum class TrendSignal
    {
        ENTER_LONG,  // not holding, and the trend says be long
        STAY_LONG,   // holding, and the trend still says be long
        EXIT_LONG,   // holding, and the trend says get out
        STAY_FLAT    // not holding, and the trend does not say be long
    };

    const char* to_string(TrendSignal signal);

    // True when the signal calls for an order to be placed.
    bool requires_order(TrendSignal signal);

    struct TrendDecision
    {
        TrendSignal signal = TrendSignal::STAY_FLAT;

        // The bar the decision was made from: the most recent *completed* daily bar.
        IstDate as_of{};
        Paise   previous_close;
        Paise   sma;
        int     sma_length     = 0;
        int     bars_available = 0;

        // Plain-English account of why, for the decision log and the Telegram summary.
        std::string reason;

        Side order_side() const
        {
            return signal == TrendSignal::ENTER_LONG ? Side::BUY : Side::SELL;
        }
    };

    // The first strategy: a daily trend filter on one liquid NSE instrument.
    //
    // Hold when the previous completed close is above SMA(N); exit when it is below.
    // This is here to validate the pipeline end to end, not because it is an edge.
    //
    // Two properties matter more than the rule itself:
    //
    //  1. No look-ahead. It is given only completed bars and uses only their closes. The
    //     most recent bar it sees is the *previous* session's, never a partial bar for
    //     today. There is no representation of a partial bar anywhere in `Bar`, so today's
    //     in-progress price cannot reach this code even by mistake.
    //
    //  2. Integer arithmetic throughout. The SMA is a sum of paise divided by a count, with
    //     an explicit rounding mode, so the comparison against the close is exact and
    //     reproducible rather than dependent on floating point.
    class DailyTrendStrategy
    {
    public:
        explicit DailyTrendStrategy(int sma_length);

        // `completed_bars` must be completed daily bars in ascending date order. A series
        // that is out of order, or contains a duplicate date, is rejected rather than used:
        // a reversed series would invert every signal silently.
        //
        // Fails with STALE_DATA when there are fewer than sma_length bars, since an SMA over
        // a short window is a different indicator, not a warm-up approximation.
        Result<TrendDecision> evaluate(const std::vector<Bar>& completed_bars,
                                       bool                    currently_holding) const;

        int sma_length() const
        {
            return sma_length_;
        }

    private:
        int sma_length_;
    };

}  // namespace hft_system::live

#endif  // HFT_SYSTEM_LIVE_DAILYTRENDSTRATEGY_H
