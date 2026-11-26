#ifndef HFT_SYSTEM_DEPTHTYPES_H
#define HFT_SYSTEM_DEPTHTYPES_H

#include <cstdint>
#include <string>
#include <vector>

namespace hft_system
{

    struct PriceLevel
    {
        double price    = 0.0;
        double quantity = 0.0;  // 0 means "remove this level" in a diff
    };

    // One Binance diff-depth event ("depthUpdate"). It is a DIFF, not a book:
    // each level carries the new absolute quantity for that price, and 0 deletes the level.
    struct DepthUpdate
    {
        std::string             symbol;
        int64_t                 event_time_ms   = 0;  // "E"
        uint64_t                first_update_id = 0;  // "U"
        uint64_t                last_update_id  = 0;  // "u"
        std::vector<PriceLevel> bids;                 // "b"
        std::vector<PriceLevel> asks;                 // "a"
    };

    // A REST /api/v3/depth snapshot: a full book (up to `limit` levels per side) as of
    // lastUpdateId.
    struct DepthSnapshot
    {
        std::string             symbol;
        uint64_t                last_update_id = 0;
        std::vector<PriceLevel> bids;  // best (highest) first
        std::vector<PriceLevel> asks;  // best (lowest) first
    };

}  // namespace hft_system
#endif  // HFT_SYSTEM_DEPTHTYPES_H
