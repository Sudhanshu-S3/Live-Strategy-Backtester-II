#ifndef HFT_SYSTEM_LOCALORDERBOOK_H
#define HFT_SYSTEM_LOCALORDERBOOK_H

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <vector>

#include "DepthTypes.h"

namespace hft_system
{

    // A persistent price-level book for one symbol (one entry per price, no individual orders).
    // Each side is a std::map kept sorted best-first, so the best bid/ask is begin().
    // This class only stores levels; the Binance sequencing rules live in DepthSync.
    class LocalOrderBook
    {
    public:
        void clear();

        // Replace the whole book with a REST snapshot.
        void load_snapshot(const DepthSnapshot& snapshot);

        // Apply one diff: each level's quantity is the new absolute quantity, 0 removes the level.
        // Sets last_update_id() to the event's u. (No sequence checks here.)
        void apply(const DepthUpdate& update);

        uint64_t last_update_id() const
        {
            return last_update_id_;
        }

        bool empty() const
        {
            return bids_.empty() && asks_.empty();
        }

        size_t bid_levels() const
        {
            return bids_.size();
        }

        size_t ask_levels() const
        {
            return asks_.size();
        }

        std::optional<PriceLevel> best_bid() const;
        std::optional<PriceLevel> best_ask() const;

        // The best `n` levels of each side, best first.
        void top_levels(size_t                   n,
                        std::vector<PriceLevel>& bids,
                        std::vector<PriceLevel>& asks) const;

        // FNV-1a hash of last_update_id and every (price, qty) on both sides, used to prove that
        // two runs ended with exactly the same book.
        uint64_t checksum() const;

    private:
        std::map<double, double, std::greater<double>> bids_;  // highest price first
        std::map<double, double>                       asks_;  // lowest price first
        uint64_t                                       last_update_id_ = 0;
    };

}  // namespace hft_system
#endif  // HFT_SYSTEM_LOCALORDERBOOK_H
