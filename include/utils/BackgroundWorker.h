#pragma once

#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>

namespace hft_system
{
    // One thread that runs posted jobs in order. Used for blocking work (REST calls) that must not
    // stall the thread reading the WebSocket.
    class BackgroundWorker
    {
    public:
        BackgroundWorker() : thread_([this] { run(); }) {}

        ~BackgroundWorker()
        {
            stop();
        }

        BackgroundWorker(const BackgroundWorker&)            = delete;
        BackgroundWorker& operator=(const BackgroundWorker&) = delete;

        void post(std::function<void()> job)
        {
            {
                std::lock_guard<std::mutex> lock(mutex_);
                if (stopping_)
                {
                    return;
                }
                jobs_.push_back(std::move(job));
            }
            cv_.notify_one();
        }

        // Lets the running job finish, drops the queued ones, joins the thread. Idempotent.
        void stop()
        {
            {
                std::lock_guard<std::mutex> lock(mutex_);
                stopping_ = true;
                jobs_.clear();
            }
            cv_.notify_all();  // wakes the idle loop or a job in sleep_unless_stopped()
            if (thread_.joinable())
            {
                thread_.join();
            }
        }

        bool stopping() const
        {
            std::lock_guard<std::mutex> lock(mutex_);
            return stopping_;
        }

        // For jobs that wait between retries: sleeps up to `d`, returns early (true) if stop() is
        // called.
        template <class Duration>
        bool sleep_unless_stopped(Duration d)
        {
            std::unique_lock<std::mutex> lock(mutex_);
            return cv_.wait_for(lock, d, [this] { return stopping_; });
        }

    private:
        void run()
        {
            for (;;)
            {
                std::function<void()> job;
                {
                    std::unique_lock<std::mutex> lock(mutex_);
                    cv_.wait(lock, [this] { return stopping_ || !jobs_.empty(); });
                    if (stopping_)
                    {
                        return;
                    }
                    job = std::move(jobs_.front());
                    jobs_.pop_front();
                }
                job();
            }
        }

        mutable std::mutex                mutex_;
        std::condition_variable           cv_;
        std::deque<std::function<void()>> jobs_;
        bool                              stopping_ = false;
        std::thread thread_;  // declared last: started after the other members exist
    };

}  // namespace hft_system
