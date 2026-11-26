#ifndef HFT_SYSTEM_LIVE_GUARD_H
#define HFT_SYSTEM_LIVE_GUARD_H

#include <memory>
#include <string>
#include <vector>

#include "../broker/BrokerTypes.h"
#include "../broker/CostModel.h"
#include "../config/LiveConfig.h"
#include "../core/Clock.h"
#include "../core/Money.h"

namespace hft_system::live
{

    // What a guard decided, and why. The reason is never optional: the spec requires every
    // guard's verdict to be logged, and a rejection nobody can explain is a rejection nobody
    // can fix.
    struct Verdict
    {
        enum class Outcome
        {
            ALLOW,
            REJECT
        };

        Outcome     outcome = Outcome::REJECT;  // default to refusing: fail safe, not fail open
        std::string guard_name;
        std::string reason;

        bool allowed() const
        {
            return outcome == Outcome::ALLOW;
        }

        static Verdict allow(std::string guard_name,
                             std::string reason)
        {
            return Verdict{Outcome::ALLOW, std::move(guard_name), std::move(reason)};
        }

        static Verdict reject(std::string guard_name,
                              std::string reason)
        {
            return Verdict{Outcome::REJECT, std::move(guard_name), std::move(reason)};
        }

        std::string describe() const;
    };

    // Everything a guard is allowed to look at, gathered once so that every guard reasons
    // about the same snapshot rather than each re-querying the broker and possibly seeing
    // different states.
    struct GuardContext
    {
        const LiveConfig* config     = nullptr;
        const CostModel*  cost_model = nullptr;

        Instant now;
        IstDate today{};

        // The order being proposed.
        PlaceLimitOrderRequest request;

        // Live market state. The LTP's own timestamp is what PriceSanityGuard checks the age
        // against — this is where live data becomes a safety input rather than decoration.
        Ltp ltp;

        // Broker state, fetched fresh this run. The broker is the source of truth.
        Paise        available_funds;
        std::int64_t settled_holding_quantity = 0;
        std::int64_t total_holding_quantity   = 0;

        // Every order the broker reports for today, used for the idempotency check.
        std::vector<BrokerOrder> orders_today;

        // Current equity, for the drawdown check.
        Paise equity;

        // Absolute paths of the flag files.
        std::string kill_file;
        std::string halt_file;
    };

    class IGuard
    {
    public:
        virtual ~IGuard()                = default;
        virtual const char* name() const = 0;

        // Guards must not mutate the context and must not perform I/O beyond checking for the
        // existence of their own flag file. Anything that needs the network belongs upstream,
        // in the context.
        virtual Verdict check(const GuardContext& context) const = 0;
    };

    // Runs every guard and collects all verdicts.
    //
    // Deliberately does NOT stop at the first rejection: knowing that an order failed three
    // guards rather than one is worth the negligible cost, because it is the difference
    // between fixing a config value and fixing the wrong config value. The order is allowed
    // only if every guard allowed it.
    class GuardChain
    {
    public:
        void add(std::unique_ptr<IGuard> guard);

        struct Outcome
        {
            bool                 allowed = false;
            std::vector<Verdict> verdicts;

            // Only the rejections, for an alert that has to be short.
            std::vector<const Verdict*> rejections() const;
            std::string                 describe() const;
        };

        Outcome run(const GuardContext& context) const;

        std::size_t size() const
        {
            return guards_.size();
        }

    private:
        std::vector<std::unique_ptr<IGuard>> guards_;
    };

}  // namespace hft_system::live

#endif  // HFT_SYSTEM_LIVE_GUARD_H
