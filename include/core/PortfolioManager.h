#ifndef HFT_SYSTEM_PORTFOLIOMANAGER_H
#define HFT_SYSTEM_PORTFOLIOMANAGER_H

#include <cstdint>
#include <list>
#include <map>
#include <mutex>

#include "../events/Event.h"
#include "Component.h"
#include "DataTypes.h"

namespace hft_system
{

    // One open position per symbol. quantity is signed: > 0 long, < 0 short.
    struct Position
    {
        std::string symbol;
        double      quantity    = 0.0;
        double      entry_price = 0.0;  // average entry price of the open quantity
    };

    class PortfolioManager : public Component
    {
    public:
        PortfolioManager(std::shared_ptr<EventBus> event_bus,
                         std::string               name,
                         double                    initial_capital);

        void start() override;
        void stop() override;

        std::list<Trade> get_trade_log() const;

        // total_pnl (sum of closed-trade P&L, net of the closing fills' commission), total_trades,
        // and: equity, cash, realized_pnl (gross), unrealized_pnl, commission, fills,
        // open_positions, invariant_violations.
        std::map<std::string,
                 double>
        get_pnl_summary() const;

    private:
        void   on_fill(const Event& event);
        void   on_market(const Event& event);
        void   on_order_book(const Event& event);
        double mark_locked(const std::string& symbol) const;
        double equity_locked() const;
        void   check_invariant_locked();

        double                          capital_;                     // initial capital
        double                          cash_;
        double                          realized_pnl_         = 0.0;  // gross, before commission
        double                          total_commission_     = 0.0;  // every fill's commission
        uint64_t                        fills_                = 0;
        uint64_t                        invariant_violations_ = 0;
        std::map<std::string, Position> positions_;
        std::map<std::string, double>   marks_;  // latest market price per symbol
        std::list<Trade>                trade_log_;
        mutable std::mutex              positions_mutex_;
    };

}  // namespace hft_system
#endif  // HFT_SYSTEM_PORTFOLIOMANAGER_H
