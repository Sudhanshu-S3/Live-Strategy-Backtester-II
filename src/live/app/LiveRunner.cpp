#include "../../../include/live/app/LiveRunner.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <thread>
#include <utility>

namespace hft_system::live
{
    const char* RunReport::to_string(Outcome outcome)
    {
        switch (outcome)
        {
            case Outcome::NO_ACTION:
                return "NO_ACTION";
            case Outcome::ORDER_PLACED:
                return "ORDER_PLACED";
            case Outcome::BLOCKED_BY_GUARD:
                return "BLOCKED_BY_GUARD";
            case Outcome::HALTED:
                return "HALTED";
            case Outcome::NOT_TRADING:
                return "NOT_TRADING";
            case Outcome::FAILED:
                return "FAILED";
        }
        return "UNKNOWN";
    }

    int RunReport::exit_code() const
    {
        switch (outcome)
        {
            case Outcome::NO_ACTION:
            case Outcome::ORDER_PLACED:
            case Outcome::NOT_TRADING:
                // Deliberate, understood outcomes. Nothing went wrong.
                return 0;
            case Outcome::BLOCKED_BY_GUARD:
            case Outcome::HALTED:
            case Outcome::FAILED:
                // A guard refusing is not a crash, but it is something a human should look at, and
                // constraint 7 says uncertainty exits non-zero. A halt certainly should.
                return 1;
        }
        return 1;
    }

    LiveRunner::LiveRunner(LiveConfig                  config,
                           std::shared_ptr<IBroker>    broker,
                           std::shared_ptr<IClock>     clock,
                           std::shared_ptr<StateStore> store)
        : config_(std::move(config))
        , cost_model_(config_.costs)
        , broker_(std::move(broker))
        , clock_(std::move(clock))
        , store_(std::move(store))
        , strategy_(config_.strategy.sma_length)
        , guards_(make_default_guard_chain())
    {
    }

    std::string LiveRunner::kill_path() const
    {
        return (std::filesystem::path(config_.paths.state_dir) / "KILL").string();
    }

    std::string LiveRunner::halt_path() const
    {
        return (std::filesystem::path(config_.paths.state_dir) / "HALT").string();
    }

    Status LiveRunner::create_halt_file(const std::string& reason) const
    {
        std::error_code ec;
        std::filesystem::create_directories(config_.paths.state_dir, ec);
        std::ofstream file(halt_path(), std::ios::trunc);
        if (!file)
        {
            return fail_status(ErrorCode::INTERNAL, "could not create halt file " + halt_path());
        }
        file << format_ist(clock_->now()) << "\n" << reason << "\n";
        return ok_status();
    }

    bool LiveRunner::is_trading_day(IstDate date) const
    {
        if (is_weekend(date))
        {
            return false;
        }
        auto holidays = read_holiday_file(config_.paths.holiday_file);
        if (holidays.is_err())
        {
            // Unreadable holiday file means we do not know. Treating "unknown" as a trading day
            // would be the optimistic choice, so it is not the one taken.
            return false;
        }
        return std::find(holidays.value().begin(), holidays.value().end(), date) ==
               holidays.value().end();
    }

    bool LiveRunner::within_market_hours(Instant now) const
    {
        const int seconds = ist_time_of(now).seconds_since_midnight();
        return seconds >=
               config_.market_hours.open.seconds_since_midnight() &&
               seconds <= config_.market_hours.close.seconds_since_midnight();
    }

    std::optional<RunReport> LiveRunner::session_check(Instant now)
    {
        const IstDate today = ist_date_of(now);

        // The kill switch outranks everything, including the question of whether the market is
        // even open: if it is set, the bot cancels its own open orders and does nothing else.
        std::error_code ec;
        if (std::filesystem::exists(kill_path(), ec))
        {
            RunReport report;
            report.outcome = RunReport::Outcome::HALTED;
            report.summary = "KILL present: cancelled our own open orders, placed nothing.";

            std::string cancelled;
            auto        orders = broker_->get_orders_today();
            if (orders.is_ok())
            {
                for (const BrokerOrder& order : orders.value())
                {
                    if (!is_terminal(order.state))
                    {
                        auto result  = broker_->cancel_order(order.broker_order_id);
                        cancelled   += "  cancel " +
                                       order.broker_order_id +
                                       ": " +
                                       (result.is_ok() ? "ok" : result.error().describe()) +
                                       "\n";
                    }
                }
            }
            else
            {
                cancelled = "  could not list today's orders: " + orders.error().describe() + "\n";
            }
            report.detail = "Kill switch file " +
                            kill_path() +
                            " exists.\n" +
                            cancelled +
                            "Delete the file to resume trading.";
            return report;
        }

        if (std::filesystem::exists(halt_path(), ec))
        {
            RunReport report;
            report.outcome = RunReport::Outcome::HALTED;
            report.summary = "HALT present: refusing to trade until it is deleted manually.";
            report.detail  = "Halt file " +
                             halt_path() +
                             " exists. It is never removed automatically; delete it by hand once "
                             "you have looked at why it was created.";
            return report;
        }

        if (!is_trading_day(today))
        {
            RunReport report;
            report.outcome = RunReport::Outcome::NOT_TRADING;
            report.summary = today.to_string() + " is not a trading day.";
            report.detail  = is_weekend(today)
                                 ? today.to_string() + " is a weekend."
                                 : today.to_string() +
                                       " is an exchange holiday, or the holiday file could not be "
                                       "read (" +
                                       config_.paths.holiday_file +
                                       ").";
            return report;
        }

        if (!within_market_hours(now))
        {
            RunReport report;
            report.outcome = RunReport::Outcome::NOT_TRADING;
            report.summary = "Outside market hours (" +
                             config_.market_hours.open.to_string() +
                             " to " +
                             config_.market_hours.close.to_string() +
                             " IST).";
            report.detail  = "Now " +
                             format_ist(now) +
                             ", which is outside the configured session. "
                             "A live price this far from a trade is not something to act on.";
            return report;
        }

        return std::nullopt;
    }

    Result<PlaceLimitOrderRequest> LiveRunner::build_order(const TrendDecision& decision,
                                                           const Ltp&           ltp,
                                                           Side                 side,
                                                           Paise                available_funds,
                                                           std::int64_t settled_quantity) const
    {
        PlaceLimitOrderRequest request;
        request.trading_symbol = config_.instrument.trading_symbol;
        request.side           = side;
        request.order_reference_id =
            make_order_reference(ist_date_of(clock_->now()), side, request.trading_symbol);

        const Paise tick = config_.instrument.tick_size;

        // The limit price comes from the LIVE price, not from the signal bar's close. The signal
        // says what to do; the live market says at what price it can be done. Crossing the
        // spread slightly in our favour-of-execution direction, but never outside the band the
        // PriceSanityGuard will check: buy a little above the last trade, sell a little below,
        // by one tick.
        Paise raw_limit = side == Side::BUY ? ltp.price + tick : ltp.price - tick;
        if (!raw_limit.is_positive())
        {
            return Result<PlaceLimitOrderRequest>::fail(ErrorCode::INVALID_REQUEST,
                                                        "computed limit price " +
                                                            raw_limit.to_string() +
                                                            " from live price " +
                                                            ltp.price.to_string() +
                                                            " is not positive");
        }

        // Snap onto the tick grid, conservatively for each side.
        auto snapped =
            snap_to_tick(raw_limit, tick, side == Side::BUY ? Rounding::DOWN : Rounding::UP);
        if (snapped.is_err())
        {
            return Result<PlaceLimitOrderRequest>(snapped.error());
        }
        request.limit_price = snapped.value();

        if (side == Side::SELL)
        {
            // Exit the whole position. A partial exit would leave a holding the strategy has
            // already decided against.
            request.quantity = settled_quantity;
            if (request.quantity <= 0)
            {
                return Result<PlaceLimitOrderRequest>::fail(
                    ErrorCode::INVALID_REQUEST,
                    "exit signal but no settled quantity to sell; unsettled T1 stock cannot be "
                    "delivered today");
            }
            return Result<PlaceLimitOrderRequest>::ok(request);
        }

        // Buying: size to the smaller of the broker's funds and the configured ceilings, with
        // every fee included. CostModel solves this rather than dividing budget by price,
        // because the charges depend on the quantity being solved for.
        const Paise budget =
            std::min({available_funds, config_.risk.capital_cap, config_.risk.max_order_notional});
        auto quantity = cost_model_.max_affordable_buy_quantity(request.limit_price, budget);
        if (quantity.is_err())
        {
            return Result<PlaceLimitOrderRequest>(quantity.error());
        }
        request.quantity = quantity.value();
        if (request.quantity <= 0)
        {
            return Result<PlaceLimitOrderRequest>::fail(ErrorCode::INSUFFICIENT_FUNDS,
                                                        "cannot afford a single share at " +
                                                            request.limit_price.to_string() +
                                                            " within a budget of " +
                                                            budget.to_string() +
                                                            " once charges are included");
        }
        return Result<PlaceLimitOrderRequest>::ok(request);
    }

    Result<BrokerOrder> LiveRunner::execute(const PlaceLimitOrderRequest& request)
    {
        auto placed = broker_->place_limit_order(request);
        if (placed.is_err())
        {
            return Result<BrokerOrder>(placed.error());
        }
        const std::string broker_order_id = placed.value();

        // Poll until filled, cancelled, rejected, or out of time.
        const auto deadline =
            clock_->now() + std::chrono::seconds{config_.execution.order_timeout_seconds};
        BrokerOrder latest;
        latest.broker_order_id = broker_order_id;
        latest.state           = OrderState::UNKNOWN;

        while (true)
        {
            auto status = broker_->get_order_status(broker_order_id);
            if (status.is_err())
            {
                // We placed something and can no longer see it. That is precisely the uncertain
                // state constraint 7 is about: stop, and let a human reconcile.
                return Result<BrokerOrder>(status.error());
            }
            latest = status.value();

            if (is_terminal(latest.state))
            {
                return Result<BrokerOrder>::ok(latest);
            }
            if (clock_->now() >= deadline)
            {
                break;
            }
            std::this_thread::sleep_for(
                std::chrono::seconds{config_.execution.poll_interval_seconds});
        }

        // Timed out with quantity still working. Cancel the remainder and keep whatever filled.
        auto cancelled    = broker_->cancel_order(broker_order_id);
        auto after_cancel = broker_->get_order_status(broker_order_id);
        if (after_cancel.is_ok())
        {
            latest = after_cancel.value();
        }
        if (cancelled.is_err())
        {
            return Result<BrokerOrder>::fail(cancelled.error().code,
                                             "order " +
                                                 broker_order_id +
                                                 " timed out and could not be cancelled: " +
                                                 cancelled.error().message);
        }
        return Result<BrokerOrder>::ok(latest);
    }

    RunReport LiveRunner::run_once()
    {
        RunReport     report;
        const Instant now   = clock_->now();
        const IstDate today = ist_date_of(now);

        // Open the run record first, so that even a run that fails immediately leaves a trace.
        std::int64_t run_id = 0;
        if (store_ && store_->is_open())
        {
            RunRecord record;
            record.trading_date = today;
            record.started_at   = now;
            record.mode         = to_string(config_.mode);
            auto created        = store_->begin_run(record);
            if (created.is_ok())
            {
                run_id = created.value();
            }
        }

        auto finish = [&](RunReport out)
        {
            if (store_ && store_->is_open() && run_id != 0)
            {
                store_->finish_run(run_id, RunReport::to_string(out.outcome), out.summary);
            }
            return out;
        };

        // --- 1. session check ---
        if (auto stop = session_check(now))
        {
            return finish(*stop);
        }

        // --- 2. reconcile: the broker is the source of truth ---
        auto funds = broker_->get_funds();
        if (funds.is_err())
        {
            report.outcome = RunReport::Outcome::FAILED;
            report.summary = "Could not read funds: " + funds.error().describe();
            report.detail  = report.summary;
            return finish(report);
        }

        auto holdings = broker_->get_holdings();
        if (holdings.is_err())
        {
            report.outcome = RunReport::Outcome::FAILED;
            report.summary = "Could not read holdings: " + holdings.error().describe();
            report.detail  = report.summary;
            return finish(report);
        }

        auto orders_today = broker_->get_orders_today();
        if (orders_today.is_err())
        {
            report.outcome = RunReport::Outcome::FAILED;
            report.summary = "Could not read today's orders: " + orders_today.error().describe();
            report.detail  = report.summary;
            return finish(report);
        }

        std::int64_t settled       = 0;
        std::int64_t total_held    = 0;
        Paise        holdings_cost = Paise::zero();
        for (const Holding& holding : holdings.value())
        {
            if (holding.trading_symbol == config_.instrument.trading_symbol)
            {
                settled       = holding.quantity;
                total_held    = holding.total_quantity();
                holdings_cost = holding.average_price * holding.total_quantity();
            }
        }

        // The bot works out for itself whether it is holding. Nobody passes it a flag.
        const bool currently_holding = total_held > 0;

        // --- 3. signal: completed bars for the decision, the live price for execution ---
        const int     calendar_days = config_.strategy.sma_length * 2 + 30;
        const IstDate from          = ist_date_of(instant_of_ist(today, IstTimeOfDay{0, 0, 0}) -
                                                  std::chrono::hours{24 * calendar_days});

        auto bars = broker_->get_daily_bars(config_.instrument.trading_symbol, from, today);
        if (bars.is_err())
        {
            report.outcome = RunReport::Outcome::FAILED;
            report.summary = "Could not read daily bars: " + bars.error().describe();
            report.detail  = report.summary;
            return finish(report);
        }

        // Today's session is in progress, so today's bar is not complete. Dropping it is what
        // keeps the signal free of look-ahead.
        std::vector<Bar> completed = bars.value();
        while (!completed.empty() && !(completed.back().date < today))
        {
            completed.pop_back();
        }

        auto ltp = broker_->get_ltp(config_.instrument.trading_symbol);
        if (ltp.is_err())
        {
            report.outcome = RunReport::Outcome::FAILED;
            report.summary = "Could not read the live price: " + ltp.error().describe();
            report.detail  = report.summary;
            return finish(report);
        }

        // Equity, valued at the live price rather than at cost.
        const Paise holdings_value = ltp.value().price * total_held;
        report.cash                = funds.value().available_cash;
        report.holdings_value      = holdings_value;
        report.equity              = funds.value().available_cash + holdings_value;
        report.holding_quantity    = total_held;

        if (store_ && store_->is_open() && run_id != 0)
        {
            EquitySnapshot snapshot;
            snapshot.run_id         = run_id;
            snapshot.taken_at       = now;
            snapshot.cash           = report.cash;
            snapshot.holdings_value = holdings_value;
            snapshot.equity         = report.equity;
            store_->record_equity(snapshot);
        }

        auto decision = strategy_.evaluate(completed, currently_holding);
        if (decision.is_err())
        {
            report.outcome = RunReport::Outcome::FAILED;
            report.summary = "Strategy could not decide: " + decision.error().describe();
            report.detail  = report.summary +
                             "\n" +
                             std::to_string(completed.size()) +
                             " completed bars available.";
            return finish(report);
        }
        report.have_decision = true;
        report.decision      = decision.value();

        // The drawdown check happens whether or not an order is wanted: falling through the
        // floor while holding must halt the bot, not wait for the next signal.
        if (report.equity < config_.risk.drawdown_floor)
        {
            create_halt_file("equity " +
                             report.equity.to_string() +
                             " fell below the drawdown floor " +
                             config_.risk.drawdown_floor.to_string());
            report.outcome = RunReport::Outcome::HALTED;
            report.summary = "Equity " +
                             report.equity.to_string() +
                             " is below the floor " +
                             config_.risk.drawdown_floor.to_string() +
                             ": created HALT.";
            report.detail  = report.summary + "\nDelete " + halt_path() + " by hand to resume.";
            return finish(report);
        }

        auto record_decision = [&](bool intended, bool allowed, const std::string& verdicts)
        {
            if (!store_ || !store_->is_open() || run_id == 0)
            {
                return;
            }
            DecisionRecord record;
            record.run_id         = run_id;
            record.trading_date   = today;
            record.decided_at     = now;
            record.trading_symbol = config_.instrument.trading_symbol;
            record.signal         = live::to_string(decision.value().signal);
            record.previous_close = decision.value().previous_close;
            record.sma            = decision.value().sma;
            record.sma_length     = decision.value().sma_length;
            record.order_intended = intended;
            record.order_allowed  = allowed;
            record.reason         = decision.value().reason;
            record.guard_verdicts = verdicts;
            store_->record_decision(record);
        };

        if (!requires_order(decision.value().signal))
        {
            record_decision(/*intended=*/false, /*allowed=*/false, "");
            report.outcome = RunReport::Outcome::NO_ACTION;
            report.summary = std::string(live::to_string(decision.value().signal)) +
                             ": no order. " +
                             "Close " +
                             decision.value().previous_close.to_string() +
                             " vs SMA(" +
                             std::to_string(decision.value().sma_length) +
                             ") " +
                             decision.value().sma.to_string() +
                             ".";
            report.detail  = decision.value().reason;
            return finish(report);
        }

        // --- 4. risk ---
        const Side side = decision.value().order_side();
        auto       request =
            build_order(decision.value(), ltp.value(), side, funds.value().available_cash, settled);
        if (request.is_err())
        {
            record_decision(/*intended=*/true,
                            /*allowed=*/false,
                            "order could not be built: " + request.error().describe());
            report.outcome = RunReport::Outcome::BLOCKED_BY_GUARD;
            report.summary = "Wanted to " +
                             std::string(live::to_string(side)) +
                             " but could not build the order: " +
                             request.error().describe();
            report.detail  = report.summary;
            return finish(report);
        }

        GuardContext context;
        context.config                   = &config_;
        context.cost_model               = &cost_model_;
        context.now                      = now;
        context.today                    = today;
        context.request                  = request.value();
        context.ltp                      = ltp.value();
        context.available_funds          = funds.value().available_cash;
        context.settled_holding_quantity = settled;
        context.total_holding_quantity   = total_held;
        context.orders_today             = orders_today.value();
        context.equity                   = report.equity;
        context.kill_file                = kill_path();
        context.halt_file                = halt_path();

        report.guard_outcome      = guards_.run(context);
        report.order_reference_id = request.value().order_reference_id;

        // Our own database is checked as well as the broker's order list: a crash between
        // placing and recording leaves evidence on one side or the other.
        if (store_ && store_->is_open())
        {
            auto seen = store_->has_order_with_reference(request.value().order_reference_id);
            if (seen.is_ok() && seen.value())
            {
                report.guard_outcome.allowed = false;
                report.guard_outcome.verdicts.push_back(Verdict::reject(
                    "StateStore",
                    "an order with reference '" +
                        request.value().order_reference_id +
                        "' is already recorded locally; this run has already happened"));
            }
        }

        if (!report.guard_outcome.allowed)
        {
            record_decision(/*intended=*/true, /*allowed=*/false, report.guard_outcome.describe());
            report.outcome = RunReport::Outcome::BLOCKED_BY_GUARD;
            std::string first_reason;
            for (const Verdict* rejection : report.guard_outcome.rejections())
            {
                if (first_reason.empty())
                {
                    first_reason = rejection->guard_name + ": " + rejection->reason;
                }
            }
            report.summary = "Wanted to " +
                             std::string(live::to_string(side)) +
                             " " +
                             std::to_string(request.value().quantity) +
                             " at " +
                             request.value().limit_price.to_string() +
                             ", blocked. " +
                             first_reason;
            report.detail  = "Guard verdicts:\n" + report.guard_outcome.describe();
            return finish(report);
        }

        // Real placement needs config AND the flag. Paper and dry_run do not.
        if (config_.mode == Mode::LIVE && !live_flag_present_)
        {
            record_decision(
                true,
                false,
                "live mode without --live; placement withheld\n" + report.guard_outcome.describe());
            report.outcome = RunReport::Outcome::BLOCKED_BY_GUARD;
            report.summary =
                "Every guard passed, but live mode also needs the --live flag. "
                "Nothing placed.";
            report.detail = report.summary;
            return finish(report);
        }

        if (config_.mode == Mode::DRY_RUN)
        {
            record_decision(true, true, report.guard_outcome.describe());
            report.outcome = RunReport::Outcome::NO_ACTION;
            report.summary = "dry_run: would have placed " +
                             std::string(live::to_string(side)) +
                             " " +
                             std::to_string(request.value().quantity) +
                             " " +
                             request.value().trading_symbol +
                             " at " +
                             request.value().limit_price.to_string() +
                             ". Sent nothing.";
            report.detail  = "Every guard passed:\n" + report.guard_outcome.describe();
            return finish(report);
        }

        // --- 5. execute ---
        auto executed = execute(request.value());
        if (executed.is_err())
        {
            record_decision(true,
                            true,
                            "execution failed: " +
                                executed.error().describe() +
                                "\n" +
                                report.guard_outcome.describe());
            report.outcome = RunReport::Outcome::FAILED;
            report.summary = "Order failed: " + executed.error().describe();
            report.detail  = report.summary;
            if (is_outcome_unknown(executed.error().code))
            {
                report.detail +=
                    "\nTHE OUTCOME IS UNKNOWN: an order may exist at the broker. "
                    "Reconcile by hand before running again.";
            }
            return finish(report);
        }

        // --- 6. persist ---
        record_decision(/*intended=*/true, /*allowed=*/true, report.guard_outcome.describe());
        report.broker_order_id = executed.value().broker_order_id;

        if (store_ && store_->is_open() && run_id != 0)
        {
            OrderRecord record;
            record.run_id             = run_id;
            record.trading_date       = today;
            record.placed_at          = clock_->now();
            record.order_reference_id = request.value().order_reference_id;
            record.broker_order_id    = executed.value().broker_order_id;
            record.trading_symbol     = request.value().trading_symbol;
            record.side               = live::to_string(request.value().side);
            record.quantity           = request.value().quantity;
            record.limit_price        = request.value().limit_price;
            record.state              = live::to_string(executed.value().state);
            record.status_message     = executed.value().status_message;

            auto order_id = store_->record_order(record);
            if (order_id.is_ok() && executed.value().filled_quantity > 0)
            {
                auto       charges = cost_model_.compute(request.value().side,
                                                         executed.value().average_fill_price,
                                                         executed.value().filled_quantity);
                FillRecord fill;
                fill.order_id  = order_id.value();
                fill.filled_at = clock_->now();
                fill.quantity  = executed.value().filled_quantity;
                fill.price     = executed.value().average_fill_price;
                fill.charges   = charges.is_ok() ? charges.value().total_charges() : Paise::zero();
                store_->record_fill(fill);
            }
        }

        report.outcome = RunReport::Outcome::ORDER_PLACED;
        report.summary = std::string(live::to_string(request.value().side)) +
                         " " +
                         std::to_string(request.value().quantity) +
                         " " +
                         request.value().trading_symbol +
                         " at " +
                         request.value().limit_price.to_string() +
                         " -> " +
                         live::to_string(executed.value().state) +
                         " (filled " +
                         std::to_string(executed.value().filled_quantity) +
                         "/" +
                         std::to_string(executed.value().quantity) +
                         ")";
        report.detail  = "Guard verdicts:\n" +
                         report.guard_outcome.describe() +
                         "\nBroker order id " +
                         executed.value().broker_order_id +
                         "\n" +
                         executed.value().status_message;
        return finish(report);
    }

}  // namespace hft_system::live
