#ifndef HFT_SYSTEM_LIVE_COSTMODEL_H
#define HFT_SYSTEM_LIVE_COSTMODEL_H

#include <string>

#include "../config/LiveConfig.h"
#include "../core/Money.h"
#include "../core/Result.h"
#include "BrokerTypes.h"  // for Side, which the broker layer and the cost model share

namespace hft_system::live
{

    // Every charge on one order, kept separately rather than pre-summed.
    //
    // The breakdown matters for two reasons. It gets logged and persisted, so a contract
    // note from the broker can be reconciled line by line against what we predicted; and
    // the backtest report needs total costs as a share of gross P&L, which on a ₹1000
    // account is the number that decides whether the strategy could ever have worked.
    struct CostBreakdown
    {
        Paise turnover;  // price * quantity, before any charges
        Paise brokerage;
        Paise stt;
        Paise exchange_txn;
        Paise sebi_fee;
        Paise stamp_duty;  // buy only
        Paise gst;         // on brokerage + exchange_txn + sebi_fee
        Paise dp_charge;   // sell only, flat per scrip

        // Sum of every charge above, excluding turnover.
        Paise total_charges() const;

        // What leaves the account for a buy: turnover + charges.
        // What arrives for a sell: turnover - charges.
        Paise net_debit_for_buy() const;
        Paise net_credit_for_sell() const;

        // One line per charge, for the decision log. No secrets, safe to persist or alert.
        std::string describe() const;
    };

    // Computes all charges for a single order from the configured rates.
    //
    // Used identically in backtest, paper and the live risk checks. That is the whole
    // point: the CashGuard must reason about the same number that actually gets charged,
    // or the ₹1000 cap is a cap on the wrong quantity.
    class CostModel
    {
    public:
        explicit CostModel(CostConfig config);

        // `price` is the per-share price (limit price when sizing an order, fill price
        // when recording one). `quantity` is a whole number of shares; fractional
        // quantities do not exist in the NSE cash segment.
        //
        // Fails with INVALID_REQUEST on a negative quantity or a non-positive price,
        // rather than returning a zero cost that would let a nonsense order look free.
        Result<CostBreakdown> compute(Side         side,
                                      Paise        price,
                                      std::int64_t quantity) const;

        // The largest whole quantity whose net debit (turnover plus every charge) fits
        // within `budget` at the given price.
        //
        // This is sizing done the safe way round. Dividing the budget by the price and
        // then checking the cost afterwards tends to produce an order that is one share
        // too big, because the charges depend on the quantity being solved for. This
        // searches for the answer and verifies it, so the returned quantity is
        // guaranteed to satisfy compute(...).net_debit_for_buy() <= budget.
        //
        // Returns 0 when not even one share fits. That is not an error: it is the
        // correct answer for a ₹1000 account looking at an expensive share.
        Result<std::int64_t> max_affordable_buy_quantity(Paise price,
                                                         Paise budget) const;

        const CostConfig& config() const
        {
            return config_;
        }

    private:
        CostConfig config_;
    };

}  // namespace hft_system::live

#endif  // HFT_SYSTEM_LIVE_COSTMODEL_H
