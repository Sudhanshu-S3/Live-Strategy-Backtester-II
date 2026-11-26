#ifndef HFT_SYSTEM_DEPTHPARSER_H
#define HFT_SYSTEM_DEPTHPARSER_H

#include <string>
#include <string_view>

#include "DepthTypes.h"
#include "simdjson.h"

namespace hft_system
{

    enum class ParseResult
    {
        Update,  // a depthUpdate was parsed into `out`
        Ack,     // subscription confirmation {"result":null,"id":...}
        Other,   // valid JSON, but not a depth update
        Error    // malformed message; `error` (if given) says why
    };

    // Parses one raw Binance WebSocket text frame.
    // This is the simple version (the "before" in bench/parser_bench): it builds a new simdjson
    // parser and a padded copy for every message and converts numbers with
    // std::stod(std::string(...)).
    ParseResult parse_depth_update_naive(const std::string& message,
                                         DepthUpdate&       out,
                                         std::string*       error = nullptr);

    // The same parsing, without per-message allocation once warmed up:
    //  - one simdjson::ondemand::parser reused for every message (its internal buffers are kept),
    //  - one padded buffer reused for the message copy (simdjson needs SIMDJSON_PADDING readable
    //    bytes after the input),
    //  - numbers converted with std::from_chars directly on the string_view,
    //  - `out`'s vectors are cleared, not reallocated, so their capacity is reused.
    // Produces exactly the same DepthUpdate as parse_depth_update_naive (checked by tests).
    class DepthParser
    {
    public:
        ParseResult parse(std::string_view message,
                          DepthUpdate&     out,
                          std::string*     error = nullptr);

        // Parses a REST /api/v3/depth response body: {"lastUpdateId":..,"bids":[..],"asks":[..]}.
        bool parse_snapshot(std::string_view   body,
                            const std::string& symbol,
                            DepthSnapshot&     out,
                            std::string*       error = nullptr);

    private:
        simdjson::error_code iterate(std::string_view              json,
                                     simdjson::ondemand::document& doc);

        simdjson::ondemand::parser parser_;
        std::string                padded_;  // message copy + padding; only ever grows
    };

}  // namespace hft_system
#endif  // HFT_SYSTEM_DEPTHPARSER_H
