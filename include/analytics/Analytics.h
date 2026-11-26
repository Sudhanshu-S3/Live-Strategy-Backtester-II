#ifndef HFT_SYSTEM_ANALYTICS_H
#define HFT_SYSTEM_ANALYTICS_H

#include <list>
#include <map>
#include <string>
#include <vector>

#include "../config/Config.h"
#include "../core/Component.h"
#include "../core/DataTypes.h"

namespace hft_system
{

    class Analytics : public Component
    {
    public:
        Analytics(std::shared_ptr<EventBus> event_bus,
                  std::string               name,
                  const AnalyticsConfig&    config);

        void start() override;
        void stop() override;

        // This now returns a map of key-value metrics.
        std::map<std::string,
                 double>
        generate_report(const std::list<Trade>& trade_log);

    private:
        void                on_portfolio_update(const Event& event);
        double              bars_per_year_ = 0.0;
        AnalyticsConfig     config_;
        std::vector<double> equity_curve_;
    };

}  // namespace hft_system
#endif  // HFT_SYSTEM_ANALYTICS_H