#include "../../include/core/EventBus.h"

#include "../../include/core/Log.h"
#include "../../include/utils/CpuAffinity.h"
#include "../../include/utils/PerformanceMonitor.h"
#include "../../include/utils/Timer.h"

namespace hft_system
{

#if HFT_ENABLE_INSTRUMENTATION
    namespace
    {
        // "EventBus_dispatch_<TYPE>" for every EventType, built once on first use.
        const std::string& dispatch_metric_name(EventType type)
        {
            static const std::array<std::string, kEventTypeCount> names = []
            {
                const char* types[kEventTypeCount] = {"MARKET",
                                                      "ORDER_BOOK",
                                                      "SIGNAL",
                                                      "ORDER",
                                                      "FILL",
                                                      "PORTFOLIO_UPDATE",
                                                      "NEWS",
                                                      "MARKET_REGIME_CHANGED",
                                                      "SYSTEM"};
                std::array<std::string, kEventTypeCount> out;
                for (size_t i = 0; i < kEventTypeCount; ++i)
                {
                    out[i] = std::string("EventBus_dispatch_") + types[i];
                }
                return out;
            }();
            return names[static_cast<size_t>(type)];
        }
    }  // namespace
#endif

    EventBus::EventBus() : is_running_(false) {}

    EventBus::~EventBus()
    {
        if (is_running_.load())
        {
            stop();
        }
    }

    void EventBus::subscribe(EventType  type,
                             Subscriber subscriber)
    {
        std::lock_guard<std::mutex> lock(subscribers_mutex_);
        // Optimization: the table is frozen while the bus runs, which is what lets dispatch_loop
        // read it with no lock and no copy. Subscribing to a running bus is a programming error.
        if (is_running_.load())
        {
            throw std::logic_error(
                "EventBus::subscribe() after start(): subscribe before starting the bus");
        }
        subscribers_[static_cast<size_t>(type)].push_back(std::move(subscriber));
        Log::get_logger()->info("New subscriber for event type {}", static_cast<int>(type));
    }

    void EventBus::publish(std::shared_ptr<Event> event)
    {
        {
            std::lock_guard<std::mutex> lock(queue_mutex_);
            event_queue_.push(std::move(event));
        }
        queue_cond_.notify_one();
    }

    void EventBus::start(int dispatch_cpu)
    {
        {
            // Under subscribers_mutex_ so that a concurrent subscribe() either completes before the
            // table freezes or sees is_running_ and throws. Creating the thread afterwards makes
            // every completed subscribe() visible to it.
            std::lock_guard<std::mutex> lock(subscribers_mutex_);
            if (is_running_.load())
            {
                return;
            }
            is_running_.store(true);
        }
        dispatch_thread_ = std::thread(
            [this, dispatch_cpu]
            {
                // Fix: pin the dispatch (consumer) thread explicitly. Without this it inherits the
                // affinity of whoever called start(), so a benchmark that pinned its producer first
                // ended up with producer and consumer time-sharing the same CPU.
                if (dispatch_cpu >= 0 && !pin_current_thread_to_cpu(dispatch_cpu))
                {
                    Log::get_logger()->warn("EventBus: could not pin dispatch thread to CPU {}",
                                            dispatch_cpu);
                }
                dispatch_loop();
            });
        Log::get_logger()->info("EventBus started.");
    }

    void EventBus::stop()
    {
        if (!is_running_.load())
        {
            return;
        }

        // Signal the dispatch loop to stop.
        // Fix: change the flag while holding queue_mutex_. Otherwise the dispatch thread can check
        // the wait predicate (running, empty), then we store false and notify before it actually
        // blocks, and the wakeup is lost: the thread sleeps forever and join() below hangs.
        {
            std::lock_guard<std::mutex> lock(queue_mutex_);
            is_running_.store(false);
        }
        queue_cond_.notify_all();
        idle_cond_.notify_all();  // release wait_until_idle() callers

        if (dispatch_thread_.joinable())
        {
            dispatch_thread_.join();
        }
        Log::get_logger()->info("EventBus stopped.");
    }

    void EventBus::wait_until_idle()
    {
        std::unique_lock<std::mutex> lock(queue_mutex_);
        ++idle_waiters_;
        idle_cond_.wait(
            lock,
            [this] { return !is_running_.load() || (event_queue_.empty() && dispatcher_idle_); });
        --idle_waiters_;
    }

    void EventBus::dispatch_loop()
    {
        Log::get_logger()->info("EventBus dispatch loop started.");

        // Fix: the old loop condition was `while (is_running_ || !event_queue_.empty())`, which
        // read the queue WITHOUT holding queue_mutex_ while publish() could be pushing to it from
        // another thread (a data race, i.e. undefined behaviour). Now emptiness is only checked
        // under the lock: wait until there is an event or we are stopping, and exit only when
        // stopped AND drained.
        std::queue<std::shared_ptr<Event>> batch;
        for (;;)
        {
            {
                std::unique_lock<std::mutex> lock(queue_mutex_);
                if (event_queue_.empty())
                {
                    // About to sleep with nothing queued and no handler running: the bus is idle.
                    dispatcher_idle_ = true;
                    if (idle_waiters_ > 0)
                    {
                        idle_cond_.notify_all();
                    }
                }
                queue_cond_.wait(lock,
                                 [this] { return !is_running_.load() || !event_queue_.empty(); });

                // Woken with an empty queue means stop() was called and everything is drained.
                if (event_queue_.empty())
                {
                    break;
                }
                dispatcher_idle_ = false;  // busy until it comes back here with an empty queue

                // Optimization (batch drain): take every queued event with one lock acquisition (an
                // O(1) swap) instead of locking once per event, so the producer and this thread
                // fight over queue_mutex_ far less often. Delivery order is unchanged: an event
                // published while this batch runs (e.g. a handler's follow-up SIGNAL) was published
                // after every event in the batch, so it is dispatched after them either way.
                batch.swap(event_queue_);
            }

            // Dispatch outside the lock, in FIFO order.
            for (; !batch.empty(); batch.pop())
            {
                dispatch_one(*batch.front());
            }
        }
        Log::get_logger()->info("EventBus dispatch loop finished.");
    }

    void EventBus::dispatch_one(const Event& event)
    {
        // Optimization: no per-event copy of the subscriber vector (1 allocation, plus 1 per
        // std::function whose callable is larger than its inline buffer, e.g. std::bind of a
        // member function) and no subscriber mutex. subscribe() is rejected while running,
        // so the table cannot change under us and a const reference is safe.
        const std::vector<Subscriber>& subscribers_to_notify =
            subscribers_[static_cast<size_t>(event.type)];

#if HFT_ENABLE_INSTRUMENTATION
        Timer event_timer;  // unnamed: no string is built per event
#endif

        for (const auto& subscriber : subscribers_to_notify)
        {
            try
            {
                subscriber(event);
            }
            catch (const std::exception& e)
            {
                Log::get_logger()->error("Exception in subscriber: {}", e.what());
            }
        }

#if HFT_ENABLE_INSTRUMENTATION
        // Record the timing metric under a name built once (was: "EventBus_dispatch_" + type
        // concatenated twice per event, 2 allocations).
        PerformanceMonitor::get_instance().record_metric(dispatch_metric_name(event.type),
                                                         event_timer.elapsed_nanoseconds());
#endif
    }

}  // namespace hft_system