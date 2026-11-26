#include "../../include/market/DepthParser.h"
#include "simdjson.h"
#include <exception>

namespace hft_system
{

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
            if (doc["e"].get_string().get(event_type) != simdjson::SUCCESS || event_type != "depthUpdate")
                return ParseResult::Other;

            std::string_view symbol_sv = doc["s"].get_string().value();
            out.symbol = symbol_sv;
            out.event_time_ms = doc["E"].get_int64();
            out.first_update_id = doc["U"].get_uint64();
            out.last_update_id = doc["u"].get_uint64();
            out.bids.clear();
            out.asks.clear();

            for (auto bid_level : doc["b"].get_array())
            {
                auto level_array = bid_level.get_array();
                double price = std::stod(std::string(level_array.at(0).get_string().value()));
                double qty = std::stod(std::string(level_array.at(1).get_string().value()));
                out.bids.push_back({price, qty});
            }

            for (auto ask_level : doc["a"].get_array())
            {
                auto level_array = ask_level.get_array();
                double price = std::stod(std::string(level_array.at(0).get_string().value()));
                double qty = std::stod(std::string(level_array.at(1).get_string().value()));
                out.asks.push_back({price, qty});
            }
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
