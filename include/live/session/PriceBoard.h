#ifndef HFT_SYSTEM_LIVE_PRICEBOARD_H
#define HFT_SYSTEM_LIVE_PRICEBOARD_H

#include <map>
#include <mutex>
#include <string>

#include "../broker/IBroker.h"

namespace hft_system::live
{

    // The market price, as the bot last saw it, for a PaperBroker to fill against when there
    // is no live quote to use: replaying a recorded session, or rehearsing a past one. Live, the
    // paper broker reads Groww's real quote instead and this is not used.
    class PriceBoard : public IMarketDataSource
    {
    public:
        void set(const std::string& trading_symbol,
                 Paise              price,
                 Instant            as_of);

        // STALE_DATA until a price has been set: no price, no fill.
        Result<Ltp> get_ltp(const std::string& trading_symbol) override;

        // Not a source of daily bars.
        Result<std::vector<Bar>> get_daily_bars(const std::string& trading_symbol,
                                                IstDate            from,
                                                IstDate            to) override;

    private:
        std::mutex                 mutex_;
        std::map<std::string, Ltp> prices_;
    };

}  // namespace hft_system::live

#endif  // HFT_SYSTEM_LIVE_PRICEBOARD_H
