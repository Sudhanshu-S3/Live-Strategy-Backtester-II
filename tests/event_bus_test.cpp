#include <gtest/gtest.h>
#include <atomic>
#include <chrono>
#include <memory>
#include <thread>
#include <vector>

#include "core/EventBus.h"
#include "core/Log.h"
#include "events/Event.h"

using namespace hft_system;
using namespace std::chrono_literals;

class EventBusTest : public ::testing::Test
{
protected:
    void SetUp() override { Log::init(); }
    void TearDown() override { Log::shutdown(); }
};

// Publishers keep publishing while stop() runs. This is the window in which the old dispatch loop
// read event_queue_.empty() without holding queue_mutex_ (a data race; run this test under a race
// detector to see it). Functionally: stop() must return, and every event published before stop()
// was called must have been delivered (stop drains the queue).
TEST_F(EventBusTest, StopWhilePublishingDrainsEverythingPublishedBeforeStop)
{
    auto bus = std::make_shared<EventBus>();
    std::atomic<long> delivered{0};
    std::atomic<bool> stopping{false};
    std::atomic<int> slow_calls{0};
    bus->subscribe(EventType::MARKET, [&](const Event &)
                   {
        delivered.fetch_add(1, std::memory_order_relaxed);
        // After stop() has been called, slow the first few handler calls down so that publishers
        // push while the dispatch thread is outside the queue lock (widens the racy window).
        if (stopping.load() && slow_calls.fetch_add(1) < 50)
            std::this_thread::sleep_for(200us); });
    bus->start();

    constexpr int kPublishers = 2;
    constexpr long kMaxPerPublisher = 20000;
    std::atomic<long> published{0};
    std::atomic<bool> quit{false};
    std::vector<std::thread> publishers;
    for (int p = 0; p < kPublishers; ++p)
        publishers.emplace_back([&]
                                {
            for (long i = 0; i < kMaxPerPublisher && !quit.load(); ++i)
            {
                bus->publish(std::make_shared<MarketEvent>("SYM", 1.0));
                published.fetch_add(1);
            } });

    while (published.load() < 2000)
        std::this_thread::yield();
    const long published_before_stop = published.load();
    stopping.store(true);
    bus->stop(); // publishers are still running here
    quit.store(true);
    for (auto &t : publishers)
        t.join();

    EXPECT_GE(delivered.load(), published_before_stop);
    EXPECT_LE(delivered.load(), published.load());
}
