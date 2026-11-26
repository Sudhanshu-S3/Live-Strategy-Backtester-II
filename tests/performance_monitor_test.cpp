#include <gtest/gtest.h>

#include <string>

#include "utils/PerformanceMonitor.h"

using namespace hft_system;

namespace
{
    void timed_function()
    {
        TIME_FUNCTION("PerformanceMonitorTest_timed_function");
    }
}  // namespace

TEST(PerformanceMonitorTest,
     TimeFunctionRecordsOneSampleForEachCall)
{
#if HFT_ENABLE_INSTRUMENTATION
    PerformanceMonitor::get_instance().reset();
    for (int i = 0; i < 3; ++i)
    {
        timed_function();
    }
    auto stats = PerformanceMonitor::get_instance().get_statistics();
    ASSERT_TRUE(stats.count("PerformanceMonitorTest_timed_function"));
    EXPECT_EQ(stats.at("PerformanceMonitorTest_timed_function").at("count"), 3.0);
    EXPECT_GE(stats.at("PerformanceMonitorTest_timed_function").at("min_ns"), 0.0);
#else
    timed_function();  // compiles to nothing
    GTEST_SKIP() << "built with HFT_INSTRUMENTATION=OFF";
#endif
}
