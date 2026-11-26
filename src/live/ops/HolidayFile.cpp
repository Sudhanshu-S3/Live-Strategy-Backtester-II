#include "../../../include/live/ops/HolidayFile.h"

#include <fstream>

namespace hft_system::live
{
    Result<std::vector<IstDate>> read_holiday_file(const std::string& path)
    {
        std::ifstream file(path);
        if (!file)
        {
            return Result<std::vector<IstDate>>::fail(
                ErrorCode::NOT_A_TRADING_DAY,
                "holiday file '" +
                    path +
                    "' could not be read; refusing to assume every day is a trading day");
        }

        std::vector<IstDate> holidays;
        std::string          line;
        int                  line_number = 0;
        while (std::getline(file, line))
        {
            ++line_number;
            // Strip a trailing comment and surrounding whitespace.
            const std::size_t hash = line.find('#');
            if (hash != std::string::npos)
            {
                line.resize(hash);
            }
            const std::size_t first = line.find_first_not_of(" \t\r\n");
            if (first == std::string::npos)
            {
                continue;
            }
            const std::size_t last = line.find_last_not_of(" \t\r\n");
            const std::string text = line.substr(first, last - first + 1);

            auto date = IstDate::parse(text);
            if (date.is_err())
            {
                return Result<std::vector<IstDate>>::fail(ErrorCode::PARSE,
                                                          "holiday file '" +
                                                              path +
                                                              "' line " +
                                                              std::to_string(line_number) +
                                                              ": " +
                                                              date.error().message);
            }
            holidays.push_back(date.value());
        }
        return Result<std::vector<IstDate>>::ok(holidays);
    }

    bool is_trading_day(IstDate                     date,
                        const std::vector<IstDate>& holidays)
    {
        return !is_weekend(date) &&
               std::find(holidays.begin(), holidays.end(), date) == holidays.end();
    }

}  // namespace hft_system::live
