#ifndef HFT_SYSTEM_SIGNALENGINE_H
#define HFT_SYSTEM_SIGNALENGINE_H

#include <memory>
#include <string>
#include <vector>

#include "../config/Config.h"
#include "Strategy.h"

namespace hft_system
{

    struct Signal
    {
        std::string    symbol;
        OrderDirection side;
    };

    // The backtester's signal side, for anything outside the engine that trades: hand it each
    // completed bar, and it answers with what the strategies say. That is all it does. It sizes
    // nothing, places nothing, tracks nothing and holds no money: those are the bot's job.
    //
    // The strategies are the same classes, built the same way, as in a backtest, so a signal here
    // is the signal the backtester would have given on the same bars.
    class SignalEngine
    {
    public:
        // Throws std::invalid_argument for an unknown strategy name or bad parameters.
        explicit SignalEngine(const std::vector<StrategyConfig>& strategies);

        // A bar from before the session: builds indicators, never signals.
        void warm_up(const MarketEvent& bar);

        // A completed bar: the signals it produces, possibly none.
        std::vector<Signal> on_bar(const MarketEvent& bar);

    private:
        std::vector<std::unique_ptr<Strategy>> strategies_;
    };

}  // namespace hft_system

#endif  // HFT_SYSTEM_SIGNALENGINE_H
