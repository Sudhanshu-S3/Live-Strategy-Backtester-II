#ifndef HFT_SYSTEM_BINANCEREST_H
#define HFT_SYSTEM_BINANCEREST_H

#include <string>

namespace hft_system
{
    // Blocking HTTPS GET https://<host>/api/v3/depth?symbol=<symbol>&limit=<limit>.
    // TLS peer and host-name verification are on (libcurl's default, not disabled anywhere).
    // Returns the response body. Throws std::runtime_error on a transport error or a non-200
    // status.
    std::string fetch_depth_snapshot(const std::string& host,
                                     const std::string& symbol,
                                     int                limit);

}  // namespace hft_system
#endif  // HFT_SYSTEM_BINANCEREST_H
