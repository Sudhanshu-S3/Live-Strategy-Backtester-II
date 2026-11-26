#include "../../include/market/DepthParser.h"

#include <charconv>
#include <cstring>
#include <exception>
#include <stdexcept>

#include "simdjson.h"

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
        size_t           count = 0;
        for (auto element : level.get_array())
        {
            if (count < 2)
            {
                fields[count] = element.get_string().value();
            }
            ++count;
        }
        if (count != 2)
        {
            throw std::runtime_error("price level must be [price, quantity]");
        }
        return {std::stod(std::string(fields[0])), std::stod(std::string(fields[1]))};
    }

    ParseResult parse_depth_update_naive(const std::string& message,
                                         DepthUpdate&       out,
                                         std::string*       error)
    {
        try
        {
            simdjson::padded_string      padded_message(message);
            simdjson::ondemand::parser   parser;
            simdjson::ondemand::document doc = parser.iterate(padded_message);

            // Check for subscription confirmation first
            if (doc.find_field("result").error() == simdjson::SUCCESS)
            {
                return ParseResult::Ack;
            }

            std::string_view event_type;
            auto             type_error = doc["e"].get_string().get(event_type);
            if (type_error ==
                simdjson::NO_SUCH_FIELD ||
                (type_error == simdjson::SUCCESS && event_type != "depthUpdate"))
            {
                return ParseResult::Other;
            }
            if (type_error)
            {
                throw simdjson::simdjson_error(type_error);  // not a JSON object at all
            }

            std::string_view symbol_sv = doc["s"].get_string().value();
            out.symbol                 = symbol_sv;
            out.event_time_ms          = doc["E"].get_int64();
            out.first_update_id        = doc["U"].get_uint64();
            out.last_update_id         = doc["u"].get_uint64();
            out.bids.clear();
            out.asks.clear();

            for (auto bid_level : doc["b"].get_array())
            {
                out.bids.push_back(read_level_naive(bid_level.value()));
            }
            for (auto ask_level : doc["a"].get_array())
            {
                out.asks.push_back(read_level_naive(ask_level.value()));
            }
            return ParseResult::Update;
        }
        catch (const std::exception& e)
        {
            if (error)
            {
                *error = e.what();
            }
            return ParseResult::Error;
        }
    }

    // ---------------------------------------------------------------------------------------------
    // DepthParser: same output, no per-message allocation once the buffers have grown.

    namespace
    {
        bool to_double(std::string_view text,
                       double&          out)
        {
            const char* end = text.data() + text.size();
            auto [ptr, ec]  = std::from_chars(text.data(), end, out);
            return ec == std::errc() && ptr == end;
        }

        // Reads [["price","qty"], ...] into `out` (cleared first, capacity kept).
        simdjson::error_code read_levels(simdjson::ondemand::array levels,
                                         std::vector<PriceLevel>&  out)
        {
            out.clear();
            for (auto level : levels)
            {
                simdjson::ondemand::array pair;
                if (auto err = level.get_array().get(pair))
                {
                    return err;
                }
                std::string_view fields[2];
                size_t           count = 0;
                for (auto element : pair)  // forward iteration, see read_level_naive
                {
                    std::string_view text;
                    if (auto err = element.get_string().get(text))
                    {
                        return err;
                    }
                    if (count < 2)
                    {
                        fields[count] = text;
                    }
                    ++count;
                }
                PriceLevel parsed;
                if (count !=
                    2 ||
                    !to_double(fields[0], parsed.price) ||
                    !to_double(fields[1], parsed.quantity))
                {
                    return simdjson::NUMBER_ERROR;
                }
                out.push_back(parsed);
            }
            return simdjson::SUCCESS;
        }

        ParseResult fail(std::string*         error,
                         simdjson::error_code err)
        {
            if (error)
            {
                *error = simdjson::error_message(err);
            }
            return ParseResult::Error;
        }
    }  // namespace

    simdjson::error_code DepthParser::iterate(std::string_view              json,
                                              simdjson::ondemand::document& doc)
    {
        // simdjson reads up to SIMDJSON_PADDING bytes past the end of the input, so copy the
        // message into a buffer that has that much room. The buffer only grows, so after the
        // largest message has been seen there is no allocation here.
        const size_t needed = json.size() + simdjson::SIMDJSON_PADDING;
        if (padded_.size() < needed)
        {
            padded_.resize(needed);
        }
        std::memcpy(padded_.data(), json.data(), json.size());
        std::memset(padded_.data() + json.size(), 0, simdjson::SIMDJSON_PADDING);
        return parser_.iterate(padded_.data(), json.size(), padded_.size()).get(doc);
    }

    ParseResult DepthParser::parse(std::string_view message,
                                   DepthUpdate&     out,
                                   std::string*     error)
    {
        simdjson::ondemand::document doc;
        simdjson::ondemand::object   obj;
        if (auto err = iterate(message, doc))
        {
            return fail(error, err);
        }
        if (auto err = doc.get_object().get(obj))
        {
            return fail(error, err);
        }

        // One pass over the fields, in whatever order they come (Binance sends e,E,s,U,u,b,a).
        bool is_depth_update = false;
        for (auto field : obj)
        {
            std::string_view key;
            if (auto err = field.escaped_key().get(key))
            {
                return fail(error, err);
            }
            simdjson::error_code err = simdjson::SUCCESS;
            if (key == "result")
            {
                return ParseResult::Ack;
            }
            if (key == "e")
            {
                std::string_view type;
                if ((err = field.value().get_string().get(type)))
                {
                    return fail(error, err);
                }
                if (type != "depthUpdate")
                {
                    return ParseResult::Other;
                }
                is_depth_update = true;
            }
            else if (key == "E")
            {
                err = field.value().get_int64().get(out.event_time_ms);
            }
            else if (key == "s")
            {
                std::string_view symbol;
                if (!(err = field.value().get_string().get(symbol)))
                {
                    out.symbol.assign(symbol);  // reuses the string's capacity
                }
            }
            else if (key == "U")
            {
                err = field.value().get_uint64().get(out.first_update_id);
            }
            else if (key == "u")
            {
                err = field.value().get_uint64().get(out.last_update_id);
            }
            else if (key == "b" || key == "a")
            {
                simdjson::ondemand::array levels;
                if (!(err = field.value().get_array().get(levels)))
                {
                    err = read_levels(levels, key == "b" ? out.bids : out.asks);
                }
            }
            if (err)
            {
                return fail(error, err);
            }
        }
        return is_depth_update ? ParseResult::Update : ParseResult::Other;
    }

    bool DepthParser::parse_snapshot(std::string_view   body,
                                     const std::string& symbol,
                                     DepthSnapshot&     out,
                                     std::string*       error)
    {
        simdjson::ondemand::document doc;
        simdjson::ondemand::object   obj;
        auto                         err = iterate(body, doc);
        if (!err)
        {
            err = doc.get_object().get(obj);
        }
        bool has_id = false;
        out.symbol  = symbol;
        out.bids.clear();
        out.asks.clear();
        if (!err)
        {
            for (auto field : obj)
            {
                std::string_view key;
                if ((err = field.escaped_key().get(key)))
                {
                    break;
                }
                if (key == "lastUpdateId")
                {
                    err    = field.value().get_uint64().get(out.last_update_id);
                    has_id = !err;
                }
                else if (key == "bids" || key == "asks")
                {
                    simdjson::ondemand::array levels;
                    if (!(err = field.value().get_array().get(levels)))
                    {
                        err = read_levels(levels, key == "bids" ? out.bids : out.asks);
                    }
                }
                if (err)
                {
                    break;
                }
            }
        }
        if (err || !has_id)
        {
            if (error)
            {
                *error =
                    err ? simdjson::error_message(err)
                        : "no lastUpdateId (error response?): " + std::string(body.substr(0, 200));
            }
            return false;
        }
        return true;
    }

}  // namespace hft_system
