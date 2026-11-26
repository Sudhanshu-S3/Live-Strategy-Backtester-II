#include "../../include/analytics/MLModelManager.h"

#include <random>

#include "../../include/core/Log.h"

namespace hft_system
{

    MLModelManager::MLModelManager(std::shared_ptr<EventBus> event_bus,
                                   std::string               name,
                                   const MLConfig&           config)
        : Component(event_bus,
                    std::move(name))
        , config_(config)
        , rng_(config.seed)
    {
    }

    void MLModelManager::start()
    {
        // In a real system, you would load a model from the path (e.g., TensorFlow, PyTorch)
        if (!config_.model_path.empty())
        {
            Log::get_logger()->info("{}: Loading ML model from {}", name_, config_.model_path);
            model_loaded_ = true;
        }
        Log::get_logger()->info("{} started.", name_);
    }

    void MLModelManager::stop()
    {
        Log::get_logger()->info("{} stopped.", name_);
    }

    // This is a placeholder for a real model inference call.
    double MLModelManager::get_trade_confidence(const std::string& symbol)
    {
        if (!config_.enabled || !model_loaded_)
        {
            return 1.0;  // Default confidence if no model is loaded
        }
        // Simulate a model prediction: a confidence between 0.5 and 1.0.
        // Fix: draw from one generator seeded from the config. The old code seeded a new generator
        // from std::random_device on every call, so position sizes (and every backtest result)
        // changed from run to run.
        return confidence_(rng_);
    }

}  // namespace hft_system