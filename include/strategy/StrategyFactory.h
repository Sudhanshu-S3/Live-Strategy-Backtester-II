#ifndef HFT_SYSTEM_STRATEGYFACTORY_H
#define HFT_SYSTEM_STRATEGYFACTORY_H

#include <memory>

#include "../config/Config.h"
#include "Strategy.h"

namespace hft_system
{

    // Builds a strategy from its config entry. Throws std::invalid_argument for a name it does
    // not know: a misspelt name must stop a run, not leave one that silently trades nothing.
    std::unique_ptr<Strategy> make_strategy(const StrategyConfig& config);

}  // namespace hft_system

#endif  // HFT_SYSTEM_STRATEGYFACTORY_H
