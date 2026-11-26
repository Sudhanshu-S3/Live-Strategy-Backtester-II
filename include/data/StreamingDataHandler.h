#ifndef HFT_SYSTEM_STREAMINGDATAHANDLER_H
#define HFT_SYSTEM_STREAMINGDATAHANDLER_H

#include <atomic>
#include <cstddef>
#include <fstream>
#include <functional>
#include <memory>
#include <string>
#include <thread>

#include "BarSource.h"
#include "DataHandler.h"

namespace hft_system
{

    // Feeds the engine from a BarSource instead of a file: history as warm-up events, then each
    // new bar as a market event, in lockstep, until the source is finished.
    //
    // Every bar it hands over is also written to a recording in the CSV layout
    // HistoricCSVDataHandler reads, history first. Replaying that file with the history rows as
    // warm-up reproduces the run exactly, which is how a live result can be checked afterwards.
    class StreamingDataHandler : public DataHandler
    {
    public:
        // Called after each live bar, once everything it caused has been processed.
        using BarObserver     = std::function<void(const OhlcvBar&)>;
        // Called once the history has been fed to the strategies, before any live bar.
        using HistoryObserver = std::function<void()>;

        StreamingDataHandler(std::shared_ptr<EventBus>  event_bus,
                             std::string                symbol,
                             std::shared_ptr<BarSource> source,
                             std::string                record_path     = "",
                             BarObserver                on_bar          = {},
                             HistoryObserver            on_history_done = {});
        ~StreamingDataHandler();

        void start() override;
        void stop() override;
        void run() override;

        std::size_t warm_up_bars() const
        {
            return warm_up_bars_.load();
        }

        std::size_t live_bars() const
        {
            return live_bars_.load();
        }

    private:
        // Converts the bar exactly as the CSV reader would. False (with a log line) if it cannot.
        bool to_event_fields(const OhlcvBar& bar,
                             double&         open,
                             double&         high,
                             double&         low,
                             double&         close,
                             double&         volume) const;
        void record(const OhlcvBar& bar);

        std::string                symbol_;
        std::shared_ptr<BarSource> source_;
        std::string                record_path_;
        std::ofstream              recording_;
        BarObserver                on_bar_;
        HistoryObserver            on_history_done_;

        std::thread              data_thread_;
        std::atomic<bool>        is_running_{false};
        std::atomic<std::size_t> warm_up_bars_{0};
        std::atomic<std::size_t> live_bars_{0};
    };

}  // namespace hft_system

#endif  // HFT_SYSTEM_STREAMINGDATAHANDLER_H
