#include <initializer_list>
#include <set>
#include <string>
#include <vector>

#include "../../../include/live/config/LiveConfig.h"
#include "simdjson.h"

namespace hft_system::live
{
    const char* to_string(Mode mode)
    {
        switch (mode)
        {
            case Mode::BACKTEST:
                return "backtest";
            case Mode::PAPER:
                return "paper";
            case Mode::DRY_RUN:
                return "dry_run";
            case Mode::LIVE:
                return "live";
        }
        return "unknown";
    }

    namespace
    {
        // The DOM parser is used here rather than the On-Demand parser that
        // config/ConfigParser.cpp uses for the engine. On-Demand is forward-only, which
        // makes it awkward to validate a document independently of key order or to
        // detect keys we do not recognise. For a config file read once at startup the
        // DOM parser's cost is irrelevant, and strictness is worth far more.

        std::string join(const std::string& path,
                         std::string_view   key)
        {
            return path.empty() ? std::string(key) : path + "." + std::string(key);
        }

        template <typename T>
        Result<T> missing(const std::string& path,
                          std::string_view   key,
                          const char*        expected)
        {
            return Result<T>::fail(
                ErrorCode::PARSE,
                "config key '" + join(path, key) + "' is missing or is not " + expected);
        }

        Result<simdjson::dom::object> req_object(const simdjson::dom::object& parent,
                                                 const std::string&           path,
                                                 std::string_view             key)
        {
            simdjson::dom::object out;
            if (parent[key].get(out) != simdjson::SUCCESS)
            {
                return missing<simdjson::dom::object>(path, key, "an object");
            }
            return Result<simdjson::dom::object>::ok(out);
        }

        Result<std::string> req_string(const simdjson::dom::object& obj,
                                       const std::string&           path,
                                       std::string_view             key)
        {
            std::string_view view;
            if (obj[key].get_string().get(view) != simdjson::SUCCESS)
            {
                return missing<std::string>(path, key, "a string");
            }
            return Result<std::string>::ok(std::string(view));
        }

        Result<bool> req_bool(const simdjson::dom::object& obj,
                              const std::string&           path,
                              std::string_view             key)
        {
            bool value = false;
            if (obj[key].get_bool().get(value) != simdjson::SUCCESS)
            {
                return missing<bool>(path, key, "a boolean");
            }
            return Result<bool>::ok(value);
        }

        Result<int> req_int(const simdjson::dom::object& obj,
                            const std::string&           path,
                            std::string_view             key)
        {
            std::int64_t value = 0;
            if (obj[key].get_int64().get(value) != simdjson::SUCCESS)
            {
                return missing<int>(path, key, "an integer");
            }
            if (value < -2147483648LL || value > 2147483647LL)
            {
                return Result<int>::fail(ErrorCode::PARSE,
                                         "config key '" + join(path, key) + "' is out of range");
            }
            return Result<int>::ok(static_cast<int>(value));
        }

        // Money and rates are quoted strings in the JSON so they parse exactly. A bare
        // JSON number would arrive as a double, which is precisely what rule 10 forbids,
        // so a number here is an error with an explanatory message rather than a
        // convenience we silently accept.
        Result<Paise> req_paise(const simdjson::dom::object& obj,
                                const std::string&           path,
                                std::string_view             key)
        {
            std::string_view view;
            if (obj[key].get_string().get(view) != simdjson::SUCCESS)
            {
                return Result<Paise>::fail(
                    ErrorCode::PARSE,
                    "config key '" +
                        join(path, key) +
                        "' must be a quoted decimal string such as \"1000.00\", so that it can be "
                        "parsed exactly rather than as a floating point number");
            }
            auto parsed = Paise::parse_rupees(view);
            if (parsed.is_err())
            {
                return Result<Paise>::fail(
                    ErrorCode::PARSE,
                    "config key '" + join(path, key) + "': " + parsed.error().message);
            }
            return parsed;
        }

        Result<Rate> req_rate(const simdjson::dom::object& obj,
                              const std::string&           path,
                              std::string_view             key)
        {
            std::string_view view;
            if (obj[key].get_string().get(view) != simdjson::SUCCESS)
            {
                return Result<Rate>::fail(
                    ErrorCode::PARSE,
                    "config key '" +
                        join(path, key) +
                        "' must be a quoted percentage string such as \"0.1\", so that it can be "
                        "parsed exactly rather than as a floating point number");
            }
            auto parsed = Rate::parse_percent(view);
            if (parsed.is_err())
            {
                return Result<Rate>::fail(
                    ErrorCode::PARSE,
                    "config key '" + join(path, key) + "': " + parsed.error().message);
            }
            return parsed;
        }

        Result<IstTimeOfDay> req_time(const simdjson::dom::object& obj,
                                      const std::string&           path,
                                      std::string_view             key)
        {
            auto text = req_string(obj, path, key);
            if (text.is_err())
            {
                return Result<IstTimeOfDay>(text.error());
            }
            auto parsed = IstTimeOfDay::parse(text.value());
            if (parsed.is_err())
            {
                return Result<IstTimeOfDay>::fail(
                    ErrorCode::PARSE,
                    "config key '" + join(path, key) + "': " + parsed.error().message);
            }
            return parsed;
        }

        // Rejects keys we do not recognise. This is what catches a misspelled *optional*
        // key, which would otherwise be silently ignored and leave the bot running with
        // a default the author did not intend.
        //
        // JSON has no comment syntax, so by convention any key whose name begins with
        // "_comment" is documentation and is ignored. That keeps the cost rates
        // annotated in place, next to the figures a human has to verify.
        Status reject_unknown_keys(const simdjson::dom::object&            obj,
                                   const std::string&                      path,
                                   std::initializer_list<std::string_view> allowed)
        {
            const std::set<std::string_view> permitted(allowed.begin(), allowed.end());
            for (auto field : obj)
            {
                if (field.key.starts_with("_comment"))
                {
                    continue;
                }
                if (permitted.find(field.key) == permitted.end())
                {
                    return fail_status(ErrorCode::PARSE,
                                       "unrecognised config key '" +
                                           join(path, field.key) +
                                           "'; check the spelling");
                }
            }
            return ok_status();
        }

        Status require(bool               condition,
                       const std::string& message)
        {
            return condition ? ok_status() : fail_status(ErrorCode::PARSE, message);
        }

        Result<Mode> parse_mode(std::string_view text)
        {
            if (text == "backtest")
            {
                return Result<Mode>::ok(Mode::BACKTEST);
            }
            if (text == "paper")
            {
                return Result<Mode>::ok(Mode::PAPER);
            }
            if (text == "dry_run")
            {
                return Result<Mode>::ok(Mode::DRY_RUN);
            }
            if (text == "live")
            {
                return Result<Mode>::ok(Mode::LIVE);
            }
            return Result<Mode>::fail(
                ErrorCode::PARSE,
                "mode '" + std::string(text) + "' is not one of backtest, paper, dry_run, live");
        }

        // Threads an error out of a nested parse without repeating the same four lines at
        // every call site. The enclosing function's return type is named explicitly,
        // because these are used from functions returning different Result types.
#define LIVE_TRY_AS(ReturnType, target, expression) \
    do                                              \
    {                                               \
        auto _r = (expression);                     \
        if (_r.is_err())                            \
        {                                           \
            return Result<ReturnType>(_r.error());  \
        }                                           \
        (target) = _r.value();                      \
    } while (false)

#define LIVE_CHECK_AS(ReturnType, expression)      \
    do                                             \
    {                                              \
        auto _s = (expression);                    \
        if (_s.is_err())                           \
        {                                          \
            return Result<ReturnType>(_s.error()); \
        }                                          \
    } while (false)

#define LIVE_TRY(target, expression) LIVE_TRY_AS(LiveConfig, target, expression)
#define LIVE_CHECK(expression)       LIVE_CHECK_AS(LiveConfig, expression)

        Result<CostConfig> parse_costs(const simdjson::dom::object& root)
        {
            LIVE_CHECK_AS(CostConfig,
                          reject_unknown_keys(root,
                                              "costs",
                                              {"brokerage_delivery_percent",
                                               "brokerage_max_per_order",
                                               "stt_percent",
                                               "exchange_txn_percent",
                                               "sebi_fee_percent",
                                               "stamp_duty_percent",
                                               "gst_percent",
                                               "dp_charge_per_sell_scrip"}));

            CostConfig costs;
            auto       brokerage = req_rate(root, "costs", "brokerage_delivery_percent");
            if (brokerage.is_err())
            {
                return Result<CostConfig>(brokerage.error());
            }
            costs.brokerage_delivery = brokerage.value();

            auto stt = req_rate(root, "costs", "stt_percent");
            if (stt.is_err())
            {
                return Result<CostConfig>(stt.error());
            }
            costs.stt_rate = stt.value();

            auto txn = req_rate(root, "costs", "exchange_txn_percent");
            if (txn.is_err())
            {
                return Result<CostConfig>(txn.error());
            }
            costs.exchange_txn_rate = txn.value();

            auto sebi = req_rate(root, "costs", "sebi_fee_percent");
            if (sebi.is_err())
            {
                return Result<CostConfig>(sebi.error());
            }
            costs.sebi_fee_rate = sebi.value();

            auto stamp = req_rate(root, "costs", "stamp_duty_percent");
            if (stamp.is_err())
            {
                return Result<CostConfig>(stamp.error());
            }
            costs.stamp_duty_rate = stamp.value();

            auto gst = req_rate(root, "costs", "gst_percent");
            if (gst.is_err())
            {
                return Result<CostConfig>(gst.error());
            }
            costs.gst_rate = gst.value();

            auto dp = req_paise(root, "costs", "dp_charge_per_sell_scrip");
            if (dp.is_err())
            {
                return Result<CostConfig>(dp.error());
            }
            costs.dp_charge_per_sell_scrip = dp.value();

            // Optional. Absent means uncapped, which makes the model behave as a pure rate.
            if (root["brokerage_max_per_order"].error() == simdjson::SUCCESS)
            {
                auto cap = req_paise(root, "costs", "brokerage_max_per_order");
                if (cap.is_err())
                {
                    return Result<CostConfig>(cap.error());
                }
                if (!cap.value().is_positive())
                {
                    return Result<CostConfig>::fail(
                        ErrorCode::PARSE,
                        "costs.brokerage_max_per_order must be positive when present");
                }
                costs.brokerage_max_per_order = cap.value();
            }

            if (costs.dp_charge_per_sell_scrip.is_negative())
            {
                return Result<CostConfig>::fail(
                    ErrorCode::PARSE, "costs.dp_charge_per_sell_scrip must not be negative");
            }
            return Result<CostConfig>::ok(costs);
        }
    }  // namespace

    Result<LiveConfig> LiveConfigParser::parse_text(const std::string& live_json,
                                                    const std::string& costs_json)
    {
        simdjson::dom::parser live_parser;
        simdjson::dom::parser costs_parser;

        simdjson::dom::element live_doc;
        if (live_parser.parse(simdjson::padded_string(live_json)).get(live_doc) !=
            simdjson::SUCCESS)
        {
            return Result<LiveConfig>::fail(ErrorCode::PARSE, "live config is not valid JSON");
        }
        simdjson::dom::element costs_doc;
        if (costs_parser.parse(simdjson::padded_string(costs_json)).get(costs_doc) !=
            simdjson::SUCCESS)
        {
            return Result<LiveConfig>::fail(ErrorCode::PARSE, "costs config is not valid JSON");
        }

        simdjson::dom::object root;
        if (live_doc.get(root) != simdjson::SUCCESS)
        {
            return Result<LiveConfig>::fail(ErrorCode::PARSE, "live config root is not an object");
        }
        simdjson::dom::object costs_root;
        if (costs_doc.get(costs_root) != simdjson::SUCCESS)
        {
            return Result<LiveConfig>::fail(ErrorCode::PARSE, "costs config root is not an object");
        }

        LiveConfig config;

        LIVE_CHECK(reject_unknown_keys(root,
                                       "",
                                       {"mode",
                                        "instrument",
                                        "risk",
                                        "strategy",
                                        "market_hours",
                                        "paths",
                                        "execution",
                                        "paper",
                                        "live",
                                        "_comment"}));

        // --- mode ---
        std::string mode_text;
        LIVE_TRY(mode_text, req_string(root, "", "mode"));
        LIVE_TRY(config.mode, parse_mode(mode_text));

        // --- instrument ---
        simdjson::dom::object instrument;
        LIVE_TRY(instrument, req_object(root, "", "instrument"));
        LIVE_CHECK(reject_unknown_keys(instrument, "instrument", {"trading_symbol", "tick_size"}));
        LIVE_TRY(config.instrument.trading_symbol,
                 req_string(instrument, "instrument", "trading_symbol"));
        LIVE_TRY(config.instrument.tick_size, req_paise(instrument, "instrument", "tick_size"));
        LIVE_CHECK(require(!config.instrument.trading_symbol.empty(),
                           "instrument.trading_symbol must not be empty"));
        LIVE_CHECK(require(config.instrument.tick_size.is_positive(),
                           "instrument.tick_size must be positive; it comes from the instrument "
                           "master or this config and is never hardcoded"));

        // --- risk ---
        simdjson::dom::object risk;
        LIVE_TRY(risk, req_object(root, "", "risk"));
        LIVE_CHECK(reject_unknown_keys(risk,
                                       "risk",
                                       {"capital_cap",
                                        "drawdown_floor",
                                        "max_order_notional",
                                        "price_band_percent",
                                        "max_ltp_age_seconds"}));
        LIVE_TRY(config.risk.capital_cap, req_paise(risk, "risk", "capital_cap"));
        LIVE_TRY(config.risk.drawdown_floor, req_paise(risk, "risk", "drawdown_floor"));
        LIVE_TRY(config.risk.max_order_notional, req_paise(risk, "risk", "max_order_notional"));
        LIVE_TRY(config.risk.price_band, req_rate(risk, "risk", "price_band_percent"));
        LIVE_TRY(config.risk.max_ltp_age_seconds, req_int(risk, "risk", "max_ltp_age_seconds"));

        LIVE_CHECK(
            require(config.risk.capital_cap.is_positive(), "risk.capital_cap must be positive"));
        LIVE_CHECK(require(config.risk.capital_cap.raw() <= kAbsoluteCapitalCapPaise,
                           "risk.capital_cap is " +
                               config.risk.capital_cap.to_string() +
                               " but this bot is hard-capped at " +
                               Paise(kAbsoluteCapitalCapPaise).to_string() +
                               " forever; lower the cap rather than raising it"));
        LIVE_CHECK(require(!config.risk.drawdown_floor.is_negative(),
                           "risk.drawdown_floor must not be negative"));
        LIVE_CHECK(require(config.risk.drawdown_floor < config.risk.capital_cap,
                           "risk.drawdown_floor must be below risk.capital_cap, otherwise the bot "
                           "halts before it can ever trade"));
        LIVE_CHECK(require(config.risk.max_order_notional.is_positive(),
                           "risk.max_order_notional must be positive"));
        LIVE_CHECK(require(config.risk.max_order_notional <= config.risk.capital_cap,
                           "risk.max_order_notional must not exceed risk.capital_cap"));
        LIVE_CHECK(
            require(!config.risk.price_band.is_zero(),
                    "risk.price_band_percent must be non-zero, or no limit price is acceptable"));
        LIVE_CHECK(require(config.risk.max_ltp_age_seconds > 0,
                           "risk.max_ltp_age_seconds must be positive"));

        // --- strategy ---
        simdjson::dom::object strategy;
        LIVE_TRY(strategy, req_object(root, "", "strategy"));
        LIVE_CHECK(reject_unknown_keys(strategy, "strategy", {"sma_length"}));
        LIVE_TRY(config.strategy.sma_length, req_int(strategy, "strategy", "sma_length"));
        LIVE_CHECK(
            require(config.strategy.sma_length >= 2, "strategy.sma_length must be at least 2"));

        // --- market hours ---
        simdjson::dom::object hours;
        LIVE_TRY(hours, req_object(root, "", "market_hours"));
        LIVE_CHECK(reject_unknown_keys(hours, "market_hours", {"open", "close"}));
        LIVE_TRY(config.market_hours.open, req_time(hours, "market_hours", "open"));
        LIVE_TRY(config.market_hours.close, req_time(hours, "market_hours", "close"));
        LIVE_CHECK(require(config.market_hours.open < config.market_hours.close,
                           "market_hours.open must be before market_hours.close"));

        // --- paths ---
        simdjson::dom::object paths;
        LIVE_TRY(paths, req_object(root, "", "paths"));
        LIVE_CHECK(reject_unknown_keys(
            paths, "paths", {"state_dir", "token_file", "holiday_file", "database"}));
        LIVE_TRY(config.paths.state_dir, req_string(paths, "paths", "state_dir"));
        LIVE_TRY(config.paths.token_file, req_string(paths, "paths", "token_file"));
        LIVE_TRY(config.paths.holiday_file, req_string(paths, "paths", "holiday_file"));
        LIVE_TRY(config.paths.database, req_string(paths, "paths", "database"));
        LIVE_CHECK(require(!config.paths.state_dir.empty(), "paths.state_dir must not be empty"));
        LIVE_CHECK(require(!config.paths.token_file.empty(), "paths.token_file must not be empty"));
        LIVE_CHECK(
            require(!config.paths.holiday_file.empty(), "paths.holiday_file must not be empty"));
        LIVE_CHECK(require(!config.paths.database.empty(), "paths.database must not be empty"));

        // --- execution ---
        simdjson::dom::object execution;
        LIVE_TRY(execution, req_object(root, "", "execution"));
        LIVE_CHECK(reject_unknown_keys(
            execution,
            "execution",
            {"poll_interval_seconds", "order_timeout_seconds", "min_order_interval_ms"}));
        LIVE_TRY(config.execution.poll_interval_seconds,
                 req_int(execution, "execution", "poll_interval_seconds"));
        LIVE_TRY(config.execution.order_timeout_seconds,
                 req_int(execution, "execution", "order_timeout_seconds"));
        LIVE_TRY(config.execution.min_order_interval_ms,
                 req_int(execution, "execution", "min_order_interval_ms"));
        LIVE_CHECK(require(config.execution.poll_interval_seconds > 0,
                           "execution.poll_interval_seconds must be positive"));
        LIVE_CHECK(
            require(config.execution.order_timeout_seconds > config.execution.poll_interval_seconds,
                    "execution.order_timeout_seconds must exceed poll_interval_seconds, "
                    "otherwise the order times out before it is ever polled"));
        LIVE_CHECK(
            require(config.execution.min_order_interval_ms >= 1000,
                    "execution.min_order_interval_ms must be at least 1000: constraint 5 caps "
                    "this bot at one order per second"));

        // --- paper ---
        simdjson::dom::object paper;
        LIVE_TRY(paper, req_object(root, "", "paper"));
        LIVE_CHECK(reject_unknown_keys(paper, "paper", {"slippage_percent", "starting_cash"}));
        LIVE_TRY(config.paper.slippage, req_rate(paper, "paper", "slippage_percent"));
        LIVE_TRY(config.paper.starting_cash, req_paise(paper, "paper", "starting_cash"));
        LIVE_CHECK(require(!config.paper.starting_cash.is_negative(),
                           "paper.starting_cash must not be negative"));

        // --- live ---
        simdjson::dom::object live;
        LIVE_TRY(live, req_object(root, "", "live"));
        LIVE_CHECK(reject_unknown_keys(live, "live", {"enabled"}));
        LIVE_TRY(config.live.enabled, req_bool(live, "live", "enabled"));

        // --- costs, from the second file ---
        LIVE_TRY(config.costs, parse_costs(costs_root));

        return Result<LiveConfig>::ok(config);
    }

#undef LIVE_TRY
#undef LIVE_TRY_AS
#undef LIVE_CHECK_AS
#undef LIVE_CHECK

    Result<LiveConfig> LiveConfigParser::parse_files(const std::string& live_json_path,
                                                     const std::string& costs_json_path)
    {
        simdjson::padded_string live_text;
        if (simdjson::padded_string::load(live_json_path).get(live_text) != simdjson::SUCCESS)
        {
            return Result<LiveConfig>::fail(
                ErrorCode::PARSE, "could not read live config file '" + live_json_path + "'");
        }
        simdjson::padded_string costs_text;
        if (simdjson::padded_string::load(costs_json_path).get(costs_text) != simdjson::SUCCESS)
        {
            return Result<LiveConfig>::fail(
                ErrorCode::PARSE, "could not read costs config file '" + costs_json_path + "'");
        }
        return parse_text(std::string(live_text.data(), live_text.size()),
                          std::string(costs_text.data(), costs_text.size()));
    }

}  // namespace hft_system::live
