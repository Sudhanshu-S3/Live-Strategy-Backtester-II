#include <gtest/gtest.h>

#include <atomic>
#include <cstdlib>
#include <memory>
#include <thread>
#include <vector>

#include "core/EventBus.h"
#include "core/Log.h"
#include "events/Event.h"

using namespace hft_system;

// Stress test meant to run under a race detector (-DHFT_SANITIZER=thread), and also run normally:
// several producer threads publish 1,000,000 MARKET events in total while the dispatch thread
// re-publishes a follow-up SIGNAL for every 1000th one (handlers publishing into the same queue, as
// Strategy -> Risk -> Execution do). Checks: every event delivered exactly once, and per-producer
// FIFO order. HFT_STRESS_EVENTS overrides the total (e.g. for slow tools like valgrind).
namespace
{
    struct StressEvent : MarketEvent
    {
        StressEvent(int  p,
                    long s)
            : MarketEvent("STRESS",
                          1.0)
            , producer(p)
            , seq(s)
        {
        }

        int  producer;
        long seq;
    };
}  // namespace

TEST(EventBusStressTest,
     MillionEventsFromFourProducersDeliveredOnceAndInOrder)
{
    Log::init();
    spdlog::set_level(spdlog::level::warn);
    long total = 1'000'000;
    if (const char* env = std::getenv("HFT_STRESS_EVENTS"))
    {
        total = std::atol(env);
    }
    constexpr int kProducers   = 4;
    const long    per_producer = total / kProducers;

    auto              bus = std::make_shared<EventBus>();
    std::vector<long> next_seq(kProducers, 0);  // only touched by the dispatch thread
    long              out_of_order = 0, market_seen = 0;
    std::atomic<long> signals_seen{0};
    bus->subscribe(
        EventType::MARKET,
        [&](const Event& e)
        {
            const auto& ev = static_cast<const StressEvent&>(e);
            if (ev.seq != next_seq[ev.producer])
            {
                ++out_of_order;
            }
            next_seq[ev.producer] = ev.seq + 1;
            ++market_seen;
            if (ev.seq % 1000 == 0)  // re-entrant publish from inside a handler
            {
                bus->publish(std::make_shared<SignalEvent>("STRESS", OrderDirection::BUY));
            }
        });
    bus->subscribe(EventType::SIGNAL,
                   [&](const Event&) { signals_seen.fetch_add(1, std::memory_order_relaxed); });
    bus->start();

    std::vector<std::thread> producers;
    for (int p = 0; p < kProducers; ++p)
    {
        producers.emplace_back(
            [&, p]
            {
                for (long s = 0; s < per_producer; ++s)
                {
                    bus->publish(std::make_shared<StressEvent>(p, s));
                }
            });
    }
    for (auto& t : producers)
    {
        t.join();
    }
    bus->wait_until_idle();
    bus->stop();

    EXPECT_EQ(market_seen, per_producer * kProducers);
    EXPECT_EQ(out_of_order, 0);
    EXPECT_EQ(signals_seen.load(), kProducers * ((per_producer + 999) / 1000));
    Log::shutdown();
}
