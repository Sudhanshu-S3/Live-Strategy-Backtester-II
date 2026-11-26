#include "../../include/strategy/SignalEngine.h"

#include "../../include/strategy/StrategyFactory.h"

namespace hft_system
{

    SignalEngine::SignalEngine(const std::vector<StrategyConfig>& strategies)
    {
        for (const StrategyConfig& config : strategies)
        {
            strategies_.push_back(make_strategy(config));
        }
    }

    void SignalEngine::warm_up(const MarketEvent& bar)
    {
        for (auto& strategy : strategies_)
        {
            strategy->warm_up(bar);
        }
    }

    std::vector<Signal> SignalEngine::on_bar(const MarketEvent& bar)
    {
        std::vector<Signal> signals;
        for (auto& strategy : strategies_)
        {
            if (auto signal = strategy->calculate_signal(bar))
            {
                signals.push_back({signal->symbol, signal->direction});
            }
        }
        return signals;
    }

}  // namespace hft_system
