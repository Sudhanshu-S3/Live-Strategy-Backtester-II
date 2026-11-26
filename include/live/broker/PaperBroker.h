#ifndef HFT_SYSTEM_LIVE_PAPERBROKER_H
#define HFT_SYSTEM_LIVE_PAPERBROKER_H

#include <map>
#include <memory>
#include <string>
#include <vector>

#include "../config/LiveConfig.h"
#include "../core/Clock.h"
#include "CostModel.h"
#include "IBroker.h"

namespace hft_system::live
{

    // A simulated broker that implements the full IBroker interface.
    //
    // Market data is real: get_ltp and get_daily_bars are delegated to an injected
    // IMarketDataSource. Everything else — cash, holdings, the order book — is simulated
    // and persisted to its own JSON file, so a paper account survives across runs exactly
    // as a real one would.
    //
    // Fills are evaluated when an order is placed and again on every status poll, against
    // the current LTP:
    //   BUY  fills when LTP <= limit price
    //   SELL fills when LTP >= limit price
    // and the fill price is moved against us by the configured slippage, never through the
    // limit price. An order that has not crossed rests OPEN, as it would at the exchange.
    //
    // Charges come from the same CostModel the live path uses, so a paper run's cash
    // reflects the same fees a live run would pay. That is the point of paper mode: if the
    // costs are wrong here, they are wrong everywhere.
    class PaperBroker : public IBroker
    {
    public:
        PaperBroker(LiveConfig                         config,
                    std::shared_ptr<IMarketDataSource> market_data,
                    std::shared_ptr<IClock>            clock,
                    std::string                        account_file);

        // --- IMarketDataSource, delegated straight through ---
        Result<Ltp>              get_ltp(const std::string& trading_symbol) override;
        Result<std::vector<Bar>> get_daily_bars(const std::string& trading_symbol,
                                                IstDate            from,
                                                IstDate            to) override;

        // --- IBroker ---
        Result<Funds>                         get_funds() override;
        Result<std::vector<Holding>>          get_holdings() override;
        Result<std::vector<PositionSnapshot>> get_positions() override;
        Result<std::vector<BrokerOrder>>      get_orders_today() override;
        Result<std::string> place_limit_order(const PlaceLimitOrderRequest& request) override;
        Status              cancel_order(const std::string& broker_order_id) override;
        Result<BrokerOrder> get_order_status(const std::string& broker_order_id) override;

        // --- persistence ---

        // Loads the account from `account_file`. A missing file is not an error: it means a
        // fresh account, opened with the configured starting cash. A file that exists but
        // cannot be parsed IS an error, because silently resetting an account to its
        // opening balance would destroy the record of what the bot has done.
        Status load();
        Status save() const;

        // --- simulation controls -----------------------------------------------------
        //
        // These shape the simulation, not the account. They exist so that scenario tests
        // can reproduce awkward real-world behaviour (a partial fill that then times out)
        // without a test-only backdoor into the fill logic.

        // Caps how much of an order can fill in a single evaluation. Zero means no cap.
        // With a cap, a large order fills a little at a time across successive polls,
        // which is what produces a genuine PARTIALLY_FILLED state.
        void set_max_fill_per_poll(std::int64_t quantity)
        {
            max_fill_per_poll_ = quantity;
        }

        // Makes every subsequent place_limit_order fail with this error, to exercise the
        // rejection paths.
        void set_forced_place_error(ErrorCode   code,
                                    std::string message);
        void clear_forced_place_error();

        // Lets shares bought today be sold today, as an intraday square-off. Off by default:
        // the daily delivery bot must not be able to sell what has not settled. The session
        // bot turns it on, because a 5-minute strategy buys and sells within one session.
        void set_allow_same_day_sell(bool allow)
        {
            allow_same_day_sell_ = allow;
        }

        // What a sell may use right now: settled shares, plus today's when allowed.
        std::int64_t sellable_quantity(const std::string& trading_symbol) const;

        // Accessors for assertions in tests and for the run report.
        Paise cash() const
        {
            return cash_;
        }

        std::int64_t holding_quantity(const std::string& trading_symbol) const;

    private:
        // Evaluates a resting order against the current LTP, filling what it can.
        void try_fill(BrokerOrder& order);

        // Applies a fill to cash and holdings, charging the same fees as a live order.
        void settle_fill(BrokerOrder& order,
                         std::int64_t fill_quantity,
                         Paise        fill_price);

        LiveConfig                         config_;
        CostModel                          cost_model_;
        std::shared_ptr<IMarketDataSource> market_data_;
        std::shared_ptr<IClock>            clock_;
        std::string                        account_file_;

        Paise                          cash_;
        std::map<std::string, Holding> holdings_;
        std::vector<BrokerOrder>       orders_;
        IstDate orders_date_{};  // the IST date the current order book belongs to
        int     next_order_number_ = 1;

        std::int64_t max_fill_per_poll_   = 0;
        bool         force_place_error_   = false;
        bool         allow_same_day_sell_ = false;
        Error        forced_place_error_;
    };

}  // namespace hft_system::live

#endif  // HFT_SYSTEM_LIVE_PAPERBROKER_H
