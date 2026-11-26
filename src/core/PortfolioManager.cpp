#include "../../include/core/PortfolioManager.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <numeric>

#include "../../include/core/Log.h"
#include "../../include/utils/PerformanceMonitor.h"
#include "../../include/utils/Timer.h"

using hft_system::OrderDirection;

namespace hft_system
{

    PortfolioManager::PortfolioManager(std::shared_ptr<EventBus> event_bus,
                                       std::string               name,
                                       double                    initial_capital)
        : Component(event_bus,
                    std::move(name))
        , capital_(initial_capital)
        , cash_(initial_capital)
    {
        using namespace std::placeholders;
        event_bus_->subscribe(EventType::FILL, std::bind(&PortfolioManager::on_fill, this, _1));
        // Marks for mark-to-market equity: the latest bar close (backtest) or book mid (live).
        event_bus_->subscribe(EventType::MARKET, std::bind(&PortfolioManager::on_market, this, _1));
        event_bus_->subscribe(EventType::ORDER_BOOK,
                              std::bind(&PortfolioManager::on_order_book, this, _1));
    }

    void PortfolioManager::start()
    {
        Log::get_logger()->info("{} started.", name_);
        auto initial_update = std::make_shared<PortfolioUpdateEvent>(capital_, cash_);
        event_bus_->publish(initial_update);
    }

    void PortfolioManager::stop()
    {
        Log::get_logger()->info("{} stopped.", name_);
    }

    void PortfolioManager::on_market(const Event& event)
    {
        const auto&                 market = static_cast<const MarketEvent&>(event);
        std::lock_guard<std::mutex> lock(positions_mutex_);
        marks_[market.symbol] = market.close;
    }

    void PortfolioManager::on_order_book(const Event& event)
    {
        const auto& book = static_cast<const OrderBookEvent&>(event).book;
        if (book.bids.empty() || book.asks.empty())
        {
            return;
        }
        std::lock_guard<std::mutex> lock(positions_mutex_);
        marks_[book.symbol] = 0.5 * (book.bids[0].price + book.asks[0].price);
    }

    // Fix (accounting): positions are signed and equity is marked to market.
    // The old code kept an unsigned quantity plus a direction and valued every open position at
    // +quantity * entry_price. A short opened by a SELL had already added its proceeds to cash, so
    // it was counted twice (cash + position) instead of as a liability: equity grew with every
    // short, and since risk sizes orders from equity, the error compounded (100k -> billions on
    // benchmark_data.csv). Flips (e.g. long 1, sell 3) also lost the remaining 2 instead of opening
    // a short.
    void PortfolioManager::on_fill(const Event& event)
    {
        TIME_FUNCTION("PortfolioManager_on_fill");

        const auto&  fill = static_cast<const FillEvent&>(event);
        const double signed_qty =
            fill.direction == OrderDirection::BUY ? fill.quantity : -fill.quantity;

        double total_equity  = 0.0;
        double cash_snapshot = 0.0;
        {
            std::lock_guard<std::mutex> lock(positions_mutex_);
            ++fills_;
            cash_ -= signed_qty * fill.fill_price + fill.commission;  // a buy pays, a sell receives
            total_commission_ += fill.commission;
            if (!marks_.count(fill.symbol))
            {
                marks_[fill.symbol] = fill.fill_price;
            }

            Position& position = positions_[fill.symbol];
            position.symbol    = fill.symbol;
            const bool adding =
                position.quantity == 0.0 || (position.quantity > 0) == (signed_qty > 0);
            if (adding)
            {
                // Open or add: the entry price becomes the quantity-weighted average.
                const double new_qty = position.quantity + signed_qty;
                position.entry_price = (position.entry_price *
                                        std::fabs(position.quantity) +
                                        fill.fill_price *
                                        fill.quantity) /
                                       std::fabs(new_qty);
                position.quantity    = new_qty;
            }
            else
            {
                // Reduce, close, or flip: realize P&L on the closed part.
                const double side    = position.quantity > 0 ? 1.0 : -1.0;
                const double closed  = std::min(std::fabs(position.quantity), fill.quantity);
                const double gross   = (fill.fill_price - position.entry_price) * closed * side;
                realized_pnl_       += gross;

                Trade trade;
                trade.symbol      = fill.symbol;
                trade.direction   = side > 0 ? OrderDirection::BUY : OrderDirection::SELL;
                trade.quantity    = closed;
                trade.entry_price = position.entry_price;
                trade.exit_price  = fill.fill_price;
                trade.pnl         = gross -
                                    fill.commission *
                                    (closed / fill.quantity);  // closing fill's commission share
                trade_log_.push_back(trade);
                Log::get_logger()->info(
                    "Closed trade for {}. P&L: ${:.2f}", trade.symbol, trade.pnl);

                position.quantity += signed_qty;
                if (std::fabs(position.quantity) < 1e-12)
                {
                    positions_.erase(fill.symbol);
                }
                else if ((position.quantity > 0) != (side > 0))
                {
                    position.entry_price =
                        fill.fill_price;  // flipped: the remainder opened at this price
                }
            }

            check_invariant_locked();
            total_equity  = equity_locked();
            cash_snapshot = cash_;
        }

        auto update_event = std::make_shared<PortfolioUpdateEvent>(total_equity, cash_snapshot);
        event_bus_->publish(update_event);
    }

    double PortfolioManager::mark_locked(const std::string& symbol) const
    {
        auto it = marks_.find(symbol);
        return it != marks_.end() ? it->second : 0.0;
    }

    // Equity from cash flows: cash + sum(signed position * mark).
    double PortfolioManager::equity_locked() const
    {
        double equity = cash_;
        for (const auto& [symbol, pos] : positions_)
        {
            equity += pos.quantity * mark_locked(symbol);
        }
        return equity;
    }

    // Accounting invariant, checked after every fill: equity from cash flows must equal equity from
    // P&L, i.e. cash + sum(q * mark) == initial + realized + sum(q * (mark - entry)) - commissions.
    // They are computed along different paths (cash bookkeeping vs. average-price/realized-P&L
    // bookkeeping), so any mistake in either one shows up here.
    void PortfolioManager::check_invariant_locked()
    {
        double unrealized = 0.0;
        for (const auto& [symbol, pos] : positions_)
        {
            unrealized += pos.quantity * (mark_locked(symbol) - pos.entry_price);
        }
        const double by_cash = equity_locked();
        const double by_pnl  = capital_ + realized_pnl_ + unrealized - total_commission_;
        if (std::fabs(by_cash - by_pnl) > 1e-9 * std::max(1.0, std::fabs(by_cash)))
        {
            ++invariant_violations_;
            Log::get_logger()->error(
                "{}: accounting invariant violated after fill {}: cash view {:.10f} != P&L view "
                "{:.10f}",
                name_,
                fills_,
                by_cash,
                by_pnl);
        }
    }

    std::list<hft_system::Trade> PortfolioManager::get_trade_log() const
    {
        std::lock_guard<std::mutex> lock(positions_mutex_);
        return trade_log_;
    }

    std::map<std::string,
             double>
    PortfolioManager::get_pnl_summary() const
    {
        std::lock_guard<std::mutex>   lock(positions_mutex_);
        std::map<std::string, double> summary;
        double                        total_pnl = 0.0;
        for (const auto& trade : trade_log_)
        {
            total_pnl += trade.pnl;
        }
        double unrealized = 0.0;
        for (const auto& [symbol, pos] : positions_)
        {
            unrealized += pos.quantity * (mark_locked(symbol) - pos.entry_price);
        }
        summary["total_pnl"]            = total_pnl;
        summary["total_trades"]         = trade_log_.size();
        summary["equity"]               = equity_locked();
        summary["cash"]                 = cash_;
        summary["realized_pnl"]         = realized_pnl_;
        summary["unrealized_pnl"]       = unrealized;
        summary["commission"]           = total_commission_;
        summary["fills"]                = static_cast<double>(fills_);
        summary["open_positions"]       = static_cast<double>(positions_.size());
        summary["invariant_violations"] = static_cast<double>(invariant_violations_);
        return summary;
    }

}  // namespace hft_system
