#ifndef HFT_SYSTEM_EVENTBUS_H
#define HFT_SYSTEM_EVENTBUS_H

<<<<<<< HEAD
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <functional>
    =======
#include <atomic>
#include <condition_variable>
#include <functional>
#include <map>
    >>>>>>> signal-engine
#include <memory>
#include <mutex>
#include <queue>
#include <thread>
#include <vector>

#include "../events/Event.h"

    namespace hft_system
{

<<<<<<< HEAD
    // Number of EventType values (SYSTEM is the last one); the subscriber table is indexed by type.
    inline constexpr std::size_t kEventTypeCount = static_cast<std::size_t>(EventType::SYSTEM) + 1;

    class EventBus
    {
    public:
        // Define the type for a subscriber callback function.
        // It takes a const reference to an Event.
        using Subscriber = std::function<void(const Event&)>;

        EventBus();
        ~EventBus();

        // The EventBus is a singleton-like object, it cannot be copied or moved.
        EventBus(const EventBus&)            = delete;
        EventBus& operator=(const EventBus&) = delete;

        /**
         * @brief Subscribes a callback to a specific event type.
         * Must be called before start(): the subscriber table is frozen while the bus runs, so the
         * dispatch thread can read it without a lock or a copy. Throws std::logic_error if running.
         * (Every component subscribes in its constructor, before Application starts the bus.)
         * @param type The EventType to subscribe to.
         * @param subscriber The callback function to be invoked.
         */
        void subscribe(EventType  type,
                       Subscriber subscriber);

        /**
         * @brief Publishes an event to the bus.
         * The event is added to a thread-safe queue and processed asynchronously.
         * @param event A shared pointer to the event.
         */
        void publish(std::shared_ptr<Event> event);

        /**
         * @brief Starts the event bus's processing thread.
         * @param dispatch_cpu If >= 0, the dispatch thread pins itself to this CPU.
         *        If -1 (default), it inherits the affinity of the thread calling start().
         */
        void start(int dispatch_cpu = -1);

        /**
         * @brief Stops the event bus's processing thread gracefully.
         */
        void stop();

        /**
         * @brief Blocks until the bus is idle: the queue is empty and the dispatch thread is not
         * inside a handler. Because handlers publish their follow-up events (SIGNAL -> ORDER ->
         * FILL -> ...) before they return, "idle" means every consequence of everything published
         * so far has been processed. Returns immediately if the bus is not running. Must not be
         * called from a handler. A backtest data handler calls this after each bar, so every run
         * processes events in the same order (see HistoricCSVDataHandler).
         */
        void wait_until_idle();

    private:
        /**
         * @brief The main loop that runs on a dedicated thread.
         * It waits for events and dispatches them to subscribers.
         */
        void dispatch_loop();
        void dispatch_one(const Event& event);  // calls every subscriber of event.type

        // Subscribers per event type, indexed by static_cast<size_t>(EventType). Written only while
        // the bus is stopped (under subscribers_mutex_), read without a lock by the dispatch
        // thread.
        std::array<std::vector<Subscriber>, kEventTypeCount> subscribers_;
        std::mutex subscribers_mutex_;  // serialises subscribe() and start(); never taken while
                                        // dispatching

        // Thread-safe queue for incoming events.
        std::queue<std::shared_ptr<Event>> event_queue_;
        std::mutex                         queue_mutex_;
        std::condition_variable            queue_cond_;

        // Idle tracking for wait_until_idle(), all guarded by queue_mutex_ (no extra work per
        // event: the dispatch thread updates the flag at points where it already holds the lock).
        bool dispatcher_idle_ = false;  // true while the dispatch thread waits on an empty queue
        int  idle_waiters_    = 0;
        std::condition_variable idle_cond_;

        // The dedicated thread for running the dispatch_loop.
        std::thread       dispatch_thread_;
        std::atomic<bool> is_running_;
    };

}  // namespace hft_system

=======
    class EventBus
    {
    public:
        // Define the type for a subscriber callback function.
        // It takes a const reference to an Event.
        using Subscriber = std::function<void(const Event&)>;

        EventBus();
        ~EventBus();

        // The EventBus is a singleton-like object, it cannot be copied or moved.
        EventBus(const EventBus&)            = delete;
        EventBus& operator=(const EventBus&) = delete;

        /**
         * @brief Subscribes a callback to a specific event type.
         * @param type The EventType to subscribe to.
         * @param subscriber The callback function to be invoked.
         */
        void subscribe(EventType  type,
                       Subscriber subscriber);

        /**
         * @brief Publishes an event to the bus.
         * The event is added to a thread-safe queue and processed asynchronously.
         * @param event A shared pointer to the event.
         */
        void publish(std::shared_ptr<Event> event);

        /**
         * @brief Starts the event bus's processing thread.
         */
        void start();

        /**
         * @brief Stops the event bus's processing thread gracefully.
         */
        void stop();

    private:
        /**
         * @brief The main loop that runs on a dedicated thread.
         * It waits for events and dispatches them to subscribers.
         */
        void dispatch_loop();

        // A map where keys are event types and values are lists of subscribers.
        std::map<EventType, std::vector<Subscriber>> subscribers_;
        std::mutex subscribers_mutex_;  // Mutex to protect access to the subscribers map.

        // Thread-safe queue for incoming events.
        std::queue<std::shared_ptr<Event>> event_queue_;
        std::mutex                         queue_mutex_;
        std::condition_variable            queue_cond_;

        // The dedicated thread for running the dispatch_loop.
        std::thread       dispatch_thread_;
        std::atomic<bool> is_running_;
    };

}  // namespace hft_system

>>>>>>> signal-engine
#endif  // HFT_SYSTEM_EVENTBUS_H