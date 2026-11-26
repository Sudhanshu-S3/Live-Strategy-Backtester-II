#ifndef HFT_SYSTEM_LIVE_IBROKER_H
#define HFT_SYSTEM_LIVE_IBROKER_H

#include <string>
#include <vector>

#include "../core/Clock.h"
#include "../core/Result.h"
#include "BrokerTypes.h"

namespace hft_system::live
{

    // Read-only market data. Split out from IBroker because PaperBroker needs real market
    // data while simulating the account: it delegates these two calls to whatever supplies
    // prices (a fixture in tests, the broker's read-only endpoints in paper mode) and
    // simulates everything else itself.
    class IMarketDataSource
    {
    public:
        virtual ~IMarketDataSource() = default;

        // The latest traded price, with the time it was observed. The timestamp is
        // required: a limit price derived from an LTP of unknown age is the sort of
        // uncertainty constraint 7 says to refuse outright.
        virtual Result<Ltp> get_ltp(const std::string& trading_symbol) = 0;

        // Completed daily bars, inclusive of both dates. Only completed bars, ever: the
        // strategy uses the previous completed close, so a partial bar for today has no
        // representation here and cannot leak into a signal.
        virtual Result<std::vector<Bar>> get_daily_bars(const std::string& trading_symbol,
                                                        IstDate            from,
                                                        IstDate            to) = 0;
    };

    // The seam between the bot and a broker.
    //
    // Two rules hold for every implementation:
    //
    //  1. Nothing throws across this interface. Every call returns Result<T, Error>, so a
    //     failure cannot be lost by a missing catch block, and the compiler makes the
    //     caller acknowledge that a call can fail.
    //
    //  2. The strategy, risk and cost code above this interface is identical in every
    //     mode. Only the implementation changes: PaperBroker simulates, GrowwBroker talks
    //     to the real API. If behaviour needs to differ by mode, it differs here, not in a
    //     conditional somewhere up in the risk layer.
    //
    // Implementations must also be safe to call when the answer is "I do not know".
    // Returning a plausible-looking default in place of an unknown is worse than an error:
    // see ErrorCode and is_outcome_unknown().
    class IBroker : public IMarketDataSource
    {
    public:
        ~IBroker() override = default;

        // --- account state ---

        virtual Result<Funds> get_funds() = 0;

        // Demat holdings, including unsettled T1 quantity, which is reported separately
        // because it is not necessarily sellable today.
        virtual Result<std::vector<Holding>> get_holdings() = 0;

        virtual Result<std::vector<PositionSnapshot>> get_positions() = 0;

        // Every order placed today, whatever its state. This is what the idempotency check
        // searches for our deterministic tag, so it must include filled, cancelled and
        // rejected orders, not just working ones.
        virtual Result<std::vector<BrokerOrder>> get_orders_today() = 0;

        // --- trading ---

        // Places a delivery limit order and returns the broker's own order id.
        //
        // There is no place_market_order, and no order type parameter. Constraint 2 is
        // enforced by the absence of any way to express a market order.
        //
        // A TIMEOUT or NETWORK failure here does NOT mean the order was not placed:
        // is_outcome_unknown() is true for those, and the caller must reconcile against
        // the broker rather than assume a clean slate.
        virtual Result<std::string> place_limit_order(const PlaceLimitOrderRequest& request) = 0;

        // Cancels an order by the broker's id. Cancelling an already-terminal order is not
        // an error worth halting over; implementations report it as such rather than
        // failing, so the kill switch can cancel unconditionally.
        virtual Status cancel_order(const std::string& broker_order_id) = 0;

        virtual Result<BrokerOrder> get_order_status(const std::string& broker_order_id) = 0;
    };

}  // namespace hft_system::live

#endif  // HFT_SYSTEM_LIVE_IBROKER_H
