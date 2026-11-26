#include "../../include/config/ConfigParser.h"
<<<<<<< HEAD

#include <filesystem>
#include <map>
    =======
#include <algorithm>

#include "simdjson.h"
    >>>>>>> signal-engine
#include <stdexcept>
#include <string_view>

#include "simdjson.h"

    namespace hft_system
{

<<<<<<< HEAD
    Config ConfigParser::parse(const std::string& filename)
=======
    const std::vector<std::string>& ConfigParser::strategy_names()
    {
        static const std::vector<std::string> names = {
            "DONCHIAN_BREAKOUT", "MOVING_AVERAGE_CROSS", "ORDER_BOOK_IMBALANCE"};
        return names;
    }

    void ConfigParser::select_strategy(Config & config, const std::string& name)
    {
        const auto& names = strategy_names();
        if (std::find(names.begin(), names.end(), name) == names.end())
        {
            std::string known;
            for (const auto& n : names)
            {
                known += (known.empty() ? "" : ", ") + n;
            }
            throw std::invalid_argument("unknown strategy '" + name + "'; known: " + known);
        }

        StrategyConfig chosen;
        chosen.name = name;
        for (const auto& sc : config.strategies)
        {
            if (sc.name == name)
            {
                chosen = sc;
                break;
            }
        }
        chosen.symbol     = config.data.symbol;
        config.strategies = {chosen};
    }

    Config ConfigParser::parse(const std::string& filename)
>>>>>>> signal-engine
    {
        Config                     config;
        simdjson::ondemand::parser parser;
        simdjson::padded_string    json;

        auto error = simdjson::padded_string::load(filename).get(json);
        if (error)
        {
            throw std::runtime_error("Could not load config file: " + filename);
        }

        simdjson::ondemand::document doc = parser.iterate(json);

        std::string_view mode_str;
        if (doc["run_mode"].get_string().get(mode_str) == simdjson::SUCCESS)
        {
            if (mode_str == "LIVE")
            {
                config.run_mode = RunMode::LIVE;
            }
            else if (mode_str == "OPTIMIZATION")
            {
                config.run_mode = RunMode::OPTIMIZATION;
            }
            else if (mode_str == "WALK_FORWARD")
            {
                config.run_mode = RunMode::WALK_FORWARD;
            }
            else
            {
                config.run_mode = RunMode::BACKTEST;
            }
        }

        doc["initial_capital"].get_double().get(config.initial_capital);

        simdjson::ondemand::object data_obj;
        if (doc["data"].get_object().get(data_obj) == simdjson::SUCCESS)
        {
            std::string_view symbol, file_path;
            data_obj["symbol"].get_string().get(symbol);
            // Fix: config.json names this key "file_path"; the parser only read "data_file", so the
            // shipped config produced an empty path. Accept both.
            if (data_obj["file_path"].get_string().get(file_path) != simdjson::SUCCESS)
            {
                data_obj["data_file"].get_string().get(file_path);
            }
            config.data.symbol    = symbol;
            config.data.file_path = file_path;
            // A relative data path is relative to the config file, not to the current directory.
            if (!config.data.file_path.empty() &&
                std::filesystem::path(config.data.file_path).is_relative())
            {
                config.data.file_path =
                    (std::filesystem::path(filename).parent_path() / config.data.file_path)
                        .string();
            }
        }

        simdjson::ondemand::object exec_obj;
        if (doc["execution"].get_object().get(exec_obj) == simdjson::SUCCESS)
        {
            exec_obj["commission_pct"].get_double().get(config.execution.commission_pct);
            exec_obj["slippage_pct"].get_double().get(config.execution.slippage_pct);

            std::string_view fill_at;
            if (exec_obj["fill_at"].get_string().get(fill_at) == simdjson::SUCCESS)
            {
                if (fill_at == "next_open")
                {
                    config.execution.fill_timing = FillTiming::NEXT_OPEN;
                }
                else if (fill_at == "signal_close")
                {
                    config.execution.fill_timing = FillTiming::SIGNAL_CLOSE;
                }
                else
                {
                    throw std::runtime_error(
                        "execution.fill_at must be \"next_open\" or \"signal_close\", got \"" +
                        std::string(fill_at) +
                        "\"");
                }
            }
        }

        simdjson::ondemand::object risk_obj;
        if (doc["risk"].get_object().get(risk_obj) == simdjson::SUCCESS)
        {
            risk_obj["risk_per_trade_pct"].get_double().get(config.risk.risk_per_trade_pct);
            if (risk_obj.find_field("use_dynamic_sizing").error() == simdjson::SUCCESS)
            {
                risk_obj["use_dynamic_sizing"].get_bool().get(config.risk.use_dynamic_sizing);
            }
            risk_obj["long_only"].get_bool().get(config.risk.long_only);
            risk_obj["whole_units"].get_bool().get(config.risk.whole_units);
        }

        simdjson::ondemand::object analytics_obj;
        if (doc["analytics"].get_object().get(analytics_obj) == simdjson::SUCCESS)
        {
            // Read so Sharpe and Sortino are annualised for the bar size actually in use
            // (252 for daily bars). It was previously ignored, leaving the 1-minute default.
            analytics_obj["bars_per_year"].get_double().get(config.analytics.bars_per_year);
            analytics_obj["calculate_sharpe"].get_bool().get(config.analytics.calculate_sharpe);
            analytics_obj["calculate_max_drawdown"].get_bool().get(
                config.analytics.calculate_max_drawdown);
        }

        simdjson::ondemand::object ws_obj;
        if (doc["websocket"].get_object().get(ws_obj) == simdjson::SUCCESS)
        {
            std::string_view host, target, symbol;
            ws_obj["host"].get_string().get(host);
            ws_obj["target"].get_string().get(target);
            ws_obj["symbol"].get_string().get(symbol);
            int64_t port_val;
            ws_obj["port"].get_int64().get(port_val);
            config.websocket.port   = static_cast<int>(port_val);
            config.websocket.host   = host;
            config.websocket.target = target;
            config.websocket.symbol = symbol;
        }

        simdjson::ondemand::array strategies_array;
        if (doc["strategies"].get_array().get(strategies_array) == simdjson::SUCCESS)
        {
            for (auto strategy_obj_val : strategies_array)
            {
                simdjson::ondemand::object strategy_obj = strategy_obj_val.get_object();
                StrategyConfig             sc;
                std::string_view           name, symbol;
                strategy_obj["name"].get_string().get(name);
                strategy_obj["symbol"].get_string().get(symbol);
                sc.name   = name;
                sc.symbol = symbol;
                simdjson::ondemand::object params_obj;
                if (strategy_obj["params"].get_object().get(params_obj) == simdjson::SUCCESS)
                {
                    int64_t lookback_val;
<<<<<<< HEAD
                    params_obj["lookback_levels"].get_int64().get(lookback_val);
                    sc.params.lookback_levels = static_cast<int>(lookback_val);
                    params_obj["imbalance_threshold"].get_double().get(
                        sc.params.imbalance_threshold);
=======
                    if (params_obj["lookback_levels"].get_int64().get(lookback_val) ==
                        simdjson::SUCCESS)
                    {
                        sc.params.lookback_levels = static_cast<int>(lookback_val);
                    }
                    params_obj["imbalance_threshold"].get_double().get(
                        sc.params.imbalance_threshold);

                    int64_t short_val, long_val;
                    if (params_obj["short_window"].get_int64().get(short_val) == simdjson::SUCCESS)
                    {
                        sc.params.short_window = static_cast<int>(short_val);
                    }
                    if (params_obj["long_window"].get_int64().get(long_val) == simdjson::SUCCESS)
                    {
                        sc.params.long_window = static_cast<int>(long_val);
                    }

                    int64_t entry_val, exit_val, atr_val;
                    if (params_obj["entry_lookback"].get_int64().get(entry_val) ==
                        simdjson::SUCCESS)
                    {
                        sc.params.entry_lookback = static_cast<int>(entry_val);
                    }
                    if (params_obj["exit_lookback"].get_int64().get(exit_val) == simdjson::SUCCESS)
                    {
                        sc.params.exit_lookback = static_cast<int>(exit_val);
                    }
                    if (params_obj["atr_length"].get_int64().get(atr_val) == simdjson::SUCCESS)
                    {
                        sc.params.atr_length = static_cast<int>(atr_val);
                    }
                    params_obj["atr_stop_multiple"].get_double().get(sc.params.atr_stop_multiple);
                    params_obj["volume_multiple"].get_double().get(sc.params.volume_multiple);
>>>>>>> signal-engine
                }
                config.strategies.push_back(sc);
            }
        }

        simdjson::ondemand::object opt_obj;
        if (doc["optimization"].get_object().get(opt_obj) == simdjson::SUCCESS)
        {
            std::string_view strategy_name;
            opt_obj["strategy_name"].get_string().get(strategy_name);
            config.optimization.strategy_name = strategy_name;
            simdjson::ondemand::object ranges_obj;
            if (opt_obj["param_ranges"].get_object().get(ranges_obj) == simdjson::SUCCESS)
            {
                for (auto field : ranges_obj)
                {
                    std::string_view key_view;
                    if (field.unescaped_key().get(key_view))
                    {
                        continue;
                    }
                    std::string key(key_view);

                    std::vector<double> values;
                    for (auto val : field.value().get_array())
                    {
                        values.push_back(val.get_double());
                    }
                    config.optimization.param_ranges[key] = values;
                }
            }
        }

        simdjson::ondemand::object wf_obj;
        if (doc["walk_forward"].get_object().get(wf_obj) == simdjson::SUCCESS)
        {
            std::string_view start_date, end_date;
            wf_obj["start_date"].get_string().get(start_date);
            wf_obj["end_date"].get_string().get(end_date);
            int64_t in_sample_days, out_of_sample_days;
            wf_obj["in_sample_days"].get_int64().get(in_sample_days);
            wf_obj["out_of_sample_days"].get_int64().get(out_of_sample_days);
            config.walk_forward.start_date         = start_date;
            config.walk_forward.end_date           = end_date;
            config.walk_forward.in_sample_days     = in_sample_days;
            config.walk_forward.out_of_sample_days = out_of_sample_days;
        }

        simdjson::ondemand::object ml_obj;
        if (doc["machine_learning"].get_object().get(ml_obj) == simdjson::SUCCESS)
        {
            std::string_view model_path;
            ml_obj["model_path"].get_string().get(model_path);
            config.machine_learning.model_path = model_path;
            // Optional: "enabled": false turns the placeholder model off; "seed" fixes its output.
            bool enabled                       = true;
            if (ml_obj["enabled"].get_bool().get(enabled) == simdjson::SUCCESS)
            {
                config.machine_learning.enabled = enabled;
            }
            uint64_t seed = 0;
            if (ml_obj["seed"].get_uint64().get(seed) == simdjson::SUCCESS)
            {
                config.machine_learning.seed = seed;
            }
        }

        return config;
    }

}  // namespace hft_system