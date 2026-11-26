#include "../../../include/live/risk/guards/Guards.h"

#include <algorithm>
#include <filesystem>

namespace hft_system::live
{
    // --- Verdict and GuardChain --------------------------------------------------

    std::string Verdict::describe() const
    {
        return std::string(allowed() ? "ALLOW " : "REJECT ") + guard_name + ": " + reason;
    }

    void GuardChain::add(std::unique_ptr<IGuard> guard)
    {
        if (guard)
        {
            guards_.push_back(std::move(guard));
        }
    }

    std::vector<const Verdict*> GuardChain::Outcome::rejections() const
    {
        std::vector<const Verdict*> out;
        for (const Verdict& verdict : verdicts)
        {
            if (!verdict.allowed())
            {
                out.push_back(&verdict);
            }
        }
        return out;
    }

    std::string GuardChain::Outcome::describe() const
    {
        std::string out;
        for (const Verdict& verdict : verdicts)
        {
            out += "  " + verdict.describe() + "\n";
        }
        return out;
    }

    GuardChain::Outcome GuardChain::run(const GuardContext& context) const
    {
        Outcome outcome;
        outcome.verdicts.reserve(guards_.size());

        // An empty chain must not silently approve everything. That would be the single most
        // dangerous possible failure mode of this class.
        if (guards_.empty())
        {
            outcome.allowed = false;
            outcome.verdicts.push_back(Verdict::reject("GuardChain",
                                                       "no guards configured; refusing rather than "
                                                       "approving an unchecked order"));
            return outcome;
        }

        bool allowed = true;
        for (const auto& guard : guards_)
        {
            Verdict verdict = guard->check(context);
            if (!verdict.allowed())
            {
                allowed = false;
            }
            outcome.verdicts.push_back(std::move(verdict));
        }
        outcome.allowed = allowed;
        return outcome;
    }

    // --- SegmentGuard ------------------------------------------------------------

    Verdict SegmentGuard::check(const GuardContext& context) const
    {
        // These are compile-time constants on the request type, so this cannot currently fail.
        // It is asserted at runtime anyway, so that widening one of those enums breaks here
        // loudly rather than quietly permitting a new order kind.
        static_assert(PlaceLimitOrderRequest::kExchange == Exchange::NSE);
        static_assert(PlaceLimitOrderRequest::kSegment == Segment::CASH);
        static_assert(PlaceLimitOrderRequest::kProduct == Product::CNC);
        static_assert(PlaceLimitOrderRequest::kOrderType == OrderType::LIMIT);
        static_assert(PlaceLimitOrderRequest::kValidity == Validity::DAY);

        if (context.request.trading_symbol.empty())
        {
            return Verdict::reject(name(), "no trading symbol on the request");
        }
        if (context.config !=
            nullptr &&
            context.request.trading_symbol != context.config->instrument.trading_symbol)
        {
            return Verdict::reject(name(),
                                   "request symbol '" +
                                       context.request.trading_symbol +
                                       "' is not the configured instrument '" +
                                       context.config->instrument.trading_symbol +
                                       "'");
        }

        return Verdict::allow(
            name(),
            std::string("NSE / CASH / CNC / LIMIT / DAY for ") + context.request.trading_symbol);
    }

    // --- PositionGuard -----------------------------------------------------------

    Verdict PositionGuard::check(const GuardContext& context) const
    {
        const std::int64_t held = context.total_holding_quantity;

        if (context.request.side == Side::BUY)
        {
            if (held > 0)
            {
                return Verdict::reject(name(),
                                       "already holding " +
                                           std::to_string(held) +
                                           " shares; at most one open position is allowed");
            }
            return Verdict::allow(name(), "flat, so a new position is permitted");
        }

        // Selling. Only settled stock can be delivered, so T1 quantity does not count.
        if (context.settled_holding_quantity < context.request.quantity)
        {
            return Verdict::reject(
                name(),
                "cannot sell " +
                    std::to_string(context.request.quantity) +
                    ": only " +
                    std::to_string(context.settled_holding_quantity) +
                    " settled (total held " +
                    std::to_string(held) +
                    "). Short selling is not permitted and unsettled T1 stock cannot be "
                    "delivered.");
        }
        return Verdict::allow(name(),
                              "selling " +
                                  std::to_string(context.request.quantity) +
                                  " of " +
                                  std::to_string(context.settled_holding_quantity) +
                                  " settled shares");
    }

    // --- OneOrderPerDayGuard -----------------------------------------------------

    Verdict OneOrderPerDayGuard::check(const GuardContext& context) const
    {
        if (context.request.order_reference_id.empty())
        {
            return Verdict::reject(name(),
                                   "the request has no order reference tag, so a duplicate "
                                   "could not be detected");
        }

        // The tag is deterministic for a given date, side and symbol, so finding it among the
        // broker's own orders for today means this run already happened.
        for (const BrokerOrder& order : context.orders_today)
        {
            if (order.order_reference_id == context.request.order_reference_id)
            {
                return Verdict::reject(
                    name(),
                    "an order with tag '" +
                        context.request.order_reference_id +
                        "' already exists at the broker today (id " +
                        order.broker_order_id +
                        ", state " +
                        to_string(order.state) +
                        "); running twice in one day must not create two orders");
            }
        }

        // Any order at all today, even with a different tag, means the day's one order is used.
        if (!context.orders_today.empty())
        {
            return Verdict::reject(name(),
                                   "the broker already reports " +
                                       std::to_string(context.orders_today.size()) +
                                       " order(s) today; at most one new order per "
                                       "trading day is allowed");
        }

        return Verdict::allow(
            name(),
            "no orders yet today, and tag '" + context.request.order_reference_id + "' is unused");
    }

    // --- PriceSanityGuard --------------------------------------------------------

    Verdict PriceSanityGuard::check(const GuardContext& context) const
    {
        if (context.config == nullptr)
        {
            return Verdict::reject(name(), "no config available");
        }
        const LiveConfig& config = *context.config;

        if (!context.request.limit_price.is_positive())
        {
            return Verdict::reject(
                name(),
                "limit price " + context.request.limit_price.to_string() + " is not positive");
        }
        if (!context.ltp.price.is_positive())
        {
            return Verdict::reject(name(),
                                   "no usable live price for " + context.request.trading_symbol);
        }

        // Age of the live price. This is why the quote endpoint is used rather than the LTP
        // endpoint: without a timestamp there is no age, and a limit derived from a price of
        // unknown age is exactly the uncertainty constraint 7 says to refuse.
        const auto age_seconds =
            std::chrono::duration_cast<std::chrono::seconds>(context.now - context.ltp.as_of)
                .count();
        if (age_seconds < 0)
        {
            return Verdict::reject(name(),
                                   "live price is timestamped " +
                                       format_ist(context.ltp.as_of) +
                                       ", which is in the future relative to " +
                                       format_ist(context.now));
        }
        if (age_seconds > config.risk.max_ltp_age_seconds)
        {
            return Verdict::reject(name(),
                                   "live price is " +
                                       std::to_string(age_seconds) +
                                       "s old (limit " +
                                       std::to_string(config.risk.max_ltp_age_seconds) +
                                       "s), observed at " +
                                       format_ist(context.ltp.as_of));
        }

        // The tick grid. The tick size comes from config or the instrument master, never a
        // hardcoded guess, so a zero tick is a configuration error rather than a default.
        const Paise tick = config.instrument.tick_size;
        if (!tick.is_positive())
        {
            return Verdict::reject(name(),
                                   "configured tick size is " +
                                       tick.to_string() +
                                       "; a live limit price cannot be validated without it");
        }
        if (!is_on_tick(context.request.limit_price, tick))
        {
            return Verdict::reject(name(),
                                   "limit price " +
                                       context.request.limit_price.to_string() +
                                       " is not a multiple of the tick size " +
                                       tick.to_string());
        }

        // The band, measured against the live price.
        const Paise allowed_move =
            apply_rate(context.ltp.price, config.risk.price_band, Rounding::DOWN);
        const Paise difference = context.request.limit_price > context.ltp.price
                                     ? context.request.limit_price - context.ltp.price
                                     : context.ltp.price - context.request.limit_price;
        if (difference > allowed_move)
        {
            return Verdict::reject(name(),
                                   "limit price " +
                                       context.request.limit_price.to_string() +
                                       " is " +
                                       difference.to_string() +
                                       " away from the live "
                                       "price " +
                                       context.ltp.price.to_string() +
                                       ", which exceeds the " +
                                       config.risk.price_band.to_percent_string() +
                                       "% band of " +
                                       allowed_move.to_string());
        }

        return Verdict::allow(name(),
                              "limit " +
                                  context.request.limit_price.to_string() +
                                  " is within " +
                                  allowed_move.to_string() +
                                  " of the live " +
                                  context.ltp.price.to_string() +
                                  " (" +
                                  std::to_string(age_seconds) +
                                  "s old) and on the " +
                                  tick.to_string() +
                                  " tick grid");
    }

    // --- CashGuard ---------------------------------------------------------------

    Verdict CashGuard::check(const GuardContext& context) const
    {
        if (context.config == nullptr || context.cost_model == nullptr)
        {
            return Verdict::reject(name(), "no config or cost model available");
        }
        if (context.request.quantity <= 0)
        {
            return Verdict::reject(
                name(),
                "quantity " + std::to_string(context.request.quantity) + " is not positive");
        }

        auto costs = context.cost_model->compute(
            context.request.side, context.request.limit_price, context.request.quantity);
        if (costs.is_err())
        {
            return Verdict::reject(name(), "could not compute costs: " + costs.error().message);
        }

        // A sell brings money in, so there is nothing to afford. The fees come out of the
        // proceeds, and PositionGuard has already confirmed the stock is there to deliver.
        if (context.request.side == Side::SELL)
        {
            return Verdict::allow(name(),
                                  "sell brings in " +
                                      costs.value().net_credit_for_sell().to_string() +
                                      " net of " +
                                      costs.value().total_charges().to_string() +
                                      " charges");
        }

        const Paise required = costs.value().net_debit_for_buy();

        // Constraint 3: min(broker funds, capital cap). The broker is the source of truth for
        // what is actually available; the cap is the promise about how much of it may be used.
        const Paise cap     = context.config->risk.capital_cap;
        const Paise budget  = std::min(context.available_funds, cap);
        const char* binding = context.available_funds < cap ? "broker funds" : "capital cap";

        if (required > budget)
        {
            return Verdict::reject(name(),
                                   "total cost " +
                                       required.to_string() +
                                       " (turnover " +
                                       costs.value().turnover.to_string() +
                                       " plus " +
                                       costs.value().total_charges().to_string() +
                                       " charges) exceeds the " +
                                       binding +
                                       " of " +
                                       budget.to_string() +
                                       " [broker funds " +
                                       context.available_funds.to_string() +
                                       ", cap " +
                                       cap.to_string() +
                                       "]");
        }

        // Also honour the per-order notional ceiling.
        if (costs.value().turnover > context.config->risk.max_order_notional)
        {
            return Verdict::reject(name(),
                                   "turnover " +
                                       costs.value().turnover.to_string() +
                                       " exceeds the per-order notional limit of " +
                                       context.config->risk.max_order_notional.to_string());
        }

        return Verdict::allow(name(),
                              "total cost " +
                                  required.to_string() +
                                  " fits the " +
                                  binding +
                                  " of " +
                                  budget.to_string() +
                                  " (" +
                                  costs.value().describe() +
                                  ")");
    }

    // --- KillSwitchGuard ---------------------------------------------------------

    Verdict KillSwitchGuard::check(const GuardContext& context) const
    {
        if (context.kill_file.empty())
        {
            return Verdict::reject(name(),
                                   "no kill switch path configured, so the kill switch "
                                   "could not be checked");
        }
        std::error_code ec;
        if (std::filesystem::exists(context.kill_file, ec))
        {
            return Verdict::reject(name(),
                                   "kill switch file '" +
                                       context.kill_file +
                                       "' exists; placing nothing. Delete it to resume.");
        }
        if (ec)
        {
            return Verdict::reject(name(),
                                   "could not check the kill switch file '" +
                                       context.kill_file +
                                       "': " +
                                       ec.message());
        }
        return Verdict::allow(name(), "no kill switch at '" + context.kill_file + "'");
    }

    // --- DrawdownGuard -----------------------------------------------------------

    Verdict DrawdownGuard::check(const GuardContext& context) const
    {
        if (context.config == nullptr)
        {
            return Verdict::reject(name(), "no config available");
        }
        if (context.halt_file.empty())
        {
            return Verdict::reject(name(),
                                   "no halt path configured, so the halt flag could not "
                                   "be checked");
        }

        std::error_code ec;
        if (std::filesystem::exists(context.halt_file, ec))
        {
            return Verdict::reject(name(),
                                   "halt file '" +
                                       context.halt_file +
                                       "' exists; refusing to trade until it is deleted "
                                       "manually.");
        }
        if (ec)
        {
            return Verdict::reject(
                name(),
                "could not check the halt file '" + context.halt_file + "': " + ec.message());
        }

        const Paise floor = context.config->risk.drawdown_floor;
        if (context.equity < floor)
        {
            return Verdict::reject(name(),
                                   "equity " +
                                       context.equity.to_string() +
                                       " is below the drawdown floor " +
                                       floor.to_string() +
                                       "; the run must create the halt file and stop");
        }

        return Verdict::allow(name(),
                              "equity " +
                                  context.equity.to_string() +
                                  " is above the drawdown floor " +
                                  floor.to_string());
    }

    // --- the default chain -------------------------------------------------------

    GuardChain make_default_guard_chain()
    {
        GuardChain chain;
        // Flags first: they are absolute and cost nothing to check.
        chain.add(std::make_unique<KillSwitchGuard>());
        chain.add(std::make_unique<DrawdownGuard>());
        // Then structural facts about what is being asked.
        chain.add(std::make_unique<SegmentGuard>());
        chain.add(std::make_unique<OneOrderPerDayGuard>());
        chain.add(std::make_unique<PositionGuard>());
        // Then the checks that need live market data and arithmetic.
        chain.add(std::make_unique<PriceSanityGuard>());
        chain.add(std::make_unique<CashGuard>());
        return chain;
    }

}  // namespace hft_system::live
