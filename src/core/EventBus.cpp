#include "../../include/core/EventBus.h"
#include "../../include/core/Log.h"
#include "../../include/utils/Timer.h"
#include "../../include/utils/PerformanceMonitor.h"
#include "../../include/utils/CpuAffinity.h"

namespace hft_system
{

    EventBus::EventBus() : is_running_(false) {}

    EventBus::~EventBus()
    {
        if (is_running_.load())
        {
            stop();
        }
    }

    void EventBus::subscribe(EventType type, Subscriber subscriber)
    {
        std::lock_guard<std::mutex> lock(subscribers_mutex_);
        subscribers_[type].push_back(std::move(subscriber));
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
            return;
        is_running_.store(true);
        dispatch_thread_ = std::thread([this, dispatch_cpu]
                                       {
            // Fix: pin the dispatch (consumer) thread explicitly. Without this it inherits the
            // affinity of whoever called start(), so a benchmark that pinned its producer first
            // ended up with producer and consumer time-sharing the same CPU.
            if (dispatch_cpu >= 0 && !pin_current_thread_to_cpu(dispatch_cpu))
                Log::get_logger()->warn("EventBus: could not pin dispatch thread to CPU {}", dispatch_cpu);
            dispatch_loop(); });
        Log::get_logger()->info("EventBus started.");
    }

    void EventBus::stop()
    {
        if (!is_running_.load())
            return;

        // Signal the dispatch loop to stop.
        // Fix: change the flag while holding queue_mutex_. Otherwise the dispatch thread can check
        // the wait predicate (running, empty), then we store false and notify before it actually
        // blocks, and the wakeup is lost: the thread sleeps forever and join() below hangs.
        {
            std::lock_guard<std::mutex> lock(queue_mutex_);
            is_running_.store(false);
        }
        queue_cond_.notify_all();

        if (dispatch_thread_.joinable())
        {
            dispatch_thread_.join();
        }
        Log::get_logger()->info("EventBus stopped.");
    }

    void EventBus::dispatch_loop()
    {
        Log::get_logger()->info("EventBus dispatch loop started.");

        // Fix: the old loop condition was `while (is_running_ || !event_queue_.empty())`, which read
        // the queue WITHOUT holding queue_mutex_ while publish() could be pushing to it from another
        // thread (a data race, i.e. undefined behaviour). Now emptiness is only checked under the lock:
        // wait until there is an event or we are stopping, and exit only when stopped AND drained.
        for (;;)
        {
            std::shared_ptr<Event> event;
            {
                std::unique_lock<std::mutex> lock(queue_mutex_);
                queue_cond_.wait(lock, [this]
                                 { return !is_running_.load() || !event_queue_.empty(); });

                // Woken with an empty queue means stop() was called and everything is drained.
                if (event_queue_.empty())
                {
                    break;
                }

                // Move the event out of the queue while under the lock.
                event = std::move(event_queue_.front());
                event_queue_.pop();
            }

            // Dispatch the event outside the lock.
            if (event)
            {
                std::vector<Subscriber> subscribers_to_notify;
                {
                    std::lock_guard<std::mutex> lock(subscribers_mutex_);
                    if (subscribers_.count(event->type))
                    {
                        subscribers_to_notify = subscribers_.at(event->type);
                    }
                }

#if HFT_ENABLE_INSTRUMENTATION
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
#endif

                for (const auto &subscriber : subscribers_to_notify)
                {
                    try
                    {
                        subscriber(*event);
                    }
                    catch (const std::exception &e)
                    {
                        Log::get_logger()->error("Exception in subscriber: {}", e.what());
                    }
                }

#if HFT_ENABLE_INSTRUMENTATION
                // Record the timing metric
                PerformanceMonitor::get_instance().record_metric(
                    "EventBus_dispatch_" + event_type_str, event_timer.elapsed_nanoseconds());
#endif
            }
        }
        Log::get_logger()->info("EventBus dispatch loop finished.");
    }

} // namespace hft_system