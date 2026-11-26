#include "../../include/strategy/MovingAverageCrossStrategy.h"

#include "../../include/core/Log.h"
#include "../../include/utils/PerformanceMonitor.h"
#include "../../include/utils/Timer.h"

namespace hft_system
{

    MovingAverageCrossStrategy::MovingAverageCrossStrategy(std::string symbol,
                                                           int         short_window,
                                                           int         long_window)
        : symbol_(std::move(symbol))
        , short_window_(short_window > 0 ? short_window : 1)
        , long_window_(long_window > short_window_ ? long_window : short_window_ + 1)
    {
    }

    std::unique_ptr<SignalEvent> MovingAverageCrossStrategy::calculate_signal(
        const MarketEvent& event)
    {
        TIME_FUNCTION("MovingAverageCrossStrategy_calculate_signal");

        if (event.symbol != symbol_)
        {
            return nullptr;
        }

        const double price = event.close;

        // Push the new price into both rolling windows, evicting the oldest.
        short_prices_.push_back(price);
        short_sum_ += price;
        if (static_cast<int>(short_prices_.size()) > short_window_)
        {
            short_sum_ -= short_prices_.front();
            short_prices_.pop_front();
        }

        long_prices_.push_back(price);
        long_sum_ += price;
        if (static_cast<int>(long_prices_.size()) > long_window_)
        {
            long_sum_ -= long_prices_.front();
            long_prices_.pop_front();
        }

        // Wait until the long window is fully populated before trading.
        if (static_cast<int>(long_prices_.size()) < long_window_)
        {
            return nullptr;
        }

        const double short_sma = short_sum_ / short_prices_.size();
        const double long_sma  = long_sum_ / long_prices_.size();

        const int state = (short_sma > long_sma) ? 1 : -1;

        // First time we have a reading: record the state, don't trade yet.
        if (last_state_ == 0)
        {
            last_state_ = state;
            return nullptr;
        }

        // Only act on an actual crossover (state change).
        if (state == last_state_)
        {
            return nullptr;
        }

        last_state_ = state;

        if (state == 1)
        {
            Log::get_logger()->info(
                "MA-Cross {}: short SMA ({:.2f}) crossed ABOVE long SMA ({:.2f}) -> BUY",
                symbol_,
                short_sma,
                long_sma);
            return std::make_unique<SignalEvent>(symbol_, OrderDirection::BUY);
        }

        Log::get_logger()->info(
            "MA-Cross {}: short SMA ({:.2f}) crossed BELOW long SMA ({:.2f}) -> SELL",
            symbol_,
            short_sma,
            long_sma);
        return std::make_unique<SignalEvent>(symbol_, OrderDirection::SELL);
    }

}  // namespace hft_system
