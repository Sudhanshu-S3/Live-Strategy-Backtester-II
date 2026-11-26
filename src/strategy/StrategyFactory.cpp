#include "../../include/strategy/StrategyFactory.h"

#include <stdexcept>

#include "../../include/strategy/DonchianBreakoutStrategy.h"
#include "../../include/strategy/MovingAverageCrossStrategy.h"
#include "../../include/strategy/OrderBookImbalanceStrategy.h"

namespace hft_system
{

    std::unique_ptr<Strategy> make_strategy(const StrategyConfig& sc)
    {
        if (sc.name == "ORDER_BOOK_IMBALANCE")
        {
            return std::make_unique<OrderBookImbalanceStrategy>(
                sc.symbol, sc.params.lookback_levels, sc.params.imbalance_threshold);
        }
        if (sc.name == "MOVING_AVERAGE_CROSS")
        {
            return std::make_unique<MovingAverageCrossStrategy>(
                sc.symbol, sc.params.short_window, sc.params.long_window);
        }
        if (sc.name == "DONCHIAN_BREAKOUT")
        {
            return std::make_unique<DonchianBreakoutStrategy>(sc.symbol,
                                                              sc.params.entry_lookback,
                                                              sc.params.exit_lookback,
                                                              sc.params.atr_length,
                                                              sc.params.atr_stop_multiple,
                                                              sc.params.volume_multiple);
        }
        throw std::invalid_argument("unknown strategy name '" + sc.name + "'");
    }

}  // namespace hft_system
