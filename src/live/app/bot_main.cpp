// bot — trades a session on the backtester's signals.
//
//   Groww bars ──► bot ──► backtester (SignalEngine): BUY / SELL / nothing
//                   │
//                   └──► sizes the order, checks the guards, places it at once with the
//                        broker, follows it until it fills or times out, keeps the books,
//                        and writes it all to a run file the web UI shows.
//
// The broker is a paper broker on our side (the Groww API access is read-only), filling
// against the live Groww price. Swapping in a broker that sends real orders changes nothing
// else here.
//
// Usage:
//   bot [--strategy NAME] [--interval MIN] [--history-days N] [--poll SEC] [--settle SEC]
//       [--config PATH] [--live-config PATH] [--token PATH]
//       [--rehearse YYYY-MM-DD | --replay FILE [--warm-up N]] [--verbose]
//
//   (no mode)        today's session, live, during market hours
//   --rehearse DATE  DATE's real session from Groww, bar by bar on a simulated clock
//   --replay FILE    a recorded session (data/sessions/*.csv), no network; --warm-up N sets
//                    how many leading rows are history (default: every day before the last)
//
// Exit codes: 0 when the session ran to its end or to Ctrl-C, 1 on any error, 2 on bad usage.

#include <atomic>
#include <csignal>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <memory>
#include <sstream>
#include <string>

#include "../../../include/analytics/RunFile.h"
#include "../../../include/config/ConfigParser.h"
#include "../../../include/core/Log.h"
#include "../../../include/data/RecordedBarSource.h"
#include "../../../include/live/broker/CprHttpClient.h"
#include "../../../include/live/broker/GrowwDataClient.h"
#include "../../../include/live/broker/PaperBroker.h"
#include "../../../include/live/config/LiveConfig.h"
#include "../../../include/live/data/GrowwBarSource.h"
#include "../../../include/live/ops/HolidayFile.h"
#include "../../../include/live/ops/TokenFile.h"
#include "../../../include/live/session/PriceBoard.h"
#include "../../../include/live/session/SessionBot.h"
#include "../../../include/strategy/SignalEngine.h"

using namespace hft_system::live;

namespace
{
    struct Options
    {
        std::string strategy;
        int         interval_minutes = 5;
        int         history_days     = 5;
        int         poll_seconds     = 15;
        int         settle_seconds   = 10;
        long long   warm_up          = -1;
        std::string config_path      = std::string(PROJECT_SOURCE_DIR) + "/config.json";
        std::string live_config_path = std::string(PROJECT_SOURCE_DIR) + "/config/live.json";
        std::string costs_path       = std::string(PROJECT_SOURCE_DIR) + "/config/costs.json";
        std::string token_path;
        std::string rehearse;
        std::string replay;
        bool        verbose = false;
    };

    void print_usage()
    {
        std::cout << "bot — trade a session on the backtester's signals, and report.\n\n"
                  << "  --strategy NAME       ";
        for (const auto& name : hft_system::ConfigParser::strategy_names())
        {
            std::cout << name << " ";
        }
        std::cout
            << "\n"
            << "  --interval MIN        1, 5, 10, 60 or 240 (default 5)\n"
            << "  --history-days N      days of earlier bars the strategy warms up on (default 5)\n"
            << "  --poll SEC            how often to ask Groww for an overdue bar (default 15)\n"
            << "  --settle SEC          wait after a bar ends before trusting it (default 10)\n"
            << "  --config PATH         strategies (default config.json)\n"
            << "  --live-config PATH    instrument, session, risk (default config/live.json)\n"
            << "  --token PATH          token file (default from the live config)\n"
            << "  --rehearse DATE       DATE's real session from Groww, on a simulated clock\n"
            << "  --replay FILE         a recorded session, no network\n"
            << "  --warm-up N           with --replay: leading rows that are history\n"
            << "  --verbose             log every step\n"
            << "  --help\n";
    }

    bool parse_options(int      argc,
                       char**   argv,
                       Options& options,
                       bool&    wants_help)
    {
        for (int i = 1; i < argc; ++i)
        {
            const std::string flag  = argv[i];
            auto              value = [&](std::string& target)
            {
                if (i + 1 >= argc)
                {
                    std::cerr << "error: " << flag << " needs a value\n";
                    return false;
                }
                target = argv[++i];
                return true;
            };
            auto number = [&](auto& target)
            {
                std::string text;
                if (!value(text))
                {
                    return false;
                }
                try
                {
                    std::size_t     used   = 0;
                    const long long parsed = std::stoll(text, &used);
                    if (used != text.size() || parsed < 0)
                    {
                        throw std::invalid_argument(text);
                    }
                    target = static_cast<std::remove_reference_t<decltype(target)>>(parsed);
                    return true;
                }
                catch (...)
                {
                    std::cerr << "error: " << flag << " needs a whole number, not '" << text
                              << "'\n";
                    return false;
                }
            };

            if (flag == "--help" || flag == "-h")
            {
                wants_help = true;
                return true;
            }
            else if (flag == "--strategy")
            {
                if (!value(options.strategy))
                {
                    return false;
                }
            }
            else if (flag == "--interval")
            {
                if (!number(options.interval_minutes))
                {
                    return false;
                }
            }
            else if (flag == "--history-days")
            {
                if (!number(options.history_days))
                {
                    return false;
                }
            }
            else if (flag == "--poll")
            {
                if (!number(options.poll_seconds))
                {
                    return false;
                }
            }
            else if (flag == "--settle")
            {
                if (!number(options.settle_seconds))
                {
                    return false;
                }
            }
            else if (flag == "--warm-up")
            {
                if (!number(options.warm_up))
                {
                    return false;
                }
            }
            else if (flag == "--config")
            {
                if (!value(options.config_path))
                {
                    return false;
                }
            }
            else if (flag == "--live-config")
            {
                if (!value(options.live_config_path))
                {
                    return false;
                }
            }
            else if (flag == "--token")
            {
                if (!value(options.token_path))
                {
                    return false;
                }
            }
            else if (flag == "--rehearse")
            {
                if (!value(options.rehearse))
                {
                    return false;
                }
            }
            else if (flag == "--replay")
            {
                if (!value(options.replay))
                {
                    return false;
                }
            }
            else if (flag == "--verbose")
            {
                options.verbose = true;
            }
            else
            {
                std::cerr << "error: unknown option '" << flag << "'\n";
                return false;
            }
        }
        if (!options.rehearse.empty() && !options.replay.empty())
        {
            std::cerr << "error: --rehearse and --replay are different modes; pick one\n";
            return false;
        }
        return true;
    }

    // Ctrl-C asks the source to stop; the session then ends normally and reports.
    std::atomic<hft_system::BarSource*> g_source{nullptr};

    extern "C" void on_interrupt(int)
    {
        if (hft_system::BarSource* source = g_source.load())
        {
            source->request_stop();
        }
    }

    // The bars as they arrived, in the CSV layout the backtester and --replay read.
    class Recording
    {
    public:
        explicit Recording(const std::string& path) : path_(path)
        {
            if (!path_.empty())
            {
                file_.open(path_, std::ios::trunc);
                file_ << "timestamp,open,high,low,close,volume\n";
            }
        }

        void add(const hft_system::OhlcvBar& bar)
        {
            if (!file_.is_open())
            {
                return;
            }
            file_ << bar.start_epoch_seconds << ',' << bar.open << ',' << bar.high << ',' << bar.low
                  << ',' << bar.close << ',' << bar.volume << '\n';
            file_.flush();
        }

        const std::string& path() const
        {
            return path_;
        }

    private:
        std::string   path_;
        std::ofstream file_;
    };

    // `stem` + `extension`, with -2, -3 ... added if that file already exists, so a second run
    // never overwrites the first.
    std::string fresh_path(const std::string& stem,
                           const std::string& extension)
    {
        std::string path = stem + extension;
        for (int n = 2; std::filesystem::exists(path); ++n)
        {
            path = stem + "-" + std::to_string(n) + extension;
        }
        return path;
    }

    std::string hhmm(const std::string& label)
    {
        // "2026-09-28 09:20:00 IST" or "2026-09-28 09:20 IST" -> "09:20"
        return label.size() >= 16 ? label.substr(11, 5) : label;
    }

    void print_bar(const BarReport& report)
    {
        std::ostringstream line;
        line << "  " << hhmm(report.label) << "  close " << std::setw(8) << report.close.to_string()
             << "   equity " << std::setw(9) << report.equity.to_string() << " · holding "
             << report.holding;
        std::cout << line.str() << "\n";
        for (const std::string& action : report.actions)
        {
            std::cout << "           → " << action << "\n";
        }
        std::cout << std::flush;
    }

    void print_metrics(const std::map<std::string,
                                      double>& m)
    {
        auto val = [&](const char* key)
        {
            auto it = m.find(key);
            return it != m.end() ? it->second : 0.0;
        };
        std::cout << std::fixed << std::setprecision(2)
                  << "\n========================================\n"
                  << "        SESSION RESULT\n"
                  << "========================================\n"
                  << "  Initial Equity   : " << val("initial_equity") << "\n"
                  << "  Final Equity     : " << val("final_equity") << "\n"
                  << "  Total Return     : " << val("total_return_pct") << " %\n"
                  << "  Max Drawdown     : " << val("max_drawdown_pct") << " %\n"
                  << "  Closed Trades    : " << static_cast<long long>(val("total_trades")) << "\n"
                  << "  Win Rate         : " << val("win_rate_pct") << " %\n"
                  << "========================================\n";
    }
}  // namespace

int main(int    argc,
         char** argv)
{
    Options options;
    bool    wants_help = false;
    if (!parse_options(argc, argv, options, wants_help))
    {
        return 2;
    }
    if (wants_help)
    {
        print_usage();
        return 0;
    }

    hft_system::Log::init();
    spdlog::set_level(options.verbose ? spdlog::level::trace : spdlog::level::info);
    auto log = hft_system::Log::get_logger();

    int exit_code = 1;
    try
    {
        // --- what to trade (config/live.json) and on which signals (config.json) ---
        auto live_result =
            LiveConfigParser::parse_files(options.live_config_path, options.costs_path);
        if (live_result.is_err())
        {
            throw std::runtime_error("live config: " + live_result.error().describe());
        }
        const LiveConfig  live   = live_result.value();
        const std::string symbol = live.instrument.trading_symbol;

        hft_system::Config engine_config = hft_system::ConfigParser::parse(options.config_path);
        engine_config.data.symbol        = symbol;
        for (auto& strategy : engine_config.strategies)
        {
            strategy.symbol = symbol;
        }
        if (!options.strategy.empty())
        {
            hft_system::ConfigParser::select_strategy(engine_config, options.strategy);
        }
        if (engine_config.strategies.empty())
        {
            throw std::runtime_error(
                "no strategy: name one with --strategy or list one in the config");
        }
        const auto& strategy = engine_config.strategies.front();
        auto        engine   = std::make_shared<hft_system::SignalEngine>(engine_config.strategies);

        const int session_minutes = (live.market_hours.close.seconds_since_midnight() -
                                     live.market_hours.open.seconds_since_midnight()) /
                                    60;

        // --- the clock, the bars, and the price the broker fills against ---
        const bool                             replay   = !options.replay.empty();
        const bool                             rehearse = !options.rehearse.empty();
        std::shared_ptr<IClock>                clock;
        std::shared_ptr<FixedClock>            simulated;
        GrowwBarSource::Sleeper                sleeper;
        std::shared_ptr<PriceBoard>            board;
        std::shared_ptr<hft_system::BarSource> source;
        std::shared_ptr<GrowwBarSource>        groww_source;
        std::shared_ptr<IMarketDataSource>     market;
        IstDate                                session_date{};
        std::string                            mode;

        if (replay)
        {
            const std::size_t warm_up =
                options.warm_up >= 0
                    ? static_cast<std::size_t>(options.warm_up)
                    : hft_system::RecordedBarSource::rows_before_last_day(options.replay);
            auto recorded =
                std::make_shared<hft_system::RecordedBarSource>(options.replay, warm_up);
            if (recorded->size() <= warm_up)
            {
                throw std::runtime_error("the recording has no bars after its " +
                                         std::to_string(warm_up) +
                                         " history rows");
            }
            source = recorded;
            if (auto date = IstDate::parse(recorded->last_bar().label.substr(0, 10)); date.is_ok())
            {
                session_date = date.value();
            }
            board     = std::make_shared<PriceBoard>();
            market    = board;
            // The clock follows the bars: each is acted on when it would have settled.
            simulated = std::make_shared<FixedClock>(Instant{});
            clock     = simulated;
            mode      = "Replay of " + std::filesystem::path(options.replay).filename().string();
        }
        else
        {
            if (rehearse)
            {
                auto date = IstDate::parse(options.rehearse);
                if (date.is_err())
                {
                    throw std::runtime_error("--rehearse: " + date.error().describe());
                }
                const int open = live.market_hours.open.seconds_since_midnight() - 60;
                simulated      = std::make_shared<FixedClock>(
                    date.value(), IstTimeOfDay{open / 3600, (open % 3600) / 60, 0});
                clock   = simulated;
                sleeper = [simulated](std::chrono::milliseconds duration)
                { simulated->set(simulated->now() + duration); };
                mode = "Rehearsal of " + options.rehearse + " on a simulated clock";
            }
            else
            {
                clock = std::make_shared<SystemClock>();
                mode  = "Live";
            }
            session_date = ist_date_of(clock->now());

            auto holidays = read_holiday_file(live.paths.holiday_file);
            if (holidays.is_err())
            {
                throw std::runtime_error(holidays.error().describe());
            }
            if (!is_trading_day(session_date, holidays.value()))
            {
                throw std::runtime_error(session_date.to_string() +
                                         " is not an NSE trading day (weekend or listed holiday)");
            }
            if (!rehearse &&
                clock->now() >=
                instant_of_ist(session_date, live.market_hours.close) +
                std::chrono::seconds{options.settle_seconds})
            {
                throw std::runtime_error(
                    "today's session closed at " +
                    live.market_hours.close.to_string() +
                    " IST. Rehearse a past session with --rehearse DATE, or replay a recording "
                    "with --replay data/sessions/<file>.csv");
            }

            SystemClock       real_clock;
            const std::string token_path =
                options.token_path.empty() ? live.paths.token_file : options.token_path;
            auto token = TokenFile::read(token_path, real_clock.now());
            if (token.is_err())
            {
                throw std::runtime_error(
                    "token: " + token.error().describe() + " (run scripts/login.sh)");
            }
            auto client = std::make_shared<GrowwDataClient>(std::make_shared<CprHttpClient>(),
                                                            token.value().value);

            GrowwBarSource::Settings settings;
            settings.trading_symbol   = symbol;
            settings.interval_minutes = options.interval_minutes;
            settings.session          = live.market_hours;
            settings.history_days     = options.history_days;
            settings.poll_interval    = std::chrono::seconds{options.poll_seconds};
            settings.settle           = std::chrono::seconds{options.settle_seconds};
            if (auto valid = GrowwBarSource::validate(settings); valid.is_err())
            {
                throw std::runtime_error(valid.error().describe());
            }
            groww_source = std::make_shared<GrowwBarSource>(client,
                                                            clock,
                                                            settings,
                                                            sleeper,
                                                            [log](const std::string& message)
                                                            { log->warn("Groww: {}", message); });
            if (auto history = groww_source->load_history(); history.is_err())
            {
                throw std::runtime_error("could not load history: " + history.error().describe());
            }
            source = groww_source;

            if (rehearse)
            {
                board  = std::make_shared<PriceBoard>();
                market = board;  // a past day has no live quote: fill against the last close
            }
            else
            {
                market = client;  // live: fill against Groww's real quote
            }
        }

        // --- the broker and the bot ---
        auto broker = std::make_shared<PaperBroker>(live, market, clock, "");
        broker->set_allow_same_day_sell(true);

        const std::string tag = std::string(replay ? "_replay" : rehearse ? "_rehearsal" : "");
        std::filesystem::create_directories(std::string(PROJECT_SOURCE_DIR) + "/runs");
        std::filesystem::create_directories(std::string(PROJECT_SOURCE_DIR) + "/data/sessions");
        const std::string stem = session_date.to_string() +
                                 "_bot_" +
                                 symbol +
                                 "_" +
                                 strategy.name +
                                 "_" +
                                 std::to_string(options.interval_minutes) +
                                 "m" +
                                 tag;
        const std::string run_path =
            fresh_path(std::string(PROJECT_SOURCE_DIR) + "/runs/" + stem, ".json");
        Recording recording(replay ? ""
                                   : fresh_path(std::string(PROJECT_SOURCE_DIR) +
                                                    "/data/sessions/" +
                                                    symbol +
                                                    "_" +
                                                    std::to_string(options.interval_minutes) +
                                                    "m_" +
                                                    session_date.to_string() +
                                                    tag,
                                                ".csv"));

        std::ostringstream params;
        if (strategy.name == "DONCHIAN_BREAKOUT")
        {
            params << "entry " << strategy.params.entry_lookback << ", exit "
                   << strategy.params.exit_lookback << ", ATR " << strategy.params.atr_length
                   << " x" << strategy.params.atr_stop_multiple;
        }
        else if (strategy.name == "MOVING_AVERAGE_CROSS")
        {
            params << strategy.params.short_window << "/" << strategy.params.long_window;
        }

        hft_system::RunHeader header;
        header.kind             = "live";
        header.symbol           = symbol;
        header.strategy         = strategy.name;
        header.interval_minutes = options.interval_minutes;
        header.initial_capital  = static_cast<double>(live.paper.starting_cash.raw()) / 100.0;
        header.details          = {
            {    "Mode",                                             mode                        },
            {"Strategy",  strategy.name + (params.str().empty() ? "" : " (" + params.str() + ")")},
            { "Signals",
             "from the backtester, on each completed " +
             std::to_string(options.interval_minutes) +
             "-minute bar"                                                                       },
            {  "Orders",
             "limit at the last price ± 0.5 %, placed when the signal arrives, cancelled if "
             "unfilled after 2 bars"                                                             },
            {   "Fills",
             std::string(market == board ? "against the last close"
             : "against the live Groww price") +
             ", slippage " +
             live.paper.slippage.to_percent_string() +
             " %"                                                                                },
            {   "Costs", "Groww delivery charges from config/costs.json, every fee on every fill"},
            {  "Sizing",
             "whole shares, cash and fees within " +
             live.risk.capital_cap.to_string() +
             ", long only"                                                                       }
        };
        if (!recording.path().empty())
        {
            header.details.push_back({"Recording", recording.path()});
        }
        auto run_file = std::make_shared<hft_system::RunFileWriter>(run_path, header);

        SessionBot::Settings bot_settings;
        bot_settings.trading_symbol     = symbol;
        bot_settings.interval_minutes   = options.interval_minutes;
        bot_settings.limit_band         = Rate::parse_percent("0.5").value();
        bot_settings.order_timeout_bars = 2;
        bot_settings.kill_file = (std::filesystem::path(live.paths.state_dir) / "KILL").string();
        bot_settings.bars_per_year = 252.0 * session_minutes / options.interval_minutes;
        SessionBot bot(live, bot_settings, broker, engine, clock, run_file, board);

        std::cout << "\n========================================\n"
                  << "        BOT\n"
                  << "========================================\n"
                  << "  Symbol           : " << symbol << " (NSE cash)\n"
                  << "  Mode             : " << mode << "\n"
                  << "  Strategy         : " << strategy.name
                  << (params.str().empty() ? "" : " (" + params.str() + ")") << "\n"
                  << "  Bars             : " << options.interval_minutes << "-minute\n"
                  << "  Capital          : " << live.paper.starting_cash.to_string()
                  << ", whole shares, all fees counted\n"
                  << "  Run file         : " << run_path << "\n"
                  << "  Watch it         : scripts/ui.sh, then open http://127.0.0.1:8080\n\n";

        // --- history, then the session ---
        const auto history = source->history();
        for (const auto& bar : history)
        {
            bot.warm_up(bar);
            recording.add(bar);
        }
        bot.write_progress();
        std::cout << "  Warmed up on " << history.size()
                  << " earlier bars; nothing was traded on them.\n"
                  << (replay ? "" : "  Following the session. Ctrl-C ends it early and reports.\n")
                  << "\n"
                  << std::flush;

        g_source.store(source.get());
        std::signal(SIGINT, on_interrupt);
        std::signal(SIGTERM, on_interrupt);

        std::size_t bars = 0;
        while (true)
        {
            const auto batch = source->next();
            if (batch.empty())
            {
                break;
            }
            for (const auto& bar : batch)
            {
                if (replay)
                {
                    // Acted on when it would have settled, as a live session would.
                    simulated->set(Instant{std::chrono::seconds{bar.start_epoch_seconds}} +
                                   std::chrono::minutes{options.interval_minutes} +
                                   std::chrono::seconds{options.settle_seconds});
                }
                recording.add(bar);
                print_bar(bot.on_bar(bar));
                ++bars;
            }
        }
        std::signal(SIGINT, SIG_DFL);
        std::signal(SIGTERM, SIG_DFL);
        g_source.store(nullptr);

        std::string status = "finished";
        std::string note;
        if (groww_source && groww_source->failure())
        {
            status = "failed";
            note   = groww_source->failure()->describe();
        }
        else if (groww_source && groww_source->stop_requested())
        {
            status = "stopped";
            note   = "ended early with Ctrl-C";
        }

        const auto metrics = bot.finish(status, note);
        std::cout << "\n  Bars traded      : " << bars << "\n";
        if (metrics.empty())
        {
            std::cout
                << "  No bar completed during the session, so there is nothing to score yet.\n";
        }
        else
        {
            print_metrics(metrics);
        }
        std::cout << "\n  Run file         : " << run_path << "\n";
        if (!recording.path().empty())
        {
            std::cout << "  Recording        : " << recording.path() << "\n"
                      << "  Replay it        : ./build/bin/bot --replay " << recording.path()
                      << " --interval " << options.interval_minutes
                      << (options.strategy.empty() ? "" : " --strategy " + options.strategy)
                      << "\n";
        }

        if (status == "failed")
        {
            std::cerr << "\nThe session ended early: " << note << "\n";
            exit_code = 1;
        }
        else
        {
            exit_code = 0;
        }
    }
    catch (const std::exception& e)
    {
        log->critical("{}", e.what());
    }

    hft_system::Log::shutdown();
    return exit_code;
}
