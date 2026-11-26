// A streamed run (bars arriving over time, as from a live feed) through the full engine.
//
// The properties under test: history only warms strategies up, and a streamed run is exactly
// the replay of its own recording, so a live result can always be checked afterwards.

#include <gtest/gtest.h>
#include <unistd.h>

#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "config/Config.h"
#include "core/Application.h"
#include "core/Log.h"
#include "data/BarSource.h"
#include "simdjson.h"
#include "strategy/DonchianBreakoutStrategy.h"

using namespace hft_system;

namespace
{
    struct Row
    {
        double open, high, low, close, volume;
    };

    // Same shape as the pipeline test's series: a range, a rally, a sell-off, a flat tail.
    std::vector<Row> rally_and_selloff()
    {
        std::vector<Row> rows;
        for (int i = 0; i < 40; ++i)
        {
            if (i < 10)
            {
                rows.push_back({100, 101, 99, 100, 1000});
            }
            else if (i < 20)
            {
                const double close = 100 + 2.0 * (i - 9);
                rows.push_back({close - 1, close + 1, close - 1, close, 1000});
            }
            else if (i < 30)
            {
                const double close = 120 - 3.0 * (i - 19);
                rows.push_back({close + 1, close + 1, close - 1, close, 1000});
            }
            else
            {
                rows.push_back({90, 91, 89, 90, 1000});
            }
        }
        return rows;
    }

    std::string text(double value)
    {
        std::ostringstream out;
        out << value;
        return out.str();
    }

    OhlcvBar to_bar(const Row& row,
                    int        index)
    {
        OhlcvBar bar;
        bar.start_epoch_seconds = 1790567100 + 300LL * index;
        bar.label               = "bar " + std::to_string(index);
        bar.open                = text(row.open);
        bar.high                = text(row.high);
        bar.low                 = text(row.low);
        bar.close               = text(row.close);
        bar.volume              = text(row.volume);
        return bar;
    }

    // Hands out history, then the live bars in uneven batches, as a feed that sometimes
    // falls behind would. Optionally blocks at the end until asked to stop.
    class FakeBarSource : public BarSource
    {
    public:
        FakeBarSource(std::vector<OhlcvBar>              history,
                      std::vector<std::vector<OhlcvBar>> batches,
                      bool                               block_at_end = false)
            : history_(std::move(history))
            , batches_(std::move(batches))
            , block_at_end_(block_at_end)
        {
        }

        std::vector<OhlcvBar> history() override
        {
            return history_;
        }

        std::vector<OhlcvBar> next() override
        {
            if (next_batch_ < batches_.size())
            {
                return batches_[next_batch_++];
            }
            if (block_at_end_)
            {
                std::unique_lock<std::mutex> lock(mutex_);
                stopped_cv_.wait(lock, [this] { return stopped_; });
            }
            return {};
        }

        void request_stop() override
        {
            {
                std::lock_guard<std::mutex> lock(mutex_);
                stopped_ = true;
            }
            stopped_cv_.notify_all();
        }

    private:
        std::vector<OhlcvBar>              history_;
        std::vector<std::vector<OhlcvBar>> batches_;
        std::size_t                        next_batch_ = 0;
        bool                               block_at_end_;
        std::mutex                         mutex_;
        std::condition_variable            stopped_cv_;
        bool                               stopped_ = false;
    };

    std::shared_ptr<FakeBarSource> split_source(std::size_t history_count,
                                                bool        block_at_end = false)
    {
        const auto                         rows = rally_and_selloff();
        std::vector<OhlcvBar>              history;
        std::vector<std::vector<OhlcvBar>> batches;
        const std::size_t                  batch_sizes[] = {1, 3, 1, 5, 2};
        std::size_t                        batch         = 0;
        for (std::size_t i = 0; i < rows.size(); ++i)
        {
            if (i < history_count)
            {
                history.push_back(to_bar(rows[i], static_cast<int>(i)));
                continue;
            }
            if (batches.empty() || batches.back().size() >= batch_sizes[batch % 5])
            {
                if (!batches.empty())
                {
                    ++batch;
                }
                batches.emplace_back();
            }
            batches.back().push_back(to_bar(rows[i], static_cast<int>(i)));
        }
        return std::make_shared<FakeBarSource>(history, batches, block_at_end);
    }

    Config donchian_config()
    {
        Config config;
        config.run_mode                 = RunMode::BACKTEST;
        config.initial_capital          = 1000.0;
        config.data.symbol              = "SYNTH";
        config.execution.commission_pct = 0.001;
        config.execution.slippage_pct   = 0.0005;
        config.execution.fill_timing    = FillTiming::NEXT_OPEN;
        config.risk.risk_per_trade_pct  = 0.5;
        config.risk.whole_units         = true;
        config.risk.long_only           = true;
        config.analytics.bars_per_year  = 18900.0;

        StrategyConfig strategy;
        strategy.name                     = "DONCHIAN_BREAKOUT";
        strategy.symbol                   = "SYNTH";
        strategy.params.entry_lookback    = 5;
        strategy.params.exit_lookback     = 3;
        strategy.params.atr_length        = 3;
        strategy.params.atr_stop_multiple = 2.0;
        config.strategies.push_back(strategy);
        return config;
    }
}  // namespace

class StreamingTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        Log::init();
        spdlog::set_level(spdlog::level::warn);
        const auto* info = ::testing::UnitTest::GetInstance()->current_test_info();
        dir_ = std::filesystem::temp_directory_path() /
               ("hft_streaming_" + std::string(info->name()) + "_" + std::to_string(::getpid()));
        std::filesystem::create_directories(dir_);
    }

    void TearDown() override
    {
        std::error_code ec;
        std::filesystem::remove_all(dir_, ec);
        Log::shutdown();
    }

    std::filesystem::path dir_;
};

TEST_F(StreamingTest,
       NothingIsTradedOnHistory)
{
    // History runs through the breakout on bar 10 and the rally after it; a replay of the
    // whole series as live bars would have bought there.
    auto        source = split_source(/*history_count=*/40);
    Application app(donchian_config(), source);
    app.run_backtest();

    EXPECT_TRUE(app.get_trade_log().empty());
    const auto portfolio = app.get_pnl_snapshot();
    EXPECT_EQ(portfolio.at("open_quantity"), 0.0);
    EXPECT_EQ(portfolio.at("equity"), 1000.0);
    EXPECT_EQ(portfolio.at("bars"), 0.0);
}

TEST_F(StreamingTest,
       HistoryWarmsTheStrategyUpSoTheFirstLiveBarCanTrade)
{
    // Bars 0-11 are history. Bar 12 closes at 106, above the 105 high of bars 7-11: a
    // breakout on the very first live bar, which only a warmed-up channel can see.
    auto        source = split_source(12);
    Application app(donchian_config(), source);
    app.run_backtest();

    const auto trades = app.get_trade_log();
    ASSERT_EQ(trades.size(), 1u);
    EXPECT_EQ(trades.front().entry_bar, 2);  // filled at the open of the second live bar
    EXPECT_DOUBLE_EQ(trades.front().quantity, 4.0);
}

TEST_F(StreamingTest,
       AStreamedRunIsExactlyTheReplayOfItsRecording)
{
    const auto  recording = (dir_ / "session.csv").string();
    auto        source    = split_source(12);
    Application live(donchian_config(), source, recording);
    const auto  live_report = live.run_backtest();
    const auto  live_trades = live.get_trade_log();
    ASSERT_FALSE(live_report.empty());
    ASSERT_FALSE(live_trades.empty());

    Config replay_config            = donchian_config();
    replay_config.data.file_path    = recording;
    replay_config.data.warm_up_bars = 12;
    Application replay(replay_config);
    const auto  replay_report = replay.run_backtest();
    const auto  replay_trades = replay.get_trade_log();

    EXPECT_EQ(replay_report, live_report);
    ASSERT_EQ(replay_trades.size(), live_trades.size());
    auto a = live_trades.begin();
    auto b = replay_trades.begin();
    for (; a != live_trades.end(); ++a, ++b)
    {
        EXPECT_EQ(a->entry_bar, b->entry_bar);
        EXPECT_EQ(a->exit_bar, b->exit_bar);
        EXPECT_EQ(a->entry_price, b->entry_price);
        EXPECT_EQ(a->exit_price, b->exit_price);
        EXPECT_EQ(a->pnl, b->pnl);
    }
}

TEST_F(StreamingTest,
       TheObserverSeesEveryLiveBarAfterItIsProcessed)
{
    auto                     source = split_source(12);
    std::vector<std::string> labels;
    std::vector<double>      holding;
    Application app(donchian_config(),
                    source,
                    "",
                    [&](const OhlcvBar& bar, const std::map<std::string, double>& portfolio)
                    {
                        labels.push_back(bar.label);
                        holding.push_back(portfolio.at("open_quantity"));
                    });
    app.run_backtest();

    ASSERT_EQ(labels.size(), 28u);
    EXPECT_EQ(labels.front(), "bar 12");
    EXPECT_EQ(labels.back(), "bar 39");
    // Bought at bar 13's open, so bar 13 is the first to be reported as held.
    EXPECT_EQ(holding[0], 0.0);
    EXPECT_EQ(holding[1], 4.0);
}

TEST_F(StreamingTest,
       AStopRequestEndsARunThatIsWaitingForBars)
{
    auto        source = split_source(12, /*block_at_end=*/true);
    Application app(donchian_config(), source);
    auto        finished = std::async(std::launch::async, [&] { return app.run_backtest(); });

    // All the scripted bars go through, then the source waits for more, as a live feed does
    // between bars. A stop request (what Ctrl-C sends) must end the run with a report.
    EXPECT_EQ(finished.wait_for(std::chrono::milliseconds(500)), std::future_status::timeout);
    source->request_stop();
    ASSERT_EQ(finished.wait_for(std::chrono::seconds(5)), std::future_status::ready);
    EXPECT_FALSE(finished.get().empty());
}

TEST_F(StreamingTest,
       ATradesProfitIsNetOfBothItsCosts)
{
    auto        source = split_source(12);
    Application app(donchian_config(), source);
    const auto  report = app.run_backtest();
    const auto  trades = app.get_trade_log();
    ASSERT_EQ(trades.size(), 1u);

    // One round trip and flat at the end: its P&L is exactly the change in equity.
    EXPECT_NEAR(trades.front().pnl, report.at("final_equity") - 1000.0, 1e-9);
}

namespace
{
    struct RunFileView
    {
        std::string status;
        std::size_t bars    = 0;
        std::size_t warm_up = 0;
    };

    // Polls the run file until it holds `bars` bars or time runs out. The file is replaced
    // atomically, so every read sees a whole file.
    RunFileView wait_for_bars(const std::string& path,
                              std::size_t        bars)
    {
        RunFileView view;
        for (int attempt = 0; attempt < 100 && view.bars < bars; ++attempt)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            simdjson::dom::parser  parser;
            simdjson::dom::element run;
            if (parser.load(path).get(run) != simdjson::SUCCESS)
            {
                continue;
            }
            view.status               = std::string(std::string_view(run["status"]));
            simdjson::dom::array rows = run["bars"];
            view.bars                 = rows.size();
            view.warm_up              = 0;
            for (simdjson::dom::element row : rows)
            {
                view.warm_up += int64_t(row.at(6)) == 1 ? 1 : 0;
            }
        }
        return view;
    }
}  // namespace

TEST_F(StreamingTest,
       TheHistoryIsInTheRunFileBeforeTheFirstLiveBar)
{
    const auto run_file = (dir_ / "live.json").string();
    auto source = split_source(40, /*block_at_end=*/true);  // all history; the live feed waits
    Application app(donchian_config(), source);
    app.record_run(run_file, RunHeader{"live", "SYNTH", "DONCHIAN_BREAKOUT", 5, 1000.0, {}});
    auto finished = std::async(std::launch::async, [&] { return app.run_backtest(); });

    const auto view = wait_for_bars(run_file, 40);
    EXPECT_EQ(view.status, "running");
    EXPECT_EQ(view.warm_up, 40u);

    source->request_stop();
    ASSERT_EQ(finished.wait_for(std::chrono::seconds(5)), std::future_status::ready);
}

TEST_F(StreamingTest,
       TheRunFileIsRewrittenAsTheSessionGoes)
{
    const auto  run_file = (dir_ / "live.json").string();
    auto        source   = split_source(12, /*block_at_end=*/true);
    Application app(donchian_config(), source);
    app.record_run(run_file, RunHeader{"live", "SYNTH", "DONCHIAN_BREAKOUT", 5, 1000.0, {}});
    auto finished = std::async(std::launch::async, [&] { return app.run_backtest(); });

    // Waiting for its next bar, the session's file already holds everything so far.
    const auto view = wait_for_bars(run_file, 40);
    EXPECT_EQ(view.status, "running");
    EXPECT_EQ(view.bars, 40u);
    EXPECT_EQ(view.warm_up, 12u);

    source->request_stop();
    ASSERT_EQ(finished.wait_for(std::chrono::seconds(5)), std::future_status::ready);
    finished.get();
    app.mark_run("stopped", "ended early with Ctrl-C");

    simdjson::dom::parser  parser;
    simdjson::dom::element run;
    ASSERT_EQ(parser.load(run_file).get(run), simdjson::SUCCESS);
    EXPECT_EQ(std::string_view(run["status"]), "stopped");
    EXPECT_EQ(simdjson::dom::array(run["trades"]).size(), 1u);
}

TEST(DonchianWarmUpTest,
     WarmUpBuildsTheChannelButNeverEntersAPosition)
{
    Log::init();
    DonchianBreakoutStrategy strategy("SYNTH", 5, 3, 3, 2.0, 0.0);
    for (int i = 0; i < 5; ++i)
    {
        strategy.warm_up(MarketEvent("SYNTH", 100, 101, 99, 100, 1000));
    }
    strategy.warm_up(MarketEvent("SYNTH", 101, 103, 100.5, 102, 1000));  // a breakout, in history

    EXPECT_FALSE(strategy.in_position());
    EXPECT_TRUE(strategy.atr_ready());

    // The history bar's 103 high is now part of the channel.
    EXPECT_EQ(strategy.calculate_signal(MarketEvent("SYNTH", 102, 103.5, 102, 103, 1000)), nullptr);
    auto signal = strategy.calculate_signal(MarketEvent("SYNTH", 103, 104.5, 103, 104, 1000));
    ASSERT_NE(signal, nullptr);
    EXPECT_EQ(signal->direction, OrderDirection::BUY);
    Log::shutdown();
}
