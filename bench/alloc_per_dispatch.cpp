// Heap allocations per EventBus publish and per dispatch, counted by replacing global operator new.
//
// Same two MARKET subscribers as eventbus_bench (std::bind of member functions, like
// StrategyManager and RiskManager). Each count is taken twice, with N1 and N2 events, and the
// per-event figure is (count(N2) - count(N1)) / (N2 - N1), which cancels one-off costs (logging,
// thread start, first growth of containers).
//   publish side : N MarketEvents created with make_shared and published while the bus is stopped.
//   dispatch side: the bus is then started and drains those N events.
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>
#include <new>
#include <string>

#include "core/EventBus.h"
#include "core/Log.h"
#include "events/Event.h"
#include "utils/PerformanceMonitor.h"

// ---- global allocation counter (every operator new in the process) ----
static std::atomic<long long> g_allocs{0};

void* operator new(std::size_t n)
{
    g_allocs.fetch_add(1, std::memory_order_relaxed);
    if (void* p = std::malloc(n ? n : 1))
    {
        return p;
    }
    throw std::bad_alloc();
}

void* operator new[](std::size_t n)
{
    return operator new(n);
}

void operator delete(void* p) noexcept
{
    std::free(p);
}

void operator delete(void* p,
                     std::size_t) noexcept
{
    std::free(p);
}

void operator delete[](void* p) noexcept
{
    std::free(p);
}

void operator delete[](void* p,
                       std::size_t) noexcept
{
    std::free(p);
}

using namespace hft_system;
using namespace std::placeholders;

namespace
{
    struct Counter
    {
        long long         calls  = 0;
        long long         target = 0;
        std::atomic<bool> done{false};

        void on_market(const Event&)
        {
            if (++calls == target)
            {
                done.store(true, std::memory_order_release);
            }
        }

        void on_market_2(const Event&) {}
    };

    struct Counts
    {
        long long publish;
        long long dispatch;
    };

    Counts measure(long long n)
    {
        PerformanceMonitor::get_instance()
            .reset();  // with instrumentation on, count its vector growth too
        EventBus bus;
        Counter  c;
        c.target = n;
        bus.subscribe(EventType::MARKET, std::bind(&Counter::on_market, &c, _1));
        bus.subscribe(EventType::MARKET, std::bind(&Counter::on_market_2, &c, _1));

        const long long a0 = g_allocs.load();
        for (long long i = 0; i < n; ++i)
        {
            bus.publish(std::make_shared<MarketEvent>("BTCUSDT", 100.0));
        }
        const long long a1 = g_allocs.load();
        bus.start();
        while (!c.done.load(std::memory_order_acquire))
        {
        }
        const long long a2 = g_allocs.load();
        bus.stop();
        return {a1 - a0, a2 - a1};
    }
}  // namespace

int main(int    argc,
         char** argv)
{
    std::string label = "run";
    for (int i = 1; i + 1 < argc; i += 2)
    {
        if (std::string(argv[i]) == "--label")
        {
            label = argv[i + 1];
        }
    }
    Log::init();
    spdlog::set_level(spdlog::level::warn);
    const long long n1 = 10'000, n2 = 100'000;
    measure(1000);  // warm-up: first-touch costs (spdlog, thread-local storage, ...)
    const Counts c1 = measure(n1);
    const Counts c2 = measure(n2);
    std::printf(
        "ALLOCS label=%s instrumentation=%d n1=%lld publish=%lld dispatch=%lld n2=%lld "
        "publish=%lld dispatch=%lld "
        "per_publish=%.3f per_dispatch=%.3f\n",
        label.c_str(),
        HFT_ENABLE_INSTRUMENTATION,
        n1,
        c1.publish,
        c1.dispatch,
        n2,
        c2.publish,
        c2.dispatch,
        double(c2.publish - c1.publish) / double(n2 - n1),
        double(c2.dispatch - c1.dispatch) / double(n2 - n1));
    Log::shutdown();
    return 0;
}
