#include "../../include/analytics/RunRecorder.h"

#include <functional>

namespace hft_system
{

    RunRecorder::RunRecorder(std::shared_ptr<EventBus> event_bus,
                             std::string               path,
                             RunHeader                 header)
        : Component(event_bus,
                    "RunRecorder")
        , file_(std::move(path),
                std::move(header))
    {
        using namespace std::placeholders;
        event_bus_->subscribe(EventType::WARM_UP, std::bind(&RunRecorder::on_warm_up, this, _1));
        event_bus_->subscribe(EventType::MARKET, std::bind(&RunRecorder::on_market, this, _1));
        event_bus_->subscribe(EventType::SIGNAL, std::bind(&RunRecorder::on_signal, this, _1));
        event_bus_->subscribe(EventType::ORDER, std::bind(&RunRecorder::on_order, this, _1));
        event_bus_->subscribe(EventType::FILL, std::bind(&RunRecorder::on_fill, this, _1));
        event_bus_->subscribe(EventType::PORTFOLIO_UPDATE,
                              std::bind(&RunRecorder::on_portfolio, this, _1));
    }

    void RunRecorder::on_warm_up(const Event& event)
    {
        const auto& bar = static_cast<const WarmUpEvent&>(event).bar;
        file_.add_bar(bar.bar_time, bar.open, bar.high, bar.low, bar.close, bar.volume, true);
    }

    void RunRecorder::on_market(const Event& event)
    {
        const auto&       bar = static_cast<const MarketEvent&>(event);
        const std::size_t index =
            file_.add_bar(bar.bar_time, bar.open, bar.high, bar.low, bar.close, bar.volume, false);
        std::lock_guard<std::mutex> lock(mutex_);
        traded_bars_.push_back(index);
    }

    // Everything below happens while a traded bar is being processed (the engine runs in
    // lockstep), so it belongs to the newest traded bar.

    void RunRecorder::on_signal(const Event& event)
    {
        const auto&                 signal = static_cast<const SignalEvent&>(event);
        std::lock_guard<std::mutex> lock(mutex_);
        if (!traded_bars_.empty())
        {
            file_.add_event({traded_bars_.back(), "signal", signal.direction});
        }
    }

    void RunRecorder::on_order(const Event& event)
    {
        const auto&                 order = static_cast<const OrderEvent&>(event);
        std::lock_guard<std::mutex> lock(mutex_);
        if (!traded_bars_.empty())
        {
            file_.add_event({traded_bars_.back(),
                             "order",
                             order.direction,
                             order.quantity,
                             order.market_price});
        }
    }

    void RunRecorder::on_fill(const Event& event)
    {
        const auto&                 fill = static_cast<const FillEvent&>(event);
        std::lock_guard<std::mutex> lock(mutex_);
        position_ += fill.direction == OrderDirection::BUY ? fill.quantity : -fill.quantity;
        file_.set_open_position(position_);
        if (!traded_bars_.empty())
        {
            file_.add_event({traded_bars_.back(),
                             "fill",
                             fill.direction,
                             fill.quantity,
                             fill.fill_price,
                             fill.commission});
        }
    }

    void RunRecorder::on_portfolio(const Event& event)
    {
        const auto&                 update = static_cast<const PortfolioUpdateEvent&>(event);
        std::lock_guard<std::mutex> lock(mutex_);
        // The last update in a bar wins: equity after everything that bar caused.
        if (!traded_bars_.empty())
        {
            file_.set_bar_state(traded_bars_.back(), update.total_equity, update.cash, position_);
        }
    }

    bool RunRecorder::write_progress()
    {
        return file_.write("running");
    }

    bool RunRecorder::finish(const std::string&      status,
                             const std::string&      note,
                             const std::map<std::string,
                                            double>& metrics,
                             const std::list<Trade>& trades,
                             double                  open_quantity)
    {
        std::vector<RunFileWriter::TradeRow> rows;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            // PortfolioManager counts traded bars from 1; the file indexes all bars from 0.
            auto bar_index = [&](long long traded) -> std::optional<std::size_t>
            {
                if (traded < 1 || static_cast<std::size_t>(traded) > traded_bars_.size())
                {
                    return std::nullopt;
                }
                return traded_bars_[static_cast<std::size_t>(traded) - 1];
            };
            for (const Trade& trade : trades)
            {
                rows.push_back({bar_index(trade.entry_bar),
                                bar_index(trade.exit_bar),
                                trade.direction,
                                trade.quantity,
                                trade.entry_price,
                                trade.exit_price,
                                trade.pnl});
            }
        }
        file_.set_trades(std::move(rows));
        file_.set_metrics(metrics);
        file_.set_open_position(open_quantity);
        return file_.write(status, note);
    }

    bool RunRecorder::set_outcome(const std::string& status,
                                  const std::string& note)
    {
        return file_.write(status, note);
    }

}  // namespace hft_system
