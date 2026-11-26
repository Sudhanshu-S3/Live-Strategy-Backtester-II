#include "../../include/market/DepthCapture.h"

#include <fstream>
#include <stdexcept>

#include "simdjson.h"

namespace hft_system
{

    std::string make_snapshot_line(const std::string& symbol,
                                   SnapshotPurpose    purpose,
                                   size_t             depth,
                                   int64_t            recv_ms,
                                   const std::string& body)
    {
        return R"({"snapshot":")" +
               symbol +
               R"(","purpose":")" +
               (purpose == SnapshotPurpose::Sync ? "sync" : "checkpoint") +
               R"(","depth":)" +
               std::to_string(depth) +
               R"(,"recv_ms":)" +
               std::to_string(recv_ms) +
               R"(,"data":)" +
               body +
               "}";
    }

    std::vector<CaptureRecord> load_capture(const std::string& path)
    {
        std::ifstream in(path);
        if (!in)
        {
            throw std::runtime_error("cannot open capture " + path);
        }

        std::vector<CaptureRecord> records;
        simdjson::ondemand::parser parser;
        std::string                line;
        size_t                     line_no = 0;
        while (std::getline(in, line))
        {
            ++line_no;
            if (line.empty())
            {
                continue;
            }
            CaptureRecord rec;
            if (line.rfind(R"({"snapshot":)", 0) != 0)
            {
                rec.text = std::move(line);
                records.push_back(std::move(rec));
                continue;
            }
            simdjson::padded_string      padded(line);
            simdjson::ondemand::document doc;
            std::string_view             symbol, purpose, data;
            uint64_t                     depth = 0;
            auto                         err   = parser.iterate(padded).get(doc);
            if (!err)
            {
                err = doc["snapshot"].get_string().get(symbol);
            }
            if (!err)
            {
                err = doc["purpose"].get_string().get(purpose);
            }
            if (!err)
            {
                err = doc["depth"].get_uint64().get(depth);
            }
            if (!err)
            {
                err = doc["data"].raw_json().get(data);
            }
            if (err)
            {
                throw std::runtime_error("capture line " +
                                         std::to_string(line_no) +
                                         ": " +
                                         simdjson::error_message(err));
            }
            rec.is_snapshot = true;
            rec.symbol      = symbol;
            rec.purpose = purpose == "sync" ? SnapshotPurpose::Sync : SnapshotPurpose::Checkpoint;
            rec.depth   = depth;
            rec.text    = data;
            records.push_back(std::move(rec));
        }
        return records;
    }

}  // namespace hft_system
