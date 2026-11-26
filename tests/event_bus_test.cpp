#include <gtest/gtest.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <future>
#include <memory>
#include <thread>
#include <vector>

#include "core/EventBus.h"
#include "core/Log.h"
#include "events/Event.h"
#include "utils/CpuAffinity.h"

using namespace hft_system;
using namespace std::chrono_literals;

class EventBusTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        Log::init();
    }

    void TearDown() override
    {
        Log::shutdown();
    }
};

// Runs `producer_body` on a fresh thread pinned to `producer_cpu` (so the gtest main thread's
// affinity is left alone) and returns the CPUs the dispatch thread was allowed to run on.
static std::vector<int> dispatch_thread_cpus(int               producer_cpu,
                                             int               dispatch_cpu,
                                             std::vector<int>* producer_cpus)
{
    std::promise<std::vector<int>> seen;
    auto                           bus = std::make_shared<EventBus>();
    bus->subscribe(EventType::MARKET,
                   [&](const Event&) { seen.set_value(current_thread_allowed_cpus()); });
    std::thread producer(
        [&]
        {
            pin_current_thread_to_cpu(producer_cpu);
            *producer_cpus = current_thread_allowed_cpus();
            bus->start(dispatch_cpu);  // the dispatch thread is created by the pinned producer
            bus->publish(std::make_shared<MarketEvent>("SYM", 1.0));
        });
    producer.join();
    auto cpus = seen.get_future().get();
    bus->stop();
    return cpus;
}

// This is why the old benchmark measured a single core: pin the producer, then spawn the
// consumer, and the consumer inherits the producer's one-CPU mask.
TEST_F(EventBusTest,
       UnpinnedDispatchThreadInheritsTheCreatorsCpu)
{
    if (sysconf(_SC_NPROCESSORS_ONLN) < 5)
    {
        GTEST_SKIP() << "needs CPUs 2 and 4";
    }
    std::vector<int> producer;
    EXPECT_EQ(dispatch_thread_cpus(2, /*dispatch_cpu=*/-1, &producer), std::vector<int>{2});
    EXPECT_EQ(producer, std::vector<int>{2});
}

TEST_F(EventBusTest,
       DispatchThreadIsPinnedToItsOwnCpu)
{
    if (sysconf(_SC_NPROCESSORS_ONLN) < 5)
    {
        GTEST_SKIP() << "needs CPUs 2 and 4";
    }
    std::vector<int> producer;
    EXPECT_EQ(dispatch_thread_cpus(2, /*dispatch_cpu=*/4, &producer), std::vector<int>{4});
    EXPECT_EQ(producer, std::vector<int>{2});
}

// Publishers keep publishing while stop() runs. This is the window in which the old dispatch loop
// read event_queue_.empty() without holding queue_mutex_ (a data race; run this test under a race
// detector to see it). Functionally: stop() must return, and every event published before stop()
// was called must have been delivered (stop drains the queue).
TEST_F(EventBusTest,
       StopWhilePublishingDrainsEverythingPublishedBeforeStop)
{
    auto              bus = std::make_shared<EventBus>();
    std::atomic<long> delivered{0};
    std::atomic<bool> stopping{false};
    std::atomic<int>  slow_calls{0};
    bus->subscribe(EventType::MARKET,
                   [&](const Event&)
                   {
                       delivered.fetch_add(1, std::memory_order_relaxed);
                       // After stop() has been called, slow the first few handler calls down so
                       // that publishers push while the dispatch thread is outside the queue lock
                       // (widens the racy window).
                       if (stopping.load() && slow_calls.fetch_add(1) < 50)
                       {
                           std::this_thread::sleep_for(200us);
                       }
                   });
    bus->start();

    constexpr int            kPublishers      = 2;
    constexpr long           kMaxPerPublisher = 20000;
    std::atomic<long>        published{0};
    std::atomic<bool>        quit{false};
    std::vector<std::thread> publishers;
    for (int p = 0; p < kPublishers; ++p)
    {
        publishers.emplace_back(
            [&]
            {
                for (long i = 0; i < kMaxPerPublisher && !quit.load(); ++i)
                {
                    bus->publish(std::make_shared<MarketEvent>("SYM", 1.0));
                    published.fetch_add(1);
                }
            });
    }

    while (published.load() < 2000)
    {
        std::this_thread::yield();
    }
    const long published_before_stop = published.load();
    stopping.store(true);
    bus->stop();  // publishers are still running here
    quit.store(true);
    for (auto& t : publishers)
    {
        t.join();
    }

    EXPECT_GE(delivered.load(), published_before_stop);
    EXPECT_LE(delivered.load(), published.load());
}

// The subscriber table is frozen while the bus runs (what lets dispatch skip the lock and the
// copy).
TEST_F(EventBusTest,
       SubscribeAfterStartIsRejectedAndDispatchStillWorks)
{
    auto               bus = std::make_shared<EventBus>();
    std::promise<void> seen;
    bus->subscribe(EventType::SIGNAL, [&](const Event&) { seen.set_value(); });
    bus->start();
    EXPECT_THROW(bus->subscribe(EventType::SIGNAL, [](const Event&) {}), std::logic_error);
    bus->publish(std::make_shared<SignalEvent>("SYM", OrderDirection::BUY));
    EXPECT_EQ(seen.get_future().wait_for(2s), std::future_status::ready);
    bus->stop();
    EXPECT_NO_THROW(
        bus->subscribe(EventType::SIGNAL, [](const Event&) {}));  // allowed again once stopped
}

// Global FIFO order: events already queued are delivered before a follow-up event that a handler
// publishes while handling an earlier one (Strategy -> Risk -> ... rely on this ordering).
TEST_F(EventBusTest,
       DeliversInPublishOrderIncludingFollowUpEvents)
{
    auto                     bus = std::make_shared<EventBus>();
    std::vector<std::string> order;  // only touched by the dispatch thread
    bus->subscribe(EventType::MARKET,
                   [&](const Event& e)
                   {
                       const auto& m = static_cast<const MarketEvent&>(e);
                       order.push_back(m.symbol);
                       if (m.symbol == "M1")
                       {
                           bus->publish(std::make_shared<SignalEvent>("S1", OrderDirection::BUY));
                       }
                   });
    bus->subscribe(EventType::SIGNAL,
                   [&](const Event& e)
                   { order.push_back(static_cast<const SignalEvent&>(e).symbol); });
    bus->publish(std::make_shared<MarketEvent>("M1", 1.0));  // queued before start
    bus->publish(std::make_shared<MarketEvent>("M2", 1.0));
    bus->start();
    bus->wait_until_idle();  // M3 is published after S1, so it must come after S1
    bus->publish(std::make_shared<MarketEvent>("M3", 1.0));
    bus->wait_until_idle();
    bus->stop();
    EXPECT_EQ(order, (std::vector<std::string>{"M1", "M2", "S1", "M3"}));
}
