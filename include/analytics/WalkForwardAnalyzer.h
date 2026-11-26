#ifndef HFT_SYSTEM_WALKFORWARDANALYZER_H
#define HFT_SYSTEM_WALKFORWARDANALYZER_H

#include <string>
#include <vector>

#include "../config/Config.h"

namespace hft_system
{

    class WalkForwardAnalyzer
    {
    public:
        WalkForwardAnalyzer(Config config);
        void run();

    private:
        Config              base_config_;
        std::vector<double> out_of_sample_returns_;
    };

}  // namespace hft_system
#endif  // HFT_SYSTEM_WALKFORWARDANALYZER_H