#ifndef HFT_SYSTEM_DEPTHPARSER_H
#define HFT_SYSTEM_DEPTHPARSER_H

#include "DepthTypes.h"
#include <string>

namespace hft_system
{

    enum class ParseResult
    {
        Update, // a depthUpdate was parsed into `out`
        Ack,    // subscription confirmation {"result":null,"id":...}
        Other,  // valid JSON, but not a depth update
        Error   // malformed message; `error` (if given) says why
    };

    // Parses one raw Binance WebSocket text frame.
    // This is the simple version: it builds a new simdjson parser and a padded copy for every
    // message and converts numbers with std::stod(std::string(...)).
    ParseResult parse_depth_update_naive(const std::string &message, DepthUpdate &out, std::string *error = nullptr);

} // namespace hft_system
#endif // HFT_SYSTEM_DEPTHPARSER_H
