#ifndef HFT_SYSTEM_LIVE_LIVECONFIG_H
#define HFT_SYSTEM_LIVE_LIVECONFIG_H

#include <optional>
#include <string>

#include "../core/Clock.h"
#include "../core/Money.h"
#include "../core/Result.h"

namespace hft_system::live
{

    // The capital cap is a promise to myself, not a tunable: ₹1000 forever, no top-ups,
    // no withdrawals. The config may set a *lower* cap, never a higher one, and a config
    // that tries is rejected outright rather than clamped, because silently clamping
    // would hide a typo that was meant to raise the limit.
    inline constexpr std::int64_t kAbsoluteCapitalCapPaise = 100'000;  // ₹1000.00

    enum class Mode
    {
        BACKTEST,  // historical bars, no broker at all
        PAPER,     // live data, simulated account
        DRY_RUN,   // live data, logs the order it would send, sends nothing
        LIVE       // real orders, and only with live.enabled AND --live
    };

    const char* to_string(Mode mode);

    // All charges for one order, as rates and flat amounts from config. Used
    // identically in backtest, paper and the live risk checks so that the number the
    // CashGuard reasons about is the number that actually gets charged.
    struct CostConfig
    {
        Rate  brokerage_delivery;        // e.g. "0.1" percent, or "0" for zero-brokerage delivery
        Rate  stt_rate;                  // 0.1% on both buy and sell for delivery
        Rate  exchange_txn_rate;         // exchange transaction charge
        Rate  sebi_fee_rate;             // SEBI turnover fee
        Rate  stamp_duty_rate;           // 0.015%, buy side only
        Rate  gst_rate;                  // 18% on (brokerage + exchange + SEBI)
        Paise dp_charge_per_sell_scrip;  // flat, per scrip, sell side only

        // Optional ceiling on brokerage per order. Indian delivery brokerage is often
        // quoted as "X% or a flat ₹Y per order, whichever is lower". The spec listed
        // only a rate, so this is absent by default and the model then behaves exactly
        // as a pure rate. If Groww's charges page quotes a flat or capped figure, set it.
        // TODO(verify) against Groww's charges page.
        std::optional<Paise> brokerage_max_per_order;
    };

    // The one instrument this bot trades. Exchange, segment and product are NOT here:
    // they are fixed at NSE / CASH / CNC by constraint 1 and are not configurable,
    // because a config typo must not be able to put an order in the wrong segment.
    struct InstrumentConfig
    {
        std::string trading_symbol;  // Groww's `trading_symbol`, e.g. "IDEA"

        // Must come from the instrument master or this config, never hardcoded.
        Paise tick_size;
    };

    struct RiskConfig
    {
        Paise capital_cap;         // never above kAbsoluteCapitalCapPaise
        Paise drawdown_floor;      // equity below this creates state/HALT
        Paise max_order_notional;  // sizing ceiling for a single order

        Rate price_band;           // limit price must be within this % of LTP
        int  max_ltp_age_seconds;  // older than this is STALE_DATA
    };

    struct StrategyConfigLive
    {
        int sma_length = 0;  // N in "previous completed close vs SMA(N)"
    };

    struct MarketHours
    {
        IstTimeOfDay open;
        IstTimeOfDay close;
    };

    struct PathsConfig
    {
        std::string state_dir;     // holds KILL and HALT
        std::string token_file;    // written by the manual morning login, mode 0600
        std::string holiday_file;  // one IST date per line
        std::string database;      // SQLite state store
    };

    struct ExecutionConfigLive
    {
        int poll_interval_seconds = 0;  // how often to poll order status
        int order_timeout_seconds = 0;  // after this, cancel the remainder
        int min_order_interval_ms = 0;  // client-side rate limit; >= 1000 by constraint 5
    };

    struct PaperConfig
    {
        Rate  slippage;       // applied against the fill, in the unfavourable direction
        Paise starting_cash;  // the simulated account's opening balance
    };

    struct LiveSection
    {
        // Real order placement additionally requires the --live CLI flag. Both, always.
        bool enabled = false;
    };

    struct LiveConfig
    {
        Mode                mode = Mode::BACKTEST;
        InstrumentConfig    instrument;
        RiskConfig          risk;
        StrategyConfigLive  strategy;
        MarketHours         market_hours;
        PathsConfig         paths;
        ExecutionConfigLive execution;
        PaperConfig         paper;
        LiveSection         live;
        CostConfig          costs;
    };

    // Parses the live config and the cost config from two JSON files.
    //
    // Strict on purpose: a missing required key, an unknown mode, a malformed rate, or
    // a capital cap above ₹1000 is an error, never a default. A live trading bot that
    // quietly falls back to a built-in value is a bot whose behaviour nobody knows.
    //
    // Money and rates are written as *quoted strings* in the JSON ("0.1", "1000.00")
    // so they can be parsed exactly, without ever passing through a double.
    class LiveConfigParser
    {
    public:
        static Result<LiveConfig> parse_files(const std::string& live_json_path,
                                              const std::string& costs_json_path);

        // Exposed for tests, which supply JSON text directly rather than files.
        static Result<LiveConfig> parse_text(const std::string& live_json,
                                             const std::string& costs_json);
    };

}  // namespace hft_system::live

#endif  // HFT_SYSTEM_LIVE_LIVECONFIG_H
