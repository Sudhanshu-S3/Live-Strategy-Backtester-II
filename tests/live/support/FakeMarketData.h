#ifndef HFT_SYSTEM_LIVE_TESTS_FAKEMARKETDATA_H
#define HFT_SYSTEM_LIVE_TESTS_FAKEMARKETDATA_H

#include <map>
#include <string>
#include <vector>

#include "live/broker/IBroker.h"

namespace hft_system::live::testing
{

    // A market data source a test drives by hand. Never touches the network.
    //
    // Used by the PaperBroker tests now, and by the LiveRunner scenario tests later, which
    // is why it lives in a shared support header rather than inside one test file.
    class FakeMarketData : public IMarketDataSource
    {
    public:
        // Sets the price returned for a symbol, observed at `as_of`.
        void set_ltp(const std::string& symbol,
                     Paise              price,
                     Instant            as_of)
        {
            Ltp ltp;
            ltp.trading_symbol = symbol;
            ltp.price          = price;
            ltp.as_of          = as_of;
            ltps_[symbol]      = ltp;
        }

        void set_bars(const std::string& symbol,
                      std::vector<Bar>   bars)
        {
            bars_[symbol] = std::move(bars);
        }

        // Makes every subsequent get_ltp fail, to exercise the "no price" paths.
        void fail_ltp_with(ErrorCode   code,
                           std::string message)
        {
            ltp_error_ = Error(code, std::move(message));
            fail_ltp_  = true;
        }

        void clear_ltp_failure()
        {
            fail_ltp_ = false;
        }

        int ltp_call_count() const
        {
            return ltp_calls_;
        }

        Result<Ltp> get_ltp(const std::string& trading_symbol) override
        {
            ++ltp_calls_;
            if (fail_ltp_)
            {
                return Result<Ltp>(ltp_error_);
            }
            const auto it = ltps_.find(trading_symbol);
            if (it == ltps_.end())
            {
                return Result<Ltp>::fail(ErrorCode::NOT_FOUND,
                                         "no fake LTP configured for '" + trading_symbol + "'");
            }
            return Result<Ltp>::ok(it->second);
        }

        Result<std::vector<Bar>> get_daily_bars(const std::string& trading_symbol,
                                                IstDate            from,
                                                IstDate            to) override
        {
            const auto it = bars_.find(trading_symbol);
            if (it == bars_.end())
            {
                return Result<std::vector<Bar>>::fail(
                    ErrorCode::NOT_FOUND, "no fake bars configured for '" + trading_symbol + "'");
            }
            std::vector<Bar> selected;
            for (const Bar& bar : it->second)
            {
                if (!(bar.date < from) && !(to < bar.date))
                {
                    selected.push_back(bar);
                }
            }
            return Result<std::vector<Bar>>::ok(selected);
        }

    private:
        std::map<std::string, Ltp>              ltps_;
        std::map<std::string, std::vector<Bar>> bars_;
        bool                                    fail_ltp_ = false;
        Error                                   ltp_error_;
        int                                     ltp_calls_ = 0;
    };

}  // namespace hft_system::live::testing

#endif  // HFT_SYSTEM_LIVE_TESTS_FAKEMARKETDATA_H
