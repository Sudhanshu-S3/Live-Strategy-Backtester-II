#include "../../../include/live/session/PriceBoard.h"

namespace hft_system::live
{

    void PriceBoard::set(const std::string& trading_symbol,
                         Paise              price,
                         Instant            as_of)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        prices_[trading_symbol] = Ltp{trading_symbol, price, as_of};
    }

    Result<Ltp> PriceBoard::get_ltp(const std::string& trading_symbol)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto                  it = prices_.find(trading_symbol);
        if (it == prices_.end())
        {
            return Result<Ltp>::fail(ErrorCode::STALE_DATA,
                                     "no price seen yet for " + trading_symbol);
        }
        return Result<Ltp>::ok(it->second);
    }

    Result<std::vector<Bar>> PriceBoard::get_daily_bars(const std::string&,
                                                        IstDate,
                                                        IstDate)
    {
        return Result<std::vector<Bar>>::fail(ErrorCode::INVALID_REQUEST,
                                              "the price board has no daily bars");
    }

}  // namespace hft_system::live
