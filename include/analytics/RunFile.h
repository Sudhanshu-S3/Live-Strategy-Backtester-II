#ifndef HFT_SYSTEM_RUNFILE_H
#define HFT_SYSTEM_RUNFILE_H

#include <cmath>
#include <cstddef>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "../core/DataTypes.h"

namespace hft_system
{

    // What a run is, for the head of its run file.
    struct RunHeader
    {
        std::string kind;  // "backtest" or "live"
        std::string symbol;
        std::string strategy;
        int         interval_minutes = 0;  // bar size; 1440 for daily, 0 if unknown
        double      initial_capital  = 0.0;
        std::vector<std::pair<std::string, std::string>>
            details;  // shown as a list of label: value
    };

    // Builds and writes a "run file": the JSON the web UI reads (format in web/README.md).
    // Anything that produces a run uses this - the engine through RunRecorder, the bot directly -
    // so every run looks the same to the UI.
    //
    // Each write replaces the file atomically (a temporary file, then a rename), so a reader
    // polling the file never sees half of one. Thread-safe.
    class RunFileWriter
    {
    public:
        struct Event
        {
            std::size_t           bar;
            std::string           type;  // "signal", "order", "fill", "rejected" or "cancelled"
            OrderDirection        side;
            std::optional<double> quantity;
            std::optional<double> price;
            std::optional<double> commission;
            std::string           note;  // why, for "rejected" and "cancelled"
        };

        struct TradeRow
        {
            std::optional<std::size_t> entry_bar;
            std::optional<std::size_t> exit_bar;
            OrderDirection             side        = OrderDirection::BUY;
            double                     quantity    = 0.0;
            double                     entry_price = 0.0;
            double                     exit_price  = 0.0;
            double                     pnl         = 0.0;
        };

        RunFileWriter(std::string path,
                      RunHeader   header);

        // Returns the new bar's index, which events and bar state refer to.
        std::size_t add_bar(long long time,
                            double    open,
                            double    high,
                            double    low,
                            double    close,
                            double    volume,
                            bool      warm_up);
        void        set_bar_state(std::size_t bar,
                                  double      equity,
                                  double      cash,
                                  double      position);
        void        add_event(Event event);
        void        set_trades(std::vector<TradeRow> trades);
        void        set_metrics(std::map<std::string,
                                         double> metrics);
        void        set_open_position(double quantity);

        std::size_t bar_count() const;
        bool        write(const std::string& status,
                          const std::string& note = "");

        const std::string& path() const
        {
            return path_;
        }

    private:
        struct BarRow
        {
            long long time;
            double    open, high, low, close, volume;
            bool      warm_up;
            bool      valued = false;
            double    equity = 0.0, cash = 0.0, position = 0.0;
        };

        std::string                   path_;
        RunHeader                     header_;
        mutable std::mutex            mutex_;
        std::vector<BarRow>           bars_;
        std::vector<Event>            events_;
        std::vector<TradeRow>         trades_;
        std::map<std::string, double> metrics_;
        bool                          have_metrics_  = false;
        double                        open_position_ = 0.0;
    };

}  // namespace hft_system

#endif  // HFT_SYSTEM_RUNFILE_H
