#include "../../include/market/LocalOrderBook.h"

namespace hft_system
{

    namespace
    {
        template <typename Side>
        void set_level(Side&             side,
                       const PriceLevel& level)
        {
            if (level.quantity == 0.0)
            {
                side.erase(
                    level.price);  // qty 0 = delete (a no-op if the level is not in the book)
            }
            else
            {
                side.insert_or_assign(level.price, level.quantity);
            }
        }

        template <typename Side>
        void copy_top(const Side&              side,
                      size_t                   n,
                      std::vector<PriceLevel>& out)
        {
            out.clear();
            for (auto it = side.begin(); it != side.end() && out.size() < n; ++it)
            {
                out.push_back({it->first, it->second});
            }
        }

        void fnv1a(uint64_t&   h,
                   const void* data,
                   size_t      len)
        {
            const auto* p = static_cast<const unsigned char*>(data);
            for (size_t i = 0; i < len; ++i)
            {
                h ^= p[i];
                h *= 1099511628211ull;
            }
        }
    }  // namespace

    void LocalOrderBook::clear()
    {
        bids_.clear();
        asks_.clear();
        last_update_id_ = 0;
    }

    void LocalOrderBook::load_snapshot(const DepthSnapshot& snapshot)
    {
        clear();
        for (const auto& level : snapshot.bids)
        {
            set_level(bids_, level);
        }
        for (const auto& level : snapshot.asks)
        {
            set_level(asks_, level);
        }
        last_update_id_ = snapshot.last_update_id;
    }

    void LocalOrderBook::apply(const DepthUpdate& update)
    {
        for (const auto& level : update.bids)
        {
            set_level(bids_, level);
        }
        for (const auto& level : update.asks)
        {
            set_level(asks_, level);
        }
        last_update_id_ = update.last_update_id;
    }

    std::optional<PriceLevel> LocalOrderBook::best_bid() const
    {
        if (bids_.empty())
        {
            return std::nullopt;
        }
        return PriceLevel{bids_.begin()->first, bids_.begin()->second};
    }

    std::optional<PriceLevel> LocalOrderBook::best_ask() const
    {
        if (asks_.empty())
        {
            return std::nullopt;
        }
        return PriceLevel{asks_.begin()->first, asks_.begin()->second};
    }

    void LocalOrderBook::top_levels(size_t                   n,
                                    std::vector<PriceLevel>& bids,
                                    std::vector<PriceLevel>& asks) const
    {
        copy_top(bids_, n, bids);
        copy_top(asks_, n, asks);
    }

    uint64_t LocalOrderBook::checksum() const
    {
        uint64_t h = 1469598103934665603ull;
        fnv1a(h, &last_update_id_, sizeof(last_update_id_));
        for (const auto& [price, qty] : bids_)
        {
            fnv1a(h, &price, sizeof(price));
            fnv1a(h, &qty, sizeof(qty));
        }
        const char separator = '|';
        fnv1a(h, &separator, 1);
        for (const auto& [price, qty] : asks_)
        {
            fnv1a(h, &price, sizeof(price));
            fnv1a(h, &qty, sizeof(qty));
        }
        return h;
    }

}  // namespace hft_system
