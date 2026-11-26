#ifndef HFT_SYSTEM_HISTORICCSVDATAHANDLER_H
#define HFT_SYSTEM_HISTORICCSVDATAHANDLER_H

#include <atomic>
#include <string>
#include <thread>

#include "../../include/data/DataHandler.h"

namespace hft_system
{

    class HistoricCSVDataHandler : public DataHandler
    {
    public:
        // lockstep: after publishing each bar, wait until the bus is idle
        // (EventBus::wait_until_idle), so the bar's whole SIGNAL -> ORDER -> FILL ->
        // PORTFOLIO_UPDATE cascade is processed before the next bar. Without it this thread runs
        // ahead of the dispatch thread and how many bars a risk check has already seen depends on
        // thread timing, so results change from run to run. Backtests use it.
        HistoricCSVDataHandler(std::shared_ptr<EventBus> event_bus,
                               std::string               symbol,
                               std::string               file_path,
                               bool                      lockstep = false);
        ~HistoricCSVDataHandler();

        // Overrides from the Component base class
        void start() override;
        void stop() override;

        // Override from the DataHandler base class
        void run() override;

    private:
        std::string       symbol_;
        std::string       file_path_;
        std::thread       data_thread_;
        std::atomic<bool> is_running_;
        bool              lockstep_;
    };

}  // namespace hft_system

#endif  // HFT_SYSTEM_HISTORICCSVDATAHANDLER_H