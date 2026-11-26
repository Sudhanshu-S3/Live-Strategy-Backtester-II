#include "../../include/core/EventBus.h"

#include "../../include/core/Log.h"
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
        if (is_running_.load())
        {
            return;
        }
        is_running_.store(true);
        dispatch_thread_ = std::thread(&EventBus::dispatch_loop, this);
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

        // This loop will continue as long as the bus is running OR there are still events to
        // process.
        while (is_running_.load() || !event_queue_.empty())
        {
            {
                std::unique_lock<std::mutex> lock(queue_mutex_);
<<<<<<< HEAD
=======
                // Wait only if the bus is running and the queue is empty.
                queue_cond_.wait(lock,
                                 [this] { return !is_running_.load() || !event_queue_.empty(); });

                // If the queue is empty, the only reason we woke up is to shut down.
>>>>>>> signal-engine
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
                std::vector<Subscriber> subscribers_to_notify;
                {
                    std::lock_guard<std::mutex> lock(subscribers_mutex_);
                    if (subscribers_.count(event->type))
                    {
                        subscribers_to_notify = subscribers_.at(event->type);
                    }
                }

                // Add timing for event handling
                std::string event_type_str;
                switch (event->type)
                {
                    case EventType::MARKET:
                        event_type_str = "MARKET";
                        break;
                    case EventType::ORDER_BOOK:
                        event_type_str = "ORDER_BOOK";
                        break;
                    case EventType::SIGNAL:
                        event_type_str = "SIGNAL";
                        break;
                    case EventType::ORDER:
                        event_type_str = "ORDER";
                        break;
                    case EventType::FILL:
                        event_type_str = "FILL";
                        break;
                    case EventType::PORTFOLIO_UPDATE:
                        event_type_str = "PORTFOLIO_UPDATE";
                        break;
                    case EventType::NEWS:
                        event_type_str = "NEWS";
                        break;
                    case EventType::MARKET_REGIME_CHANGED:
                        event_type_str = "MARKET_REGIME_CHANGED";
                        break;
                    case EventType::SYSTEM:
                        event_type_str = "SYSTEM";
                        break;
                    default:
                        event_type_str = "UNKNOWN";
                        break;
                }

                Timer event_timer("EventBus_dispatch_" + event_type_str);

                for (const auto& subscriber : subscribers_to_notify)
                {
                    try
                    {
                        subscriber(*event);
                    }
                    catch (const std::exception& e)
                    {
                        Log::get_logger()->error("Exception in subscriber: {}", e.what());
                    }
                }

                // Record the timing metric
                PerformanceMonitor::get_instance().record_metric(
                    "EventBus_dispatch_" + event_type_str, event_timer.elapsed_nanoseconds());
            }
        }
        Log::get_logger()->info("EventBus dispatch loop finished.");
    }

}  // namespace hft_system