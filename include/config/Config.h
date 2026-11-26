#ifndef HFT_SYSTEM_CONFIG_H
#define HFT_SYSTEM_CONFIG_H

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace hft_system
{

    enum class RunMode
    {
        BACKTEST,
        LIVE,
        OPTIMIZATION,
        WALK_FORWARD
    };

    struct DataConfig
    {
        std::string symbol;
        std::string file_path;
    };

    struct ExecutionConfig
    {
        double commission_pct = 0.001;
        double slippage_pct   = 0.0005;
    };

    struct RiskConfig
    {
        double risk_per_trade_pct = 0.01;
        bool   use_dynamic_sizing = true;
    };

    struct AnalyticsConfig
    {
        double bars_per_year          = 98280.0;  // Added for the JSON config parsing
        bool   calculate_sharpe       = true;
        bool   calculate_max_drawdown = true;
    };

    struct StrategyParams
    {
        int    lookback_levels     = 10;
        double imbalance_threshold = 1.5;
    };

    struct StrategyConfig
    {
        std::string    name;
        std::string    symbol;
        StrategyParams params;
    };

    struct WebSocketConfig
    {
        std::string host   = "stream.binance.com";
        int         port   = 9443;
        std::string target = "/ws";
        std::string symbol;  // one symbol, e.g. "BTCUSDT"
        std::vector<std::string>
            symbols;         // optional: several symbols on one connection (overrides `symbol`)
        int depth_update_ms = 100;  // diff-depth stream speed: 100 (@depth@100ms) or 1000 (@depth)
        std::string rest_host = "api.binance.com";
        int         snapshot_limit =
            5000;  // levels per side in the sync snapshot (value used by Binance's docs)
        int    publish_levels = 20;  // top-N levels per side carried by each OrderBookEvent
        size_t history_limit =
            0;             // applied diffs kept per symbol for checkpoints (0 = no checkpoints)
        std::string
            capture_path;  // if set, append every frame and snapshot here (see DepthCapture.h)
    };

    struct OptimizationParams
    {
        std::string                                strategy_name;
        std::map<std::string, std::vector<double>> param_ranges;
    };

    struct WalkForwardConfig
    {
        std::string start_date;
        std::string end_date;
        int         in_sample_days;
        int         out_of_sample_days;
    };

    struct MLConfig
    {
        std::string model_path;
        bool        enabled = true;  // false: confidence is always 1.0
        uint64_t    seed    = 42;    // seeds the placeholder model, so a backtest is reproducible
    };

    struct Config
    {
        RunMode                     run_mode        = RunMode::BACKTEST;
        double                      initial_capital = 100000.0;
        DataConfig                  data;
        ExecutionConfig             execution;
        RiskConfig                  risk;
        AnalyticsConfig             analytics;
        std::vector<StrategyConfig> strategies;
        WebSocketConfig             websocket;
        OptimizationParams          optimization;
        WalkForwardConfig           walk_forward;
        MLConfig                    machine_learning;
    };

}  // namespace hft_system
#endif  // HFT_SYSTEM_CONFIG_H