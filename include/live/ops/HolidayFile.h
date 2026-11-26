#ifndef HFT_SYSTEM_LIVE_HOLIDAYFILE_H
#define HFT_SYSTEM_LIVE_HOLIDAYFILE_H

#include <algorithm>
#include <string>
#include <vector>

#include "../core/Clock.h"
#include "../core/Result.h"

namespace hft_system::live
{

    // Reads the holiday file: one IST date per line, "#" comments and blank lines ignored.
    // A missing file is an error, not an empty holiday list: silently treating every exchange
    // holiday as a trading day is how the bot ends up placing orders into a closed market.
    Result<std::vector<IstDate>> read_holiday_file(const std::string& path);

    // Not a weekend and not in the holiday list.
    bool is_trading_day(IstDate                     date,
                        const std::vector<IstDate>& holidays);

}  // namespace hft_system::live

#endif  // HFT_SYSTEM_LIVE_HOLIDAYFILE_H
