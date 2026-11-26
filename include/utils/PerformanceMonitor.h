#pragma once

#include <algorithm>
#include <chrono>
#include <map>
#include <memory>
#include <mutex>
#include <numeric>
#include <string>
#include <vector>

namespace hft_system
{
    // Forward declare Timer class
    class Timer;

    class PerformanceMonitor
    {
    public:
        static PerformanceMonitor& get_instance()
        {
            static PerformanceMonitor instance;
            return instance;
        }

        void record_metric(const std::string& name,
                           int64_t            nanoseconds)
        {
            std::lock_guard<std::mutex> lock(metrics_mutex_);
            metrics_[name].push_back(nanoseconds);
        }

        std::map<std::string,
                 std::map<std::string,
                          double>>
        get_statistics() const
        {
            std::lock_guard<std::mutex>                          lock(metrics_mutex_);
            std::map<std::string, std::map<std::string, double>> results;

            for (const auto& [name, measurements] : metrics_)
            {
                if (measurements.empty())
                {
                    continue;
                }

                auto& stats = results[name];

                // Calculate min/max/avg
                int64_t min_time = *std::min_element(measurements.begin(), measurements.end());
                int64_t max_time = *std::max_element(measurements.begin(), measurements.end());
                int64_t total_time =
                    std::accumulate(measurements.begin(), measurements.end(), int64_t(0));
                double avg_time = static_cast<double>(total_time) / measurements.size();

                stats["min_ns"] = min_time;
                stats["max_ns"] = max_time;
                stats["avg_ns"] = avg_time;
                stats["count"]  = measurements.size();

                // Calculate percentiles (90th, 95th, 99th)
                if (measurements.size() > 1)
                {
                    std::vector<int64_t> sorted_measurements = measurements;
                    std::sort(sorted_measurements.begin(), sorted_measurements.end());

                    size_t p90_idx = static_cast<size_t>(measurements.size() * 0.9);
                    size_t p95_idx = static_cast<size_t>(measurements.size() * 0.95);
                    size_t p99_idx = static_cast<size_t>(measurements.size() * 0.99);

                    stats["p90_ns"] = sorted_measurements[p90_idx];
                    stats["p95_ns"] = sorted_measurements[p95_idx];
                    stats["p99_ns"] = sorted_measurements[p99_idx];
                }
            }

            return results;
        }

        void reset()
        {
            std::lock_guard<std::mutex> lock(metrics_mutex_);
            metrics_.clear();
        }

    private:
        PerformanceMonitor()  = default;
        ~PerformanceMonitor() = default;

        mutable std::mutex                          metrics_mutex_;
        std::map<std::string, std::vector<int64_t>> metrics_;
    };

    // TimerGuard records the time from its construction to its destruction under `name`.
    // Optimization: it keeps a reference to the name instead of copying it, and TIME_FUNCTION
    // passes a function-local static, so timing a call allocates nothing (the old macro built the
    // name string up to 3 times per call: Timer's name, a temporary, and TimerGuard's copy).
    class TimerGuard
    {
    public:
        TimerGuard(const std::string&  name,
                   PerformanceMonitor& pm);
        ~TimerGuard();

    private:
        const std::string&                    name_;  // must outlive the guard
        PerformanceMonitor&                   perf_monitor_;
        std::chrono::steady_clock::time_point start_;
    };

}  // namespace hft_system

// Instrumentation can be compiled out (CMake option HFT_INSTRUMENTATION=OFF), so a benchmark can
// measure the code without the measuring code: TIME_FUNCTION and the EventBus per-dispatch metric
// then expand to nothing.
#ifndef HFT_ENABLE_INSTRUMENTATION
    #define HFT_ENABLE_INSTRUMENTATION 1
#endif

// Helper macro for timing functions and recording metrics
#if HFT_ENABLE_INSTRUMENTATION
    #define TIME_FUNCTION(name_str)                                 \
        static const std::string hft_time_function_name_(name_str); \
        hft_system::TimerGuard   hft_time_function_guard_(          \
            hft_time_function_name_, hft_system::PerformanceMonitor::get_instance())
#else
    #define TIME_FUNCTION(name_str) ((void) 0)
#endif