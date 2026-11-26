#include "../../../include/live/broker/CostModel.h"

#include <algorithm>
#include <utility>

namespace hft_system::live
{
    // to_string(Side) lives in BrokerTypes.cpp, alongside the rest of the broker enums.

    Paise CostBreakdown::total_charges() const
    {
        return brokerage + stt + exchange_txn + sebi_fee + stamp_duty + gst + dp_charge;
    }

    Paise CostBreakdown::net_debit_for_buy() const
    {
        return turnover + total_charges();
    }

    Paise CostBreakdown::net_credit_for_sell() const
    {
        return turnover - total_charges();
    }

    std::string CostBreakdown::describe() const
    {
        return "turnover=" +
               turnover.to_string() +
               " brokerage=" +
               brokerage.to_string() +
               " stt=" +
               stt.to_string() +
               " exchange=" +
               exchange_txn.to_string() +
               " sebi=" +
               sebi_fee.to_string() +
               " stamp=" +
               stamp_duty.to_string() +
               " gst=" +
               gst.to_string() +
               " dp=" +
               dp_charge.to_string() +
               " total_charges=" +
               total_charges().to_string();
    }

    CostModel::CostModel(CostConfig config) : config_(std::move(config)) {}

    Result<CostBreakdown> CostModel::compute(Side         side,
                                             Paise        price,
                                             std::int64_t quantity) const
    {
        if (quantity < 0)
        {
            return Result<CostBreakdown>::fail(
                ErrorCode::INVALID_REQUEST,
                "quantity must not be negative, got " + std::to_string(quantity));
        }
        if (!price.is_positive())
        {
            return Result<CostBreakdown>::fail(ErrorCode::INVALID_REQUEST,
                                               "price must be positive, got " + price.to_string());
        }

        CostBreakdown out;
        out.turnover = price * quantity;

        // A zero-quantity order costs nothing at all, including flat charges. Charging a
        // DP fee on an order that never existed would make the sizing search below
        // conclude that zero shares are unaffordable.
        if (quantity == 0)
        {
            return Result<CostBreakdown>::ok(out);
        }

        // Every charge rounds UP to the nearest paisa. This is deliberately the
        // pessimistic direction: the bot's own estimate of what an order costs should
        // never come out below what the broker actually debits, or the CashGuard would
        // approve an order that then overdraws the account. Being a paisa or two
        // conservative per charge is a price worth paying for that.
        //
        // TODO(verify) the real rounding: exchanges round STT and stamp duty to the
        // nearest rupee, not paisa. Confirm against a Groww contract note and adjust.
        constexpr Rounding kChargeRounding = Rounding::UP;

        out.brokerage = apply_rate(out.turnover, config_.brokerage_delivery, kChargeRounding);
        if (config_.brokerage_max_per_order.has_value())
        {
            // "X% or a flat ₹Y per order, whichever is lower."
            out.brokerage = std::min(out.brokerage, *config_.brokerage_max_per_order);
        }

        // STT applies to both sides for delivery equity.
        out.stt = apply_rate(out.turnover, config_.stt_rate, kChargeRounding);

        out.exchange_txn = apply_rate(out.turnover, config_.exchange_txn_rate, kChargeRounding);
        out.sebi_fee     = apply_rate(out.turnover, config_.sebi_fee_rate, kChargeRounding);

        // Stamp duty is charged on purchases only.
        out.stamp_duty = (side == Side::BUY)
                             ? apply_rate(out.turnover, config_.stamp_duty_rate, kChargeRounding)
                             : Paise::zero();

        // GST applies to the service charges, not to the statutory levies: brokerage plus
        // the exchange transaction charge plus the SEBI fee. It is NOT charged on STT or
        // on stamp duty, which are taxes in their own right.
        const Paise gst_base = out.brokerage + out.exchange_txn + out.sebi_fee;
        out.gst              = apply_rate(gst_base, config_.gst_rate, kChargeRounding);

        // The depository charge is a flat fee per scrip on the sell side, regardless of
        // quantity, because it is levied for moving shares out of the demat account.
        out.dp_charge = (side == Side::SELL) ? config_.dp_charge_per_sell_scrip : Paise::zero();

        return Result<CostBreakdown>::ok(out);
    }

    Result<std::int64_t> CostModel::max_affordable_buy_quantity(Paise price,
                                                                Paise budget) const
    {
        if (!price.is_positive())
        {
            return Result<std::int64_t>::fail(ErrorCode::INVALID_REQUEST,
                                              "price must be positive, got " + price.to_string());
        }
        if (budget.is_negative())
        {
            return Result<std::int64_t>::fail(
                ErrorCode::INVALID_REQUEST,
                "budget must not be negative, got " + budget.to_string());
        }

        // Ignoring charges, this many shares fit. Charges only ever reduce it, so it is a
        // safe upper bound for the search.
        const std::int64_t upper_bound = budget.raw() / price.raw();
        if (upper_bound <= 0)
        {
            return Result<std::int64_t>::ok(0);
        }

        // net_debit_for_buy is monotonically non-decreasing in quantity: turnover grows
        // linearly and every charge is a non-decreasing function of turnover. So the
        // affordable quantities form a prefix, and binary search finds its end.
        auto affordable = [&](std::int64_t quantity) -> bool
        {
            auto cost = compute(Side::BUY, price, quantity);
            if (cost.is_err())
            {
                return false;
            }
            return cost.value().net_debit_for_buy() <= budget;
        };

        std::int64_t low  = 0;            // always affordable: costs nothing
        std::int64_t high = upper_bound;  // may or may not be affordable

        if (affordable(high))
        {
            return Result<std::int64_t>::ok(high);
        }

        // Invariant: `low` is affordable, `high` is not.
        while (high - low > 1)
        {
            const std::int64_t mid = low + (high - low) / 2;
            if (affordable(mid))
            {
                low = mid;
            }
            else
            {
                high = mid;
            }
        }

        return Result<std::int64_t>::ok(low);
    }

}  // namespace hft_system::live
