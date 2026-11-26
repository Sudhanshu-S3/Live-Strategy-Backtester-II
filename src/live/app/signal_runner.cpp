// signal_runner — the MVP slice.
//
// Fetches real daily bars (and a real quote) from the Groww Trade API, runs the daily trend
// strategy on them, and prints the decision. It is READ ONLY: it links a data client that
// can only issue GETs, and it has no access to any order-placing code at all. Running it
// cannot move money.
//
// Usage:
//   signal_runner [--config PATH] [--costs PATH] [--token PATH]
//                 [--offline CANDLES_JSON] [--quote-file QUOTE_JSON]
//                 [--export-csv PATH] [--days N] [--holding]
//
//   --offline      read a saved candle response from a file instead of calling Groww, so the
//                  whole pipeline can be exercised without a token
//   --quote-file   likewise for the quote response
//   --export-csv   write the fetched bars in the CSV format HistoricCSVDataHandler reads,
//                  so the existing backtester can be run over real market data
//   --days         calendar days of history to export (up to Groww's 1080), for a backtest;
//                  fetched separately, with exact prices, and never used for the decision
//   --holding     evaluate as though a position is currently open
//
// Exit codes: 0 on a clean decision, non-zero on any error at all (constraint 7).

#include <algorithm>
#include <chrono>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "../../../include/live/broker/CprHttpClient.h"
#include "../../../include/live/broker/GrowwDataClient.h"
#include "../../../include/live/config/LiveConfig.h"
#include "../../../include/live/core/Clock.h"
#include "../../../include/live/ops/TokenFile.h"
#include "../../../include/live/strategy/DailyTrendStrategy.h"

using namespace hft_system::live;

namespace
{
    struct Options
    {
        std::string config_path = std::string(PROJECT_SOURCE_DIR) + "/config/live.json";
        std::string costs_path  = std::string(PROJECT_SOURCE_DIR) + "/config/costs.json";
        std::string token_path;  // defaults to the config's paths.token_file
        std::string offline_candles;
        std::string offline_quote;
        std::string export_csv;
        int         history_days = 0;  // 0: just enough for the SMA
        bool        holding      = false;
    };

    // Groww's documented maximum range for daily candles.
    constexpr int kMaxDailyHistoryDays = 1080;

    void print_usage()
    {
        std::cout
            << "signal_runner — fetch real Groww data, run the daily trend strategy, print a "
               "decision.\n"
            << "This binary is read-only and cannot place an order.\n\n"
            << "  --config PATH        live config      (default config/live.json)\n"
            << "  --costs PATH         costs config     (default config/costs.json)\n"
            << "  --token PATH         token file       (default from config paths.token_file)\n"
            << "  --offline PATH       read a saved candle response instead of calling Groww\n"
            << "  --quote-file PATH    read a saved quote response instead of calling Groww\n"
            << "  --export-csv PATH    write the bars as CSV for the existing backtester\n"
            << "  --days N             calendar days of history to export, up to 1080\n"
            << "                       (default: the same window the decision uses)\n"
            << "  --holding            evaluate as though a position is already open\n"
            << "  --help\n";
    }

    // Returns false when a flag is malformed, so main can exit non-zero rather than run with
    // a half-understood command line.
    bool parse_options(int      argc,
                       char**   argv,
                       Options& options,
                       bool&    wants_help)
    {
        auto needs_value = [&](int& i, const char* flag, std::string& target)
        {
            if (i + 1 >= argc)
            {
                std::cerr << "error: " << flag << " needs a value\n";
                return false;
            }
            target = argv[++i];
            return true;
        };

        for (int i = 1; i < argc; ++i)
        {
            const std::string flag = argv[i];
            if (flag == "--help" || flag == "-h")
            {
                wants_help = true;
                return true;
            }
            else if (flag == "--config")
            {
                if (!needs_value(i, "--config", options.config_path))
                {
                    return false;
                }
            }
            else if (flag == "--costs")
            {
                if (!needs_value(i, "--costs", options.costs_path))
                {
                    return false;
                }
            }
            else if (flag == "--token")
            {
                if (!needs_value(i, "--token", options.token_path))
                {
                    return false;
                }
            }
            else if (flag == "--offline")
            {
                if (!needs_value(i, "--offline", options.offline_candles))
                {
                    return false;
                }
            }
            else if (flag == "--quote-file")
            {
                if (!needs_value(i, "--quote-file", options.offline_quote))
                {
                    return false;
                }
            }
            else if (flag == "--export-csv")
            {
                if (!needs_value(i, "--export-csv", options.export_csv))
                {
                    return false;
                }
            }
            else if (flag == "--days")
            {
                std::string text;
                if (!needs_value(i, "--days", text))
                {
                    return false;
                }
                try
                {
                    options.history_days = std::stoi(text);
                }
                catch (...)
                {
                    std::cerr << "error: --days needs a number\n";
                    return false;
                }
                if (options.history_days < 1 || options.history_days > kMaxDailyHistoryDays)
                {
                    std::cerr << "error: --days must be between 1 and " << kMaxDailyHistoryDays
                              << "\n";
                    return false;
                }
            }
            else if (flag == "--holding")
            {
                options.holding = true;
            }
            else
            {
                std::cerr << "error: unknown option '" << flag << "'\n";
                return false;
            }
        }
        return true;
    }

    Result<std::string> read_whole_file(const std::string& path)
    {
        std::ifstream file(path, std::ios::binary);
        if (!file)
        {
            return Result<std::string>::fail(ErrorCode::INTERNAL, "could not open '" + path + "'");
        }
        std::ostringstream buffer;
        buffer << file.rdbuf();
        return Result<std::string>::ok(buffer.str());
    }

    // Writes the bars in the column layout HistoricCSVDataHandler expects
    // (timestamp,open,high,low,close,volume), so the existing backtester can be pointed at
    // real market data with no change to the engine.
    //
    // Prices are written exactly as Groww sent them, as decimal text, so the CSV is a faithful
    // record even though the engine will read them back as doubles. That includes adjusted
    // history finer than a paisa, which is why this takes DecimalBar rather than Bar.
    Status export_csv(const std::string&             path,
                      const std::vector<DecimalBar>& bars)
    {
        std::ofstream file(path, std::ios::trunc);
        if (!file)
        {
            return fail_status(ErrorCode::INTERNAL, "could not open '" + path + "' for writing");
        }
        file << "timestamp,open,high,low,close,volume\n";
        for (const DecimalBar& bar : bars)
        {
            const Instant midnight = instant_of_ist(bar.date, IstTimeOfDay{0, 0, 0});
            const auto    epoch =
                std::chrono::duration_cast<std::chrono::seconds>(midnight.time_since_epoch())
                    .count();
            file << epoch << ',' << bar.open << ',' << bar.high << ',' << bar.low << ','
                 << bar.close << ',' << bar.volume << '\n';
        }
        if (!file)
        {
            return fail_status(ErrorCode::INTERNAL, "failed while writing '" + path + "'");
        }
        return ok_status();
    }

    void print_heading(const std::string& text)
    {
        std::cout << "\n" << text << "\n" << std::string(text.size(), '-') << "\n";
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

    SystemClock   clock;
    const Instant now = clock.now();

    // --- config ---------------------------------------------------------------

    auto config_result = LiveConfigParser::parse_files(options.config_path, options.costs_path);
    if (config_result.is_err())
    {
        std::cerr << "config error: " << config_result.error().describe() << "\n";
        return 1;
    }
    const LiveConfig  config = config_result.value();
    const std::string symbol = config.instrument.trading_symbol;

    const bool offline = !options.offline_candles.empty();

    print_heading("Run");
    std::cout << "  time        : " << format_ist(now) << "\n"
              << "  mode        : " << to_string(config.mode) << "\n"
              << "  symbol      : " << symbol << " (NSE / CASH / CNC)\n"
              << "  source      : " << (offline ? "offline fixture" : "Groww Trade API (read-only)")
              << "\n";

    // --- token ----------------------------------------------------------------

    std::string access_token;
    if (!offline)
    {
        const std::string token_path =
            options.token_path.empty() ? config.paths.token_file : options.token_path;
        auto token = TokenFile::read(token_path, now);
        if (token.is_err())
        {
            // Constraint 6: a missing or expired token means place nothing, say so, exit.
            std::cerr << "\ntoken error: " << token.error().describe() << "\n";
            return 1;
        }
        access_token = token.value().value;
        std::cout << "  token       : " << token.value().redacted() << ", expires "
                  << format_ist(token.value().expires_at) << "\n";
    }

    // --- data -----------------------------------------------------------------

    // Enough history for the SMA plus a generous allowance for weekends and exchange
    // holidays, so that a 50-day SMA still has 50 *trading* days behind it.
    const int     calendar_days_needed = config.strategy.sma_length * 2 + 30;
    const IstDate today                = ist_date_of(now);
    const Instant from_instant         = instant_of_ist(today, IstTimeOfDay{0, 0, 0}) -
                                         std::chrono::hours{24 * calendar_days_needed};
    const IstDate from                 = ist_date_of(from_instant);

    auto            http = std::make_shared<CprHttpClient>();
    GrowwDataClient client(
        http, access_token, config.execution.poll_interval_seconds > 0 ? 10 : 10);

    Result<std::vector<Bar>> bars_result =
        Result<std::vector<Bar>>::fail(ErrorCode::INTERNAL, "bars were never fetched");

    std::string offline_body;
    if (offline)
    {
        auto body = read_whole_file(options.offline_candles);
        if (body.is_err())
        {
            std::cerr << "\ndata error: " << body.error().describe() << "\n";
            return 1;
        }
        offline_body = body.value();
        bars_result  = GrowwDataClient::parse_candles(offline_body);
    }
    else
    {
        std::cout << "  requesting  : daily bars " << from.to_string() << " to "
                  << today.to_string() << "\n";
        bars_result = client.get_daily_bars(symbol, from, today);
    }

    if (bars_result.is_err())
    {
        std::cerr << "\ndata error: " << bars_result.error().describe() << "\n";
        return 1;
    }
    std::vector<Bar> bars = bars_result.value();

    // Today's session is very likely still open, so its bar is not complete. Dropping it is
    // what keeps the strategy free of look-ahead: it must only ever see finished sessions.
    int dropped_today = 0;
    while (!bars.empty() && !(bars.back().date < today))
    {
        bars.pop_back();
        ++dropped_today;
    }

    print_heading("Data");
    std::cout << "  bars        : " << bars.size() << " completed daily bars\n";
    if (dropped_today > 0)
    {
        std::cout << "  dropped     : " << dropped_today
                  << " bar(s) dated today or later, as today's session is not a completed bar\n";
    }
    if (!bars.empty())
    {
        std::cout << "  range       : " << bars.front().date.to_string() << " to "
                  << bars.back().date.to_string() << "\n"
                  << "  last close  : " << bars.back().close.to_string() << " on "
                  << bars.back().date.to_string() << "\n";
    }

    // --- export for the backtester ----------------------------------------------
    //
    // A separate request from the one the decision above used, for as much history as --days
    // asks, with prices kept as exact text. The decision path stays strict: nothing here
    // feeds it.
    if (!options.export_csv.empty())
    {
        const int export_days =
            std::min(kMaxDailyHistoryDays, std::max(options.history_days, calendar_days_needed));
        const IstDate export_from = ist_date_of(instant_of_ist(today, IstTimeOfDay{0, 0, 0}) -
                                                std::chrono::hours{24 * export_days});

        Result<std::vector<DecimalBar>> history =
            Result<std::vector<DecimalBar>>::fail(ErrorCode::INTERNAL, "history was never fetched");
        if (offline)
        {
            history = GrowwDataClient::parse_candles_exact(offline_body);
        }
        else
        {
            std::cout << "  requesting  : daily bars " << export_from.to_string() << " to "
                      << today.to_string() << " for export\n";
            history = client.get_daily_bars_exact(symbol, export_from, today);
        }
        if (history.is_err())
        {
            std::cerr << "\nexport error: " << history.error().describe() << "\n";
            return 1;
        }

        // Only completed sessions, for the same reason as above.
        std::vector<DecimalBar> export_bars = history.value();
        while (!export_bars.empty() && !(export_bars.back().date < today))
        {
            export_bars.pop_back();
        }

        auto exported = export_csv(options.export_csv, export_bars);
        if (exported.is_err())
        {
            std::cerr << "\nexport error: " << exported.error().describe() << "\n";
            return 1;
        }
        std::cout << "  exported    : " << export_bars.size() << " completed bars";
        if (!export_bars.empty())
        {
            std::cout << " (" << export_bars.front().date.to_string() << " to "
                      << export_bars.back().date.to_string() << ")";
        }
        std::cout << " to " << options.export_csv
                  << "\n                (backtest it: ./build/bin/hft_system --data "
                  << options.export_csv << " --symbol " << symbol << ")\n";
    }

    // --- live price (optional, informational for the MVP) ----------------------

    if (!options.offline_quote.empty() || !offline)
    {
        Result<Ltp> ltp = Result<Ltp>::fail(ErrorCode::INTERNAL, "quote never fetched");
        if (!options.offline_quote.empty())
        {
            auto body = read_whole_file(options.offline_quote);
            if (body.is_err())
            {
                std::cerr << "\nquote error: " << body.error().describe() << "\n";
                return 1;
            }
            ltp = GrowwDataClient::parse_quote(body.value(), symbol);
        }
        else
        {
            ltp = client.get_ltp(symbol);
        }

        if (ltp.is_err())
        {
            // A missing quote does not invalidate the signal, which is computed from
            // completed bars only. It is reported and it fails the run, because constraint 7
            // says an unexplained API failure is not something to shrug at.
            std::cerr << "\nquote error: " << ltp.error().describe() << "\n";
            return 1;
        }

        const auto age =
            std::chrono::duration_cast<std::chrono::seconds>(now - ltp.value().as_of).count();
        print_heading("Live price");
        std::cout << "  last price  : " << ltp.value().price.to_string() << "\n"
                  << "  as of       : " << format_ist(ltp.value().as_of) << "\n"
                  << "  age         : " << age << "s (limit " << config.risk.max_ltp_age_seconds
                  << "s)\n";
        if (age > config.risk.max_ltp_age_seconds)
        {
            std::cout << "  NOTE        : this price is stale by the configured limit. A live run "
                         "would refuse to trade on it.\n";
        }
    }

    // --- strategy -------------------------------------------------------------

    DailyTrendStrategy strategy(config.strategy.sma_length);
    auto               decision = strategy.evaluate(bars, options.holding);
    if (decision.is_err())
    {
        std::cerr << "\nstrategy error: " << decision.error().describe() << "\n";
        return 1;
    }

    print_heading("Decision");
    std::cout << "  position    : " << (options.holding ? "holding" : "flat") << "\n"
              << "  as of bar   : " << decision.value().as_of.to_string() << "\n"
              << "  prev close  : " << decision.value().previous_close.to_string() << "\n"
              << "  SMA(" << decision.value().sma_length
              << ")     : " << decision.value().sma.to_string() << "\n"
              << "  signal      : " << to_string(decision.value().signal) << "\n"
              << "  action      : "
              << (requires_order(decision.value().signal)
                      ? std::string("would place a ") +
                            to_string(decision.value().order_side()) +
                            " limit order"
                      : std::string("no order"))
              << "\n"
              << "  reason      : " << decision.value().reason << "\n";

    std::cout << "\nNo order was placed. This binary is read-only by construction.\n";
    return 0;
}
