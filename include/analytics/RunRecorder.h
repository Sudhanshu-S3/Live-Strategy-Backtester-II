#ifndef HFT_SYSTEM_RUNRECORDER_H
#define HFT_SYSTEM_RUNRECORDER_H

#include <list>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "../core/Component.h"
#include "../core/DataTypes.h"
#include "RunFile.h"

namespace hft_system
{

    // Writes what an engine run did to a run file (see RunFileWriter): every bar; every signal,
    // order and fill against the bar it happened on; equity, cash and position after each bar;
    // and at the end the trades and the metrics.
    //
    // It only listens. Nothing it does can change a decision, a fill or a number in the run.
    class RunRecorder : public Component
    {
    public:
        RunRecorder(std::shared_ptr<EventBus> event_bus,
                    std::string               path,
                    RunHeader                 header);

        void start() override {}

        void stop() override {}

        // Everything so far, marked "running". Call only while the bus is idle (between bars).
        bool write_progress();

        // The final file. `trades` count their bars as PortfolioManager does (traded bars from 1).
        bool finish(const std::string&      status,
                    const std::string&      note,
                    const std::map<std::string,
                                   double>& metrics,
                    const std::list<Trade>& trades,
                    double                  open_quantity);

        // Rewrites the final file with a different status, e.g. when a live feed failed.
        bool set_outcome(const std::string& status,
                         const std::string& note);

        const std::string& path() const
        {
            return file_.path();
        }

    private:
        void on_warm_up(const Event& event);
        void on_market(const Event& event);
        void on_signal(const Event& event);
        void on_order(const Event& event);
        void on_fill(const Event& event);
        void on_portfolio(const Event& event);

        RunFileWriter            file_;
        std::mutex               mutex_;
        std::vector<std::size_t> traded_bars_;  // file index of each traded bar, in order
        double                   position_ = 0.0;
    };

}  // namespace hft_system

#endif  // HFT_SYSTEM_RUNRECORDER_H
