#ifndef HFT_SYSTEM_LIVE_SESSIONBOT_H
#define HFT_SYSTEM_LIVE_SESSIONBOT_H

#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "../../analytics/RunFile.h"
#include "../../data/BarSource.h"
#include "../../strategy/SignalEngine.h"
#include "../broker/CostModel.h"
#include "../broker/IBroker.h"
#include "../config/LiveConfig.h"
#include "../core/Clock.h"
#include "../risk/Guard.h"
#include "PriceBoard.h"

namespace hft_system::live
{

    // What one bar did, for the console.
    struct BarReport
    {
        std::string              label;
        Paise                    close;
        std::vector<std::string> actions;  // in order: signal, order, fill, rejection, cancel
        Paise                    cash;
        std::int64_t             holding = 0;
        Paise                    equity;
    };

    // The bot for one trading session.
    //
    // Each completed bar goes to the backtester's SignalEngine, which only answers BUY, SELL or
    // nothing. Everything else happens here: how many shares; the limit price; whether the
    // guards allow it; placing it with the broker the moment the signal arrives; following it
    // until it fills or times out; and keeping the books. All of it is written to a run file
    // for the web UI.
    //
    // It talks to the broker only through IBroker. Today that is a PaperBroker (the API
    // access is read-only). A broker that sends real orders would slot in without changing
    // anything here.
    class SessionBot
    {
    public:
        struct Settings
        {
            std::string trading_symbol;
            int         interval_minutes = 5;
            Rate        limit_band;  // how far past the last price a limit may reach, e.g. 0.5 %
            int order_timeout_bars = 2;       // cancel an order still unfilled after this many bars
            std::string kill_file;            // present: place nothing new
            double      bars_per_year = 0.0;  // for Sharpe and Sortino
        };

        // `prices` is the price board the paper broker fills against when there is no live
        // quote (replay, rehearsal): the bot posts each bar's close to it. Live, pass null.
        SessionBot(LiveConfig                                 config,
                   Settings                                   settings,
                   std::shared_ptr<IBroker>                   broker,
                   std::shared_ptr<hft_system::SignalEngine>  engine,
                   std::shared_ptr<IClock>                    clock,
                   std::shared_ptr<hft_system::RunFileWriter> run_file,
                   std::shared_ptr<PriceBoard>                prices = nullptr);

        // The guards a session order must pass: kill switch, delivery-only shape, one
        // position, a fresh price near the limit, and cash for the order and every fee. Not
        // the daily bot's one-order-per-day rule (a session trades intraday), and not the
        // drawdown guard, which writes the live bot's HALT file.
        static GuardChain make_guard_chain();

        // A bar from before the session: indicators only, nothing traded.
        void warm_up(const hft_system::OhlcvBar& bar);
        // Writes the run file as it stands.
        void write_progress();

        // One completed session bar: track the working order, ask for signals, act on them.
        BarReport on_bar(const hft_system::OhlcvBar& bar);

        // Cancels anything still working, scores the session, writes the final run file.
        std::map<std::string,
                 double>
        finish(const std::string& status,
               const std::string& note);

        std::size_t closed_trades() const
        {
            return trades_.size();
        }

    private:
        struct WorkingOrder
        {
            std::string  id;
            Side         side;
            std::int64_t quantity;
            Paise        limit;
            std::int64_t filled = 0;
            Paise        filled_value;
            int          bars_waited = 0;
        };

        struct OpenTrade
        {
            std::size_t  entry_bar;
            std::int64_t bought = 0, sold = 0;
            Paise        bought_value, sold_value;
            Paise        invested;  // everything paid to buy, fees included
            Paise        proceeds;  // everything received from selling, fees deducted
        };

        struct AccountView
        {
            Paise        cash;
            std::int64_t holding  = 0;  // everything held
            std::int64_t sellable = 0;  // what a sell may use now
        };

        Result<AccountView> account();
        void                track_working_order(std::size_t bar,
                                                BarReport&  report);
        void                record_fills(const BrokerOrder& order,
                                         std::size_t        bar,
                                         BarReport&         report);
        void                act_on(const hft_system::Signal& signal,
                                   std::size_t               bar,
                                   Paise                     close,
                                   BarReport&                report);
        void                reject(std::size_t        bar,
                                   Side               side,
                                   const std::string& why,
                                   BarReport&         report);
        std::string         order_reference(Side side) const;

        LiveConfig                                 config_;
        Settings                                   settings_;
        CostModel                                  cost_model_;
        GuardChain                                 guards_;
        std::shared_ptr<IBroker>                   broker_;
        std::shared_ptr<hft_system::SignalEngine>  engine_;
        std::shared_ptr<IClock>                    clock_;
        std::shared_ptr<hft_system::RunFileWriter> run_file_;
        std::shared_ptr<PriceBoard>                prices_;

        std::optional<WorkingOrder>                      working_;
        std::optional<OpenTrade>                         open_trade_;
        std::vector<hft_system::RunFileWriter::TradeRow> trades_;
        std::vector<double>                              trade_pnls_;
        std::vector<double> equity_curve_;  // starting equity, then after each session bar
        int                 order_sequence_ = 0;
    };

}  // namespace hft_system::live

#endif  // HFT_SYSTEM_LIVE_SESSIONBOT_H
