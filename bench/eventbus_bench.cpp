// EventBus throughput and latency benchmark (replaces tests/performance_test.cpp, which timed a
// thread spawn; see Notes/resumedetails.md §3.2).
//
// What is measured
//   - N MARKET events are published by one producer thread (pinned to --producer-cpu) and
//   dispatched
//     by the EventBus thread (pinned to --consumer-cpu) to two subscribers, registered the same way
//     StrategyManager and RiskManager register theirs: std::bind of a member function.
//   - Throughput = N / (time just before the first publish -> time the last subscriber of the last
//     event returns), steady_clock.
//   - Latency of each event = (steady_clock at entry of the first subscriber) - (steady_clock just
//     before publish()), stored in a preallocated slot per event. Reported as nearest-rank
//     p50/p99/p99.9/max over all N events.
//   - The run aborts (exit 1) unless exactly N events were dispatched in the timed region, each
//   once.
//
// Modes
//   --mode flood : publish as fast as possible. Gives the throughput. Latency here is mostly time
//                  spent waiting in the queue behind earlier events (the queue is unbounded).
//   --mode paced : publish at --rate events/s (busy-wait pacing). Gives latency at a fixed offered
//   load.
//
// Build with -DHFT_INSTRUMENTATION=OFF so PerformanceMonitor is compiled out of EventBus.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "core/EventBus.h"
#include "core/Log.h"
#include "events/Event.h"
#include "utils/CpuAffinity.h"
#include "utils/PerformanceMonitor.h"

using namespace hft_system;
using namespace std::placeholders;

namespace
{
    inline int64_t now_ns()
    {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(
                   std::chrono::steady_clock::now().time_since_epoch())
            .count();
    }

    struct BenchEvent : MarketEvent
    {
        explicit BenchEvent(uint64_t s)
            : MarketEvent("BTCUSDT",
                          100.0 + static_cast<double>(s & 7))
            , seq(s)
        {
        }

        uint64_t seq;
        int64_t  publish_ns = 0;
    };

    // Subscriber 1: records publish -> entry latency.
    struct LatencyProbe
    {
        std::vector<int64_t> latency_ns;
        uint64_t             calls = 0;

        void on_market(const Event& e)
        {
            const int64_t entry = now_ns();
            const auto&   ev    = static_cast<const BenchEvent&>(e);
            latency_ns[ev.seq]  = entry - ev.publish_ns;
            ++calls;
        }
    };

    // Subscriber 2: a little work, counts, and marks the return of the last event.
    struct Sink
    {
        double            price_sum      = 0.0;
        uint64_t          calls          = 0;
        uint64_t          target         = 0;
        int64_t           last_return_ns = 0;
        std::atomic<bool> done{false};

        void on_market(const Event& e)
        {
            price_sum += static_cast<const MarketEvent&>(e).price;
            if (++calls == target)
            {
                last_return_ns = now_ns();
                done.store(true, std::memory_order_release);
            }
        }
    };

    struct PassResult
    {
        uint64_t             events     = 0;
        int64_t              elapsed_ns = 0;
        std::vector<int64_t> sorted_latency;
    };

    int64_t nearest_rank(const std::vector<int64_t>& sorted,
                         double                      q)
    {
        size_t rank = static_cast<size_t>(std::ceil(q * static_cast<double>(sorted.size())));
        return sorted[std::max<size_t>(rank, 1) - 1];
    }

    PassResult run_pass(EventBus&     bus,
                        LatencyProbe& probe,
                        Sink&         sink,
                        uint64_t      n,
                        bool          paced,
                        double        rate)
    {
        probe.latency_ns.assign(n, -1);  // preallocated and touched before timing
        probe.calls = 0;
        sink.calls  = 0;
        sink.target = n;
        sink.done.store(false);
        const int64_t period_ns = paced ? static_cast<int64_t>(1e9 / rate) : 0;

        const int64_t t_first = now_ns();
        for (uint64_t i = 0; i < n; ++i)
        {
            auto ev = std::make_shared<BenchEvent>(i);
            if (paced)
            {
                while (now_ns() < t_first + static_cast<int64_t>(i) * period_ns)
                {
                }
            }
            ev->publish_ns = now_ns();
            bus.publish(std::move(ev));
        }
        while (!sink.done.load(std::memory_order_acquire))
        {
        }

        PassResult r;
        r.events                      = n;
        r.elapsed_ns                  = sink.last_return_ns - t_first;
        // Exactly N dispatched in the timed region, each event exactly once.
        const bool every_slot_written = std::none_of(
            probe.latency_ns.begin(), probe.latency_ns.end(), [](int64_t v) { return v < 0; });
        if (probe.calls != n || sink.calls != n || !every_slot_written)
        {
            std::fprintf(
                stderr,
                "FAIL: expected %llu dispatches, probe=%llu sink=%llu every_slot_written=%d\n",
                (unsigned long long) n,
                (unsigned long long) probe.calls,
                (unsigned long long) sink.calls,
                every_slot_written);
            std::exit(1);
        }
        r.sorted_latency = probe.latency_ns;
        std::sort(r.sorted_latency.begin(), r.sorted_latency.end());
        return r;
    }
}  // namespace

int main(int    argc,
         char** argv)
{
    uint64_t    events = 1'000'000, warmup = 100'000;
    std::string mode = "flood", label = "run";
    double      rate         = 100'000;
    int         producer_cpu = 2, consumer_cpu = 4;
    for (int i = 1; i + 1 < argc; i += 2)
    {
        std::string flag = argv[i], value = argv[i + 1];
        if (flag == "--events")
        {
            events = std::strtoull(value.c_str(), nullptr, 10);
        }
        else if (flag == "--warmup")
        {
            warmup = std::strtoull(value.c_str(), nullptr, 10);
        }
        else if (flag == "--mode")
        {
            mode = value;
        }
        else if (flag == "--rate")
        {
            rate = std::atof(value.c_str());
        }
        else if (flag == "--producer-cpu")
        {
            producer_cpu = std::atoi(value.c_str());
        }
        else if (flag == "--consumer-cpu")
        {
            consumer_cpu = std::atoi(value.c_str());
        }
        else if (flag == "--label")
        {
            label = value;
        }
        else
        {
            std::fprintf(stderr, "unknown flag %s\n", flag.c_str());
            return 2;
        }
    }
    const bool paced = mode == "paced";

    Log::init();
    spdlog::set_level(spdlog::level::warn);

    // Producer = this thread, pinned explicitly; the consumer pins itself inside EventBus::start.
    if (!pin_current_thread_to_cpu(producer_cpu))
    {
        std::fprintf(stderr, "cannot pin producer to CPU %d\n", producer_cpu);
        return 2;
    }
    EventBus     bus;
    LatencyProbe probe;
    Sink         sink;
    bus.subscribe(EventType::MARKET, std::bind(&LatencyProbe::on_market, &probe, _1));
    bus.subscribe(EventType::MARKET, std::bind(&Sink::on_market, &sink, _1));
    bus.start(consumer_cpu);

    if (warmup > 0)
    {
        run_pass(
            bus, probe, sink, warmup, paced, rate);  // warms allocator, caches, branch predictors
    }
    PassResult r = run_pass(bus, probe, sink, events, paced, rate);
    bus.stop();

    const double seconds = static_cast<double>(r.elapsed_ns) / 1e9;
    std::printf(
        "RESULT label=%s mode=%s events=%llu rate_target=%.0f elapsed_ns=%lld throughput_eps=%.0f "
        "p50_ns=%lld p99_ns=%lld p999_ns=%lld max_ns=%lld producer_cpu=%d consumer_cpu=%d "
        "instrumentation=%d warmup=%llu\n",
        label.c_str(),
        mode.c_str(),
        (unsigned long long) r.events,
        paced ? rate : 0.0,
        (long long) r.elapsed_ns,
        static_cast<double>(r.events) / seconds,
        (long long) nearest_rank(r.sorted_latency, 0.50),
        (long long) nearest_rank(r.sorted_latency, 0.99),
        (long long) nearest_rank(r.sorted_latency, 0.999),
        (long long) r.sorted_latency.back(),
        producer_cpu,
        consumer_cpu,
        HFT_ENABLE_INSTRUMENTATION,
        (unsigned long long) warmup);
    Log::shutdown();
    return 0;
}
