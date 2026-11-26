#ifndef HFT_SYSTEM_LIVE_GUARDS_H
#define HFT_SYSTEM_LIVE_GUARDS_H

#include "../Guard.h"

// The seven guards. Every proposed order passes through all of them, and each one logs its
// verdict with a reason.
//
// They are declared together in this one header rather than in seven separate ones purely to
// keep the file count down while each class stays small; say the word and they split cleanly,
// one per file, since nothing here depends on them sharing a header.

namespace hft_system::live
{

    // Rejects anything that is not NSE equity CNC delivery.
    //
    // Mostly this is a belt-and-braces check: the request type cannot express a market,
    // intraday or F&O order in the first place, because those enums have a single value each.
    // This guard exists so that if someone ever widens one of those enums, there is a second
    // place that has to be changed deliberately before a different order can reach the broker.
    class SegmentGuard : public IGuard
    {
    public:
        const char* name() const override
        {
            return "SegmentGuard";
        }

        Verdict check(const GuardContext& context) const override;
    };

    // At most one open position, and never a sell of stock we do not hold settled.
    class PositionGuard : public IGuard
    {
    public:
        const char* name() const override
        {
            return "PositionGuard";
        }

        Verdict check(const GuardContext& context) const override;
    };

    // At most one new order per trading day, enforced by looking for this run's deterministic
    // tag among the broker's own orders for today. The broker is the source of truth, so a
    // second run on the same day finds the first run's order and refuses.
    class OneOrderPerDayGuard : public IGuard
    {
    public:
        const char* name() const override
        {
            return "OneOrderPerDayGuard";
        }

        Verdict check(const GuardContext& context) const override;
    };

    // The limit price must be sane relative to the live price, the live price must be recent,
    // and the limit must sit exactly on the instrument's tick grid.
    //
    // This is the guard that makes live data a safety input: without a fresh, timestamped
    // price there is nothing to sanity-check the limit against.
    class PriceSanityGuard : public IGuard
    {
    public:
        const char* name() const override
        {
            return "PriceSanityGuard";
        }

        Verdict check(const GuardContext& context) const override;
    };

    // Total cost including every fee must not exceed min(broker funds, capital cap).
    // Uses the same CostModel the execution path uses, so the number checked here is the
    // number that actually gets charged.
    class CashGuard : public IGuard
    {
    public:
        const char* name() const override
        {
            return "CashGuard";
        }

        Verdict check(const GuardContext& context) const override;
    };

    // If state/KILL exists: place nothing. The runner separately cancels our own open orders.
    class KillSwitchGuard : public IGuard
    {
    public:
        const char* name() const override
        {
            return "KillSwitchGuard";
        }

        Verdict check(const GuardContext& context) const override;
    };

    // If state/HALT exists, or equity has fallen below the drawdown floor: place nothing.
    // The runner is responsible for creating HALT on a breach; this guard only refuses.
    class DrawdownGuard : public IGuard
    {
    public:
        const char* name() const override
        {
            return "DrawdownGuard";
        }

        Verdict check(const GuardContext& context) const override;
    };

    // Builds a chain containing all seven, in the order they are cheapest to evaluate and
    // most absolute: flags first, then structural checks, then the arithmetic.
    GuardChain make_default_guard_chain();

}  // namespace hft_system::live

#endif  // HFT_SYSTEM_LIVE_GUARDS_H
