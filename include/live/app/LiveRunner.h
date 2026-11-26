#ifndef HFT_SYSTEM_LIVE_LIVERUNNER_H
#define HFT_SYSTEM_LIVE_LIVERUNNER_H

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "../broker/CostModel.h"
#include "../broker/IBroker.h"
#include "../config/LiveConfig.h"
#include "../core/Clock.h"
#include "../ops/HolidayFile.h"
#include "../risk/guards/Guards.h"
#include "../state/StateStore.h"
#include "../strategy/DailyTrendStrategy.h"

namespace hft_system::live
{

    // What one day's run concluded.
    struct RunReport
    {
        enum class Outcome
        {
            NO_ACTION,         // a decision was reached and it was "do nothing"
            ORDER_PLACED,      // an order went to the broker
            BLOCKED_BY_GUARD,  // an order was wanted but a guard refused it
            HALTED,            // KILL or HALT or a drawdown breach
            NOT_TRADING,       // holiday, weekend, or outside market hours
            FAILED             // anything uncertain: constraint 7
        };

        Outcome outcome = Outcome::FAILED;

        std::string summary;  // one line, suitable for a Telegram alert
        std::string detail;   // the full account, for the log and the database

        // Populated when the run got far enough to have them.
        bool                have_decision = false;
        TrendDecision       decision;
        GuardChain::Outcome guard_outcome;

        std::string broker_order_id;
        std::string order_reference_id;

        Paise        cash;
        Paise        holdings_value;
        Paise        equity;
        std::int64_t holding_quantity = 0;

        bool placed_order() const
        {
            return outcome == Outcome::ORDER_PLACED;
        }

        // Constraint 7: any uncertainty exits non-zero.
        int exit_code() const;

        static const char* to_string(Outcome outcome);
    };

    // The bot.
    //
    // One run is one trading day, start to finish, then the process exits. It is not a daemon:
    // a systemd timer starts it once per day. The steps, in order:
    //
    //   1. SessionCheck  — trading day? market hours? token? KILL or HALT present?
    //   2. Reconcile     — ask the broker for funds, holdings and today's orders. The broker is
    //                      the source of truth; our own record is only used to notice
    //                      disagreements.
    //   3. Signal        — completed daily bars plus the live price, run the strategy.
    //   4. Risk          — build the concrete order, run every guard, log each verdict.
    //   5. Execute       — place the limit order, poll until filled or timed out, cancel the
    //                      remainder, record partial fills.
    //   6. Persist       — write the run, the decision, the order and an equity snapshot.
    //
    // The difference between this and a script that prints a signal is that this knows whether
    // it is holding (it asks the broker, rather than being told), it refuses to act twice in a
    // day (it checks the broker and its own database), and it writes down what it did and why.
    class LiveRunner
    {
    public:
        LiveRunner(LiveConfig                  config,
                   std::shared_ptr<IBroker>    broker,
                   std::shared_ptr<IClock>     clock,
                   std::shared_ptr<StateStore> store);

        // Runs one day. Never throws; every failure comes back in the report.
        RunReport run_once();

        // Whether real order placement is permitted. Requires BOTH live.enabled in config AND
        // the --live CLI flag. Paper and dry_run never need it.
        void set_live_flag(bool present)
        {
            live_flag_present_ = present;
        }

        // Swaps in a different guard chain, for tests that need to isolate one guard.
        void set_guard_chain(GuardChain chain)
        {
            guards_ = std::move(chain);
        }

    private:
        // Step 1. Returns a filled-in report when the run must stop here.
        std::optional<RunReport> session_check(Instant now);

        // Builds the order the signal implies, sized and priced from live data.
        Result<PlaceLimitOrderRequest> build_order(const TrendDecision& decision,
                                                   const Ltp&           ltp,
                                                   Side                 side,
                                                   Paise                available_funds,
                                                   std::int64_t         settled_quantity) const;

        // Step 5.
        Result<BrokerOrder> execute(const PlaceLimitOrderRequest& request);

        bool        is_trading_day(IstDate date) const;
        bool        within_market_hours(Instant now) const;
        std::string kill_path() const;
        std::string halt_path() const;
        Status      create_halt_file(const std::string& reason) const;

        LiveConfig                  config_;
        CostModel                   cost_model_;
        std::shared_ptr<IBroker>    broker_;
        std::shared_ptr<IClock>     clock_;
        std::shared_ptr<StateStore> store_;
        DailyTrendStrategy          strategy_;
        GuardChain                  guards_;
        bool                        live_flag_present_ = false;
    };

}  // namespace hft_system::live

#endif  // HFT_SYSTEM_LIVE_LIVERUNNER_H
