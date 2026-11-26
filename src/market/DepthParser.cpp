#include "../../include/market/DepthParser.h"
#include "simdjson.h"
#include <exception>
#include <stdexcept>

namespace hft_system
{

    // Reads one ["price","qty"] level.
    // Fix: the old code called level.at(0) and then level.at(1) on the same On-Demand array.
    // simdjson documents array::at() as callable only once per array instance (the array is a
    // forward-only iterator and at() does not rewind it), so the second call read from an invalid
    // position: std::bad_alloc at -O3, an assertion failure at -O0. Iterating forward once over
    // the two elements is the supported way to read them.
    static PriceLevel read_level_naive(simdjson::ondemand::value level)
    {
        std::string_view fields[2];
        size_t count = 0;
        for (auto element : level.get_array())
        {
            if (count < 2)
                fields[count] = element.get_string().value();
            ++count;
        }
        if (count != 2)
            throw std::runtime_error("price level must be [price, quantity]");
        return {std::stod(std::string(fields[0])), std::stod(std::string(fields[1]))};
    }

    ParseResult parse_depth_update_naive(const std::string &message, DepthUpdate &out, std::string *error)
    {
        try
        {
            simdjson::padded_string padded_message(message);
            simdjson::ondemand::parser parser;
            simdjson::ondemand::document doc = parser.iterate(padded_message);

            // Check for subscription confirmation first
            if (doc.find_field("result").error() == simdjson::SUCCESS)
                return ParseResult::Ack;

            std::string_view event_type;
            auto type_error = doc["e"].get_string().get(event_type);
            if (type_error == simdjson::NO_SUCH_FIELD || (type_error == simdjson::SUCCESS && event_type != "depthUpdate"))
                return ParseResult::Other;
            if (type_error)
                throw simdjson::simdjson_error(type_error); // not a JSON object at all

            std::string_view symbol_sv = doc["s"].get_string().value();
            out.symbol = symbol_sv;
            out.event_time_ms = doc["E"].get_int64();
            out.first_update_id = doc["U"].get_uint64();
            out.last_update_id = doc["u"].get_uint64();
            out.bids.clear();
            out.asks.clear();

            for (auto bid_level : doc["b"].get_array())
                out.bids.push_back(read_level_naive(bid_level.value()));
            for (auto ask_level : doc["a"].get_array())
                out.asks.push_back(read_level_naive(ask_level.value()));
            return ParseResult::Update;
        }
        catch (const std::exception &e)
        {
            if (error)
                *error = e.what();
            return ParseResult::Error;
        }
    }

} // namespace hft_system
