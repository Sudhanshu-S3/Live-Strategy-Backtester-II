#include "../../include/utils/PerformanceMonitor.h"

namespace hft_system
{

    TimerGuard::TimerGuard(const std::string&  name,
                           PerformanceMonitor& pm)
        : name_(name)
        , perf_monitor_(pm)
        , start_(std::chrono::steady_clock::now())
    {
    }

    TimerGuard::~TimerGuard()
    {
        perf_monitor_.record_metric(name_,
                                    std::chrono::duration_cast<std::chrono::nanoseconds>(
                                        std::chrono::steady_clock::now() - start_)
                                        .count());
    }

}  // namespace hft_system
