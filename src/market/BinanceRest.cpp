#include "../../include/market/BinanceRest.h"

#include <cpr/cpr.h>

#include <stdexcept>

namespace hft_system
{

    std::string fetch_depth_snapshot(const std::string& host,
                                     const std::string& symbol,
                                     int                limit)
    {
        cpr::Response r = cpr::Get(
            cpr::Url{
                "https://" + host + "/api/v3/depth"
        },
            cpr::Parameters{{"symbol", symbol}, {"limit", std::to_string(limit)}},
            cpr::Timeout{10000});
        if (r.error.code != cpr::ErrorCode::OK)
        {
            throw std::runtime_error("depth snapshot " + symbol + ": " + r.error.message);
        }
        if (r.status_code != 200)
        {
            throw std::runtime_error("depth snapshot " +
                                     symbol +
                                     ": HTTP " +
                                     std::to_string(r.status_code) +
                                     " " +
                                     r.text.substr(0, 200));
        }
        return std::move(r.text);
    }

}  // namespace hft_system
