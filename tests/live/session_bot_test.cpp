#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "analytics/RunFile.h"
#include "core/Log.h"
#include "gtest/gtest.h"
#include "live/broker/PaperBroker.h"
#include "live/session/PriceBoard.h"
#include "live/session/SessionBot.h"
#include "simdjson.h"
#include "strategy/SignalEngine.h"
#include "support/FakeMarketData.h"

using namespace hft_system::live;

namespace
{
    constexpr const char* kSymbol   = "TESTCO";
    constexpr long long   kFirstBar = 1790567100;  // 2026-09-28 09:15 IST

    // Charges off, so the arithmetic in most tests is just price x quantity.
    LiveConfig base_config()
    {
        LiveConfig c;
        c.mode                           = Mode::PAPER;
        c.instrument.trading_symbol      = kSymbol;
        c.instrument.tick_size           = Paise(1);
        c.risk.capital_cap               = Paise(100'000);
        c.risk.drawdown_floor            = Paise(80'000);
        c.risk.max_order_notional        = Paise(100'000);
        c.risk.price_band                = Rate::parse_percent("1").value();
        c.risk.max_ltp_age_seconds       = 60;
        c.paper.slippage                 = Rate::zero();
        c.paper.starting_cash            = Paise(100'000);  // ₹1000.00
        c.costs.brokerage_delivery       = Rate::zero();
        c.costs.stt_rate                 = Rate::zero();
        c.costs.exchange_txn_rate        = Rate::zero();
        c.costs.sebi_fee_rate            = Rate::zero();
        c.costs.stamp_duty_rate          = Rate::zero();
        c.costs.gst_rate                 = Rate::zero();
        c.costs.dp_charge_per_sell_scrip = Paise::zero();
        return c;
    }

    struct Row
    {
        int open, high, low, close;
    };

    // The rally and sell-off the engine tests use: a range, a breakout on bar 10, a rally,
    // an exit on bar 21 (close 114 under a 116 three-bar low), then flat.
    std::vector<Row> rally_and_selloff()
    {
        std::vector<Row> rows;
        for (int i = 0; i < 40; ++i)
        {
            if (i < 10)
            {
                rows.push_back({100, 101, 99, 100});
            }
            else if (i < 20)
            {
                const int close = 100 + 2 * (i - 9);
                rows.push_back({close - 1, close + 1, close - 1, close});
            }
            else if (i < 30)
            {
                const int close = 120 - 3 * (i - 19);
                rows.push_back({close + 1, close + 1, close - 1, close});
            }
            else
            {
                rows.push_back({90, 91, 89, 90});
            }
        }
        return rows;
    }

    hft_system::OhlcvBar bar(int        index,
                             const Row& row)
    {
        hft_system::OhlcvBar b;
        b.start_epoch_seconds = kFirstBar + 300LL * index;
        b.label               = "bar " + std::to_string(index);
        b.open                = std::to_string(row.open);
        b.high                = std::to_string(row.high);
        b.low                 = std::to_string(row.low);
        b.close               = std::to_string(row.close);
        b.volume              = "1000";
        return b;
    }

    Instant settled(int index)
    {
        return Instant{std::chrono::seconds{kFirstBar + 300LL * index + 300 + 10}};
    }

    struct Rig
    {
        std::filesystem::path       dir;
        LiveConfig                  config;
        std::shared_ptr<FixedClock> clock =
            std::make_shared<FixedClock>(Instant{std::chrono::seconds{kFirstBar}});
        std::shared_ptr<PriceBoard>                board = std::make_shared<PriceBoard>();
        std::shared_ptr<PaperBroker>               broker;
        std::shared_ptr<hft_system::RunFileWriter> run_file;
        std::unique_ptr<SessionBot>                bot;
        std::vector<BarReport>                     reports;

        // `market` null: the broker fills against the bot's own price board.
        explicit Rig(const std::string&                 name,
                     LiveConfig                         c      = base_config(),
                     std::shared_ptr<IMarketDataSource> market = nullptr)
            : dir(std::filesystem::temp_directory_path() /
                  ("session_bot_" + name + "_" + std::to_string(::getpid())))
            , config(std::move(c))
        {
            hft_system::Log::init();
            spdlog::set_level(spdlog::level::warn);
            std::filesystem::create_directories(dir);
            broker = std::make_shared<PaperBroker>(config, market ? market : board, clock, "");
            broker->set_allow_same_day_sell(true);
            run_file = std::make_shared<hft_system::RunFileWriter>(
                (dir / "run.json").string(),
                hft_system::RunHeader{"live", kSymbol, "DONCHIAN_BREAKOUT", 5, 1000.0, {}});

            hft_system::StrategyConfig strategy;
            strategy.name                     = "DONCHIAN_BREAKOUT";
            strategy.symbol                   = kSymbol;
            strategy.params.entry_lookback    = 5;
            strategy.params.exit_lookback     = 3;
            strategy.params.atr_length        = 3;
            strategy.params.atr_stop_multiple = 2.0;
            auto engine                       = std::make_shared<hft_system::SignalEngine>(
                std::vector<hft_system::StrategyConfig>{strategy});

            SessionBot::Settings settings;
            settings.trading_symbol     = kSymbol;
            settings.interval_minutes   = 5;
            settings.limit_band         = Rate::parse_percent("0.5").value();
            settings.order_timeout_bars = 2;
            settings.kill_file          = (dir / "KILL").string();
            settings.bars_per_year      = 18900;
            bot                         = std::make_unique<SessionBot>(
                config, settings, broker, engine, clock, run_file, market ? nullptr : board);
        }

        ~Rig()
        {
            std::error_code ec;
            std::filesystem::remove_all(dir, ec);
            hft_system::Log::shutdown();
        }

        // Bars [0, history) warm up; the rest are traded, each acted on when it settles.
        void run(int history,
                 int last = 40)
        {
            const auto rows = rally_and_selloff();
            for (int i = 0; i < history; ++i)
            {
                bot->warm_up(bar(i, rows[i]));
            }
            for (int i = history; i < last; ++i)
            {
                clock->set(settled(i));
                reports.push_back(bot->on_bar(bar(i, rows[i])));
            }
        }

        std::string actions_at(int index,
                               int history) const
        {
            std::string all;
            for (const auto& action : reports[index - history].actions)
            {
                all += action + " | ";
            }
            return all;
        }
    };

    std::string read(const std::filesystem::path& path)
    {
        std::ifstream      file(path);
        std::ostringstream text;
        text << file.rdbuf();
        return text.str();
    }
}  // namespace

TEST(SessionBotTest,
     ASignalBecomesAnOrderThatFillsAndClosesAsATrade)
{
    Rig rig("trade");
    rig.run(/*history=*/10);

    // Bar 10 closes at 102, breaking the 101 high: BUY. Limit 102 + 0.5 % = 102.51; the most
    // whole shares 1000.00 buys at that limit is 9; filled at the last price, 102.
    const std::string buy = rig.actions_at(10, 10);
    EXPECT_NE(buy.find("BUY signal"), std::string::npos) << buy;
    EXPECT_NE(buy.find("order: buy 9 at limit 102.51"), std::string::npos) << buy;
    EXPECT_NE(buy.find("bought 9 at 102.00"), std::string::npos) << buy;
    EXPECT_EQ(rig.reports[0].holding, 9);
    EXPECT_EQ(rig.reports[0].cash, Paise(100'000 - 9 * 10'200));

    // Bar 21 closes at 114, under the 116 three-bar low: SELL all 9 at 114.
    const std::string sell = rig.actions_at(21, 10);
    EXPECT_NE(sell.find("SELL signal"), std::string::npos) << sell;
    EXPECT_NE(sell.find("sold 9 at 114.00"), std::string::npos) << sell;
    EXPECT_NE(sell.find("trade closed: P&L 108.00"), std::string::npos) << sell;
    EXPECT_EQ(rig.reports[11].holding, 0);

    const auto metrics = rig.bot->finish("finished", "");
    EXPECT_DOUBLE_EQ(metrics.at("final_equity"), 1108.0);
    EXPECT_EQ(metrics.at("total_trades"), 1.0);
    EXPECT_EQ(rig.bot->closed_trades(), 1u);
}

TEST(SessionBotTest,
     TheRunFileShowsEachStepOnTheBarItHappened)
{
    Rig rig("run_file");
    rig.run(10);
    rig.bot->finish("finished", "");

    simdjson::dom::parser  parser;
    simdjson::dom::element run;
    ASSERT_EQ(parser.load((rig.dir / "run.json").string()).get(run), simdjson::SUCCESS)
        << read(rig.dir / "run.json");
    EXPECT_EQ(std::string_view(run["status"]), "finished");
    simdjson::dom::array bars = run["bars"];
    ASSERT_EQ(bars.size(), 40u);
    EXPECT_EQ(int64_t(bars.at(9).at(6)), 1);           // history
    EXPECT_EQ(int64_t(bars.at(10).at(6)), 0);          // session
    EXPECT_DOUBLE_EQ(double(bars.at(10).at(9)), 9.0);  // holding after bar 10

    std::vector<std::pair<int64_t, std::string>> events;
    for (simdjson::dom::element event : simdjson::dom::array(run["events"]))
    {
        events.emplace_back(int64_t(event["bar"]), std::string(std::string_view(event["type"])));
    }
    const std::vector<std::pair<int64_t, std::string>> expected = {
        {10, "signal"},
        {10,  "order"},
        {10,   "fill"},
        {21, "signal"},
        {21,  "order"},
        {21,   "fill"}
    };
    EXPECT_EQ(events, expected);

    simdjson::dom::array trades = run["trades"];
    ASSERT_EQ(trades.size(), 1u);
    EXPECT_EQ(int64_t(trades.at(0)["entry_bar"]), 10);
    EXPECT_EQ(int64_t(trades.at(0)["exit_bar"]), 21);
    EXPECT_DOUBLE_EQ(double(trades.at(0)["pnl"]), 108.0);
}

TEST(SessionBotTest,
     NothingIsTradedOnHistory)
{
    Rig rig("history");
    rig.run(/*history=*/40);  // the breakout and the whole rally are history
    const auto metrics = rig.bot->finish("finished", "");
    EXPECT_EQ(rig.bot->closed_trades(), 0u);
    EXPECT_EQ(rig.broker->cash(), Paise(100'000));
    EXPECT_TRUE(metrics.empty());  // no session bars, nothing to score
}

TEST(SessionBotTest,
     TheKillSwitchStopsNewOrders)
{
    Rig rig("kill");
    std::ofstream(rig.dir / "KILL").put('\n');
    rig.run(10, 12);

    const std::string actions = rig.actions_at(10, 10);
    EXPECT_NE(actions.find("BUY signal"), std::string::npos);
    EXPECT_NE(actions.find("not taken: KillSwitch"), std::string::npos) << actions;
    EXPECT_EQ(actions.find("order:"), std::string::npos) << actions;
    EXPECT_EQ(rig.broker->cash(), Paise(100'000));
}

TEST(SessionBotTest,
     AnOrderThatDoesNotFillIsCancelledAfterTheTimeout)
{
    // The live price sits above the buy limit (but inside the 1 % sanity band), so the
    // order rests unfilled, as a real one would.
    auto       market = std::make_shared<hft_system::live::testing::FakeMarketData>();
    Rig        rig("timeout", base_config(), market);
    const auto rows = rally_and_selloff();
    for (int i = 0; i < 10; ++i)
    {
        rig.bot->warm_up(bar(i, rows[i]));
    }
    for (int i = 10; i < 13; ++i)
    {
        rig.clock->set(settled(i));
        market->set_ltp(kSymbol, Paise(10'292), rig.clock->now());  // limit is 102.51
        rig.reports.push_back(rig.bot->on_bar(bar(i, rows[i])));
    }

    EXPECT_NE(rig.actions_at(10, 10).find("order: buy"), std::string::npos)
        << rig.actions_at(10, 10);
    EXPECT_EQ(rig.actions_at(10, 10).find("bought"), std::string::npos);
    EXPECT_EQ(rig.actions_at(11, 10).find("cancelled"), std::string::npos);
    EXPECT_NE(rig.actions_at(12, 10).find("cancelled: not filled within 2 bars"), std::string::npos)
        << rig.actions_at(12, 10);
    EXPECT_EQ(rig.broker->cash(), Paise(100'000));
    EXPECT_EQ(rig.reports.back().holding, 0);
}

TEST(SessionBotTest,
     EveryFeeCountsInTheSizeAndTheProfit)
{
    LiveConfig config                     = base_config();
    config.costs.brokerage_delivery       = Rate::parse_percent("0.1").value();
    config.costs.brokerage_max_per_order  = Paise(2'000);
    config.costs.stt_rate                 = Rate::parse_percent("0.1").value();
    config.costs.stamp_duty_rate          = Rate::parse_percent("0.015").value();
    config.costs.gst_rate                 = Rate::parse_percent("18").value();
    config.costs.dp_charge_per_sell_scrip = Paise(1'350);
    Rig rig("fees", config);
    rig.run(10);
    rig.bot->finish("finished", "");

    // Fees push the buy down to 9 shares only if they fit: the whole debit stays within 1000.
    EXPECT_GE(rig.reports[0].cash, Paise(0));
    EXPECT_EQ(rig.reports[0].holding, 9);

    // A round trip's P&L is exactly what it did to the cash: every fee, including the
    // flat 13.50 on the sell, is in it.
    const Paise       pnl  = rig.broker->cash() - Paise(100'000);
    const std::string sell = rig.actions_at(21, 10);
    EXPECT_NE(sell.find("trade closed: P&L " + pnl.to_string()), std::string::npos) << sell;
    EXPECT_LT(pnl,
              Paise(108 * 100 - 1'350));  // below the fee-free 108.00 by at least the DP charge
}
