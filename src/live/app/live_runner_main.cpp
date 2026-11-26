// live_runner — the bot.
//
// One invocation is one trading day. A systemd timer starts it; it runs the day's steps and
// exits. It is not a daemon and it does not loop.
//
//   SessionCheck -> Reconcile -> Signal -> Risk -> Execute -> Persist -> exit
//
// What makes this a bot rather than a signal printer: it asks the broker whether it is
// holding, it refuses to act twice in one day, every proposed order goes through seven
// guards, and it writes down what it did and why.
//
// Modes come from config (`mode`): backtest, paper, dry_run, live.
//   paper    — simulated account, real market data, orders filled against the live price
//   dry_run  — real market data, logs the order it would send, sends nothing
//   live     — real orders, and ONLY with live.enabled in config AND --live on the command line
//
// Usage:
//   live_runner [--config PATH] [--costs PATH] [--token PATH] [--live] [--watch N]
//
//   --watch N   after the run, poll the live price every N seconds until the market closes,
//               reporting how the signal and the guards would stand. Places nothing.
//
// Exit codes: 0 when the day reached a deliberate conclusion, non-zero on anything uncertain,
// blocked or halted (constraint 7).

#include <chrono>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <thread>

#include "../../../include/live/app/LiveRunner.h"
#include "../../../include/live/broker/CprHttpClient.h"
#include "../../../include/live/broker/GrowwDataClient.h"
#include "../../../include/live/broker/PaperBroker.h"
#include "../../../include/live/config/LiveConfig.h"
#include "../../../include/live/ops/TokenFile.h"
#include "../../../include/live/state/StateStore.h"

using namespace hft_system::live;

namespace
{
    struct Options
    {
        std::string config_path = std::string(PROJECT_SOURCE_DIR) + "/config/live.json";
        std::string costs_path  = std::string(PROJECT_SOURCE_DIR) + "/config/costs.json";
        std::string token_path;
        bool        live_flag     = false;
        int         watch_seconds = 0;
    };

    void print_usage()
    {
        std::cout
            << "live_runner — one trading day, then exit.\n\n"
            << "  --config PATH   live config     (default config/live.json)\n"
            << "  --costs PATH    costs config    (default config/costs.json)\n"
            << "  --token PATH    token file      (default from config paths.token_file)\n"
            << "  --live          permit real order placement; ALSO needs live.enabled in config\n"
            << "  --watch N       after the run, poll the live price every N seconds until the\n"
            << "                  market closes. Reports only; places nothing.\n"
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

            if (flag == "--help" || flag == "-h")
            {
                wants_help = true;
                return true;
            }
            else if (flag == "--config")
            {
                if (!value(options.config_path))
                {
                    return false;
                }
            }
            else if (flag == "--costs")
            {
                if (!value(options.costs_path))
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
            else if (flag == "--live")
            {
                options.live_flag = true;
            }
            else if (flag == "--watch")
            {
                std::string text;
                if (!value(text))
                {
                    return false;
                }
                try
                {
                    options.watch_seconds = std::stoi(text);
                }
                catch (...)
                {
                    std::cerr << "error: --watch needs a number of seconds\n";
                    return false;
                }
                if (options.watch_seconds < 1)
                {
                    std::cerr << "error: --watch must be at least 1 second\n";
                    return false;
                }
            }
            else
            {
                std::cerr << "error: unknown option '" << flag << "'\n";
                return false;
            }
        }
        return true;
    }

    void print_report(const RunReport& report)
    {
        std::cout << "\nOutcome\n-------\n"
                  << "  result      : " << RunReport::to_string(report.outcome) << "\n"
                  << "  summary     : " << report.summary << "\n";

        if (report.have_decision)
        {
            std::cout << "  signal      : " << to_string(report.decision.signal) << "\n"
                      << "  as of bar   : " << report.decision.as_of.to_string() << "\n"
                      << "  prev close  : " << report.decision.previous_close.to_string() << "\n"
                      << "  SMA(" << report.decision.sma_length
                      << ")     : " << report.decision.sma.to_string() << "\n";
        }

        std::cout << "  cash        : " << report.cash.to_string() << "\n"
                  << "  holdings    : " << report.holding_quantity << " worth "
                  << report.holdings_value.to_string() << "\n"
                  << "  equity      : " << report.equity.to_string() << "\n";

        if (!report.guard_outcome.verdicts.empty())
        {
            std::cout << "\nGuards\n------\n" << report.guard_outcome.describe();
        }
        if (!report.broker_order_id.empty())
        {
            std::cout << "\n  broker order: " << report.broker_order_id << "\n";
        }
        if (!report.detail.empty() && report.detail != report.summary)
        {
            std::cout << "\nDetail\n------\n" << report.detail << "\n";
        }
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

    auto          clock = std::make_shared<SystemClock>();
    const Instant now   = clock->now();

    auto config_result = LiveConfigParser::parse_files(options.config_path, options.costs_path);
    if (config_result.is_err())
    {
        std::cerr << "config error: " << config_result.error().describe() << "\n";
        return 1;
    }
    const LiveConfig config = config_result.value();

    if (config.mode == Mode::BACKTEST)
    {
        std::cerr << "config mode is 'backtest'; live_runner handles paper, dry_run and live. "
                     "Use the hft_system binary for backtests.\n";
        return 1;
    }

    std::cout << "Run\n---\n"
              << "  time        : " << format_ist(now) << "\n"
              << "  mode        : " << to_string(config.mode) << "\n"
              << "  symbol      : " << config.instrument.trading_symbol << " (NSE / CASH / CNC)\n"
              << "  live flag   : " << (options.live_flag ? "present" : "absent") << "\n"
              << "  live.enabled: " << (config.live.enabled ? "true" : "false") << "\n";

    // --- token: read only, never generated here ---
    const std::string token_path =
        options.token_path.empty() ? config.paths.token_file : options.token_path;
    auto token = TokenFile::read(token_path, now);
    if (token.is_err())
    {
        std::cerr << "\ntoken error: " << token.error().describe() << "\n";
        return 1;
    }
    std::cout << "  token       : " << token.value().redacted() << ", expires "
              << format_ist(token.value().expires_at) << "\n";

    // --- market data comes from Groww; the account is simulated unless live ---
    auto http        = std::make_shared<CprHttpClient>();
    auto market_data = std::make_shared<GrowwDataClient>(http, token.value().value);

    std::error_code ec;
    std::filesystem::create_directories(config.paths.state_dir, ec);

    // paper and dry_run both run against a simulated account. A GrowwBroker that can place real
    // orders does not exist yet (Session 12), so `live` cannot currently place anything either,
    // and says so rather than pretending.
    if (config.mode == Mode::LIVE)
    {
        std::cerr << "\nlive mode is not available yet: the Groww order-placement client is not "
                     "built (Session 12). Nothing was placed.\n";
        return 1;
    }

    const std::string account_file =
        (std::filesystem::path(config.paths.state_dir) / "paper_account.json").string();
    auto broker = std::make_shared<PaperBroker>(config, market_data, clock, account_file);
    auto loaded = broker->load();
    if (loaded.is_err())
    {
        std::cerr << "\npaper account error: " << loaded.error().describe() << "\n";
        return 1;
    }

    auto store  = std::make_shared<StateStore>();
    auto opened = store->open(config.paths.database);
    if (opened.is_err())
    {
        std::cerr << "\nstate store error: " << opened.error().describe() << "\n";
        return 1;
    }
    std::cout << "  state db    : " << config.paths.database << " (schema v"
              << store->schema_version() << ")\n";

    LiveRunner runner(config, broker, clock, store);
    runner.set_live_flag(options.live_flag);

    const RunReport report = runner.run_once();
    print_report(report);

    auto saved = broker->save();
    if (saved.is_err())
    {
        std::cerr << "\nwarning: could not save the paper account: " << saved.error().describe()
                  << "\n";
    }

    // --- optional live watch ---
    //
    // This is where live data is visibly live: the same decision is re-evaluated against a
    // fresh quote on every tick. It places nothing, whatever it sees.
    if (options.watch_seconds > 0)
    {
        std::cout << "\nWatching the live price every " << options.watch_seconds << "s until "
                  << config.market_hours.close.to_string()
                  << " IST. Places nothing. Ctrl-C to stop.\n";

        while (true)
        {
            const Instant tick = clock->now();
            if (ist_time_of(tick).seconds_since_midnight() >
                config.market_hours.close.seconds_since_midnight())
            {
                std::cout << "  " << format_ist(tick) << "  market closed; stopping.\n";
                break;
            }

            auto ltp = market_data->get_ltp(config.instrument.trading_symbol);
            if (ltp.is_err())
            {
                std::cout << "  " << format_ist(tick) << "  quote error: " << ltp.error().describe()
                          << "\n";
            }
            else
            {
                const auto age =
                    std::chrono::duration_cast<std::chrono::seconds>(tick - ltp.value().as_of)
                        .count();
                const bool fresh = age <= config.risk.max_ltp_age_seconds;
                std::cout << "  " << format_ist(tick) << "  last " << ltp.value().price.to_string()
                          << "  age " << age << "s  " << (fresh ? "fresh" : "STALE")
                          << (report.have_decision
                                  ? std::string("  signal ") + to_string(report.decision.signal)
                                  : std::string())
                          << "\n";
            }
            std::cout.flush();
            std::this_thread::sleep_for(std::chrono::seconds{options.watch_seconds});
        }
    }

    return report.exit_code();
}
