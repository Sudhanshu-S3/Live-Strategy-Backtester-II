#ifndef HFT_SYSTEM_MOVINGAVERAGECROSSSTRATEGY_H
#define HFT_SYSTEM_MOVINGAVERAGECROSSSTRATEGY_H

#include <deque>
#include <string>

#include "Strategy.h"

namespace hft_system
{

    // Classic Simple-Moving-Average crossover strategy.
    //
    // Maintains a short and a long rolling average of the bar close price.
    //  - When the short SMA crosses ABOVE the long SMA -> bullish -> BUY.
    //  - When the short SMA crosses BELOW the long SMA -> bearish -> SELL.
    // A signal is only emitted on the bar where the crossover actually happens,
    // so it does not spam an order on every tick.
    class MovingAverageCrossStrategy : public Strategy
    {
    public:
        MovingAverageCrossStrategy(std::string symbol,
                                   int         short_window,
                                   int         long_window);

        std::unique_ptr<SignalEvent> calculate_signal(const MarketEvent& event) override;

    private:
        std::string symbol_;
        int         short_window_;
        int         long_window_;

        std::deque<double> short_prices_;
        std::deque<double> long_prices_;
        double             short_sum_ = 0.0;
        double             long_sum_  = 0.0;

        // -1 = short below long, +1 = short above long, 0 = not yet established.
        int last_state_ = 0;
    };

}  // namespace hft_system

#endif  // HFT_SYSTEM_MOVINGAVERAGECROSSSTRATEGY_H
