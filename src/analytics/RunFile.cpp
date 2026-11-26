#include "../../include/analytics/RunFile.h"

#include <charconv>
#include <cstdio>
#include <filesystem>
#include <fstream>

#include "../../include/core/Log.h"

namespace hft_system
{
    namespace
    {
        // Shortest text that reads back as the same double; null for NaN and infinities,
        // which JSON cannot carry.
        void put_number(std::string& out,
                        double       value)
        {
            if (!std::isfinite(value))
            {
                out += "null";
                return;
            }
            char       buffer[32];
            const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
            out.append(buffer, result.ptr);
        }

        void put_string(std::string&       out,
                        const std::string& text)
        {
            out += '"';
            for (const char c : text)
            {
                switch (c)
                {
                    case '"':
                        out += "\\\"";
                        break;
                    case '\\':
                        out += "\\\\";
                        break;
                    case '\n':
                        out += "\\n";
                        break;
                    case '\r':
                        out += "\\r";
                        break;
                    case '\t':
                        out += "\\t";
                        break;
                    default:
                        if (static_cast<unsigned char>(c) < 0x20)
                        {
                            char escaped[8];
                            std::snprintf(
                                escaped, sizeof(escaped), "\\u%04x", static_cast<unsigned>(c));
                            out += escaped;
                        }
                        else
                        {
                            out += c;
                        }
                }
            }
            out += '"';
        }

        void put_index(std::string&                      out,
                       const std::optional<std::size_t>& index)
        {
            out += index ? std::to_string(*index) : "null";
        }

        const char* side_name(OrderDirection side)
        {
            return side == OrderDirection::BUY    ? "BUY"
                   : side == OrderDirection::SELL ? "SELL"
                                                  : "NONE";
        }
    }  // namespace

    RunFileWriter::RunFileWriter(std::string path,
                                 RunHeader   header)
        : path_(std::move(path))
        , header_(std::move(header))
    {
    }

    std::size_t RunFileWriter::add_bar(long long time,
                                       double    open,
                                       double    high,
                                       double    low,
                                       double    close,
                                       double    volume,
                                       bool      warm_up)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        bars_.push_back({time, open, high, low, close, volume, warm_up});
        return bars_.size() - 1;
    }

    void RunFileWriter::set_bar_state(std::size_t bar,
                                      double      equity,
                                      double      cash,
                                      double      position)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (bar >= bars_.size())
        {
            return;
        }
        BarRow& row  = bars_[bar];
        row.valued   = true;
        row.equity   = equity;
        row.cash     = cash;
        row.position = position;
    }

    void RunFileWriter::add_event(Event event)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        events_.push_back(std::move(event));
    }

    void RunFileWriter::set_trades(std::vector<TradeRow> trades)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        trades_ = std::move(trades);
    }

    void RunFileWriter::set_metrics(std::map<std::string,
                                             double> metrics)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        metrics_      = std::move(metrics);
        have_metrics_ = !metrics_.empty();
    }

    void RunFileWriter::set_open_position(double quantity)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        open_position_ = quantity;
    }

    std::size_t RunFileWriter::bar_count() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return bars_.size();
    }

    bool RunFileWriter::write(const std::string& status,
                              const std::string& note)
    {
        std::lock_guard<std::mutex> lock(mutex_);

        std::string out;
        out.reserve(256 + bars_.size() * 96 + events_.size() * 96);

        out += "{\"format\":\"hft-run/1\",\"kind\":";
        put_string(out, header_.kind);
        out += ",\"status\":";
        put_string(out, status);
        out += ",\"note\":";
        put_string(out, note);
        out += ",\"symbol\":";
        put_string(out, header_.symbol);
        out += ",\"strategy\":";
        put_string(out, header_.strategy);
        out += ",\"interval_minutes\":" + std::to_string(header_.interval_minutes);
        out += ",\"initial_capital\":";
        put_number(out, header_.initial_capital);

        out += ",\"details\":[";
        for (std::size_t i = 0; i < header_.details.size(); ++i)
        {
            out += i ? ",[" : "[";
            put_string(out, header_.details[i].first);
            out += ',';
            put_string(out, header_.details[i].second);
            out += ']';
        }

        out +=
            "],\"bar_columns\":[\"t\",\"o\",\"h\",\"l\",\"c\",\"v\",\"warm_up\",\"equity\","
            "\"cash\",\"position\"],\"bars\":[";
        for (std::size_t i = 0; i < bars_.size(); ++i)
        {
            const BarRow& bar  = bars_[i];
            out               += i ? ",[" : "[";
            out               += std::to_string(bar.time);
            for (double value : {bar.open, bar.high, bar.low, bar.close, bar.volume})
            {
                out += ',';
                put_number(out, value);
            }
            out += bar.warm_up ? ",1" : ",0";
            if (bar.valued)
            {
                for (double value : {bar.equity, bar.cash, bar.position})
                {
                    out += ',';
                    put_number(out, value);
                }
            }
            else
            {
                out += ",null,null,null";
            }
            out += ']';
        }

        out += "],\"events\":[";
        for (std::size_t i = 0; i < events_.size(); ++i)
        {
            const Event& event  = events_[i];
            out                += i ? ",{" : "{";
            out                += "\"bar\":" + std::to_string(event.bar) + ",\"type\":";
            put_string(out, event.type);
            out += ",\"side\":\"";
            out += side_name(event.side);
            out += '"';
            if (event.quantity)
            {
                out += ",\"qty\":";
                put_number(out, *event.quantity);
            }
            if (event.price)
            {
                out += ",\"price\":";
                put_number(out, *event.price);
            }
            if (event.commission)
            {
                out += ",\"commission\":";
                put_number(out, *event.commission);
            }
            if (!event.note.empty())
            {
                out += ",\"note\":";
                put_string(out, event.note);
            }
            out += '}';
        }

        out += "],\"trades\":[";
        for (std::size_t i = 0; i < trades_.size(); ++i)
        {
            const TradeRow& trade  = trades_[i];
            out                   += i ? ",{\"entry_bar\":" : "{\"entry_bar\":";
            put_index(out, trade.entry_bar);
            out += ",\"exit_bar\":";
            put_index(out, trade.exit_bar);
            out += ",\"side\":\"";
            out += side_name(trade.side);
            out += "\",\"qty\":";
            put_number(out, trade.quantity);
            out += ",\"entry_price\":";
            put_number(out, trade.entry_price);
            out += ",\"exit_price\":";
            put_number(out, trade.exit_price);
            out += ",\"pnl\":";
            put_number(out, trade.pnl);
            out += '}';
        }

        out += "],\"metrics\":";
        if (have_metrics_)
        {
            out        += '{';
            bool first  = true;
            for (const auto& [key, value] : metrics_)
            {
                if (!first)
                {
                    out += ',';
                }
                first = false;
                put_string(out, key);
                out += ':';
                put_number(out, value);
            }
            out += '}';
        }
        else
        {
            out += "null";
        }
        out += ",\"open_position\":";
        put_number(out, open_position_);
        out += "}\n";

        // Atomic replace: a reader sees the old file or the new one, never a mix.
        const std::string temporary = path_ + ".tmp";
        {
            std::ofstream file(temporary, std::ios::trunc | std::ios::binary);
            if (!file || !(file << out) || !file.flush())
            {
                Log::get_logger()->error("RunFileWriter: could not write {}", temporary);
                return false;
            }
        }
        std::error_code ec;
        std::filesystem::rename(temporary, path_, ec);
        if (ec)
        {
            Log::get_logger()->error(
                "RunFileWriter: could not replace {}: {}", path_, ec.message());
            return false;
        }
        return true;
    }

}  // namespace hft_system
