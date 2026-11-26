#include "../../include/data/RecordedBarSource.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <stdexcept>

namespace hft_system
{
    namespace
    {
        constexpr long long kIstOffsetSeconds = 19800;

        long long ist_day(long long epoch_seconds)
        {
            const long long local = epoch_seconds + kIstOffsetSeconds;
            return local >= 0 ? local / 86400 : (local - 86399) / 86400;
        }
    }  // namespace

    std::string format_ist_minute(long long epoch_seconds)
    {
        const std::chrono::sys_seconds local{
            std::chrono::seconds{epoch_seconds + kIstOffsetSeconds}};
        const auto                        day = std::chrono::floor<std::chrono::days>(local);
        const std::chrono::year_month_day ymd{day};
        const std::chrono::hh_mm_ss       time{local - day};
        char                              text[32];
        std::snprintf(text,
                      sizeof(text),
                      "%04d-%02u-%02u %02d:%02d IST",
                      static_cast<int>(ymd.year()),
                      static_cast<unsigned>(ymd.month()),
                      static_cast<unsigned>(ymd.day()),
                      static_cast<int>(time.hours().count()),
                      static_cast<int>(time.minutes().count()));
        return text;
    }

    std::vector<OhlcvBar> RecordedBarSource::read(const std::string& path)
    {
        std::ifstream file(path);
        if (!file)
        {
            throw std::runtime_error("could not open recording '" + path + "'");
        }
        std::vector<OhlcvBar> rows;
        std::string           line;
        bool                  header = true;
        while (std::getline(file, line))
        {
            if (line.empty())
            {
                continue;
            }
            if (header)
            {
                header = false;
                continue;
            }
            std::vector<std::string> fields;
            std::stringstream        stream(line);
            std::string              field;
            while (std::getline(stream, field, ','))
            {
                fields.push_back(field);
            }
            if (fields.size() < 6)
            {
                throw std::runtime_error(
                    "recording '" + path + "' has a row with fewer than six fields: " + line);
            }
            OhlcvBar bar;
            bar.start_epoch_seconds = std::stoll(fields[0]);
            bar.label               = format_ist_minute(bar.start_epoch_seconds);
            bar.open                = fields[1];
            bar.high                = fields[2];
            bar.low                 = fields[3];
            bar.close               = fields[4];
            bar.volume              = fields[5];
            rows.push_back(std::move(bar));
        }
        if (rows.empty())
        {
            throw std::runtime_error("recording '" + path + "' holds no bars");
        }
        return rows;
    }

    RecordedBarSource::RecordedBarSource(const std::string& path,
                                         std::size_t        warm_up_rows)
        : rows_(read(path))
        , warm_up_rows_(std::min(warm_up_rows,
                                 rows_.size()))
        , next_(warm_up_rows_)
    {
    }

    std::size_t RecordedBarSource::rows_before_last_day(const std::string& path)
    {
        const auto      rows     = read(path);
        const long long last_day = ist_day(rows.back().start_epoch_seconds);
        return static_cast<std::size_t>(std::count_if(
            rows.begin(),
            rows.end(),
            [&](const OhlcvBar& bar) { return ist_day(bar.start_epoch_seconds) < last_day; }));
    }

    std::vector<OhlcvBar> RecordedBarSource::history()
    {
        return {rows_.begin(), rows_.begin() + static_cast<std::ptrdiff_t>(warm_up_rows_)};
    }

    std::vector<OhlcvBar> RecordedBarSource::next()
    {
        if (stop_.load() || next_ >= rows_.size())
        {
            return {};
        }
        return {rows_[next_++]};
    }

}  // namespace hft_system
