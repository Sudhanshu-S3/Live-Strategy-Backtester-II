// End-to-end checks on how a backtest runs, from CSV replay to the final report.
//
// The property under test throughout: a backtest is a function of its data and its config
// alone. Thread timing, random numbers and the order in which components happen to wake up
// must not be able to change a single number in the report.

#include <gtest/gtest.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

#include "analytics/MLModelManager.h"
#include "config/Config.h"
#include "core/Application.h"
#include "core/EventBus.h"
#include "core/Log.h"
#include "core/PortfolioManager.h"
#include "data/HistoricCSVDataHandler.h"
#include "events/Event.h"
#include "execution/ExecutionHandler.h"
#include "risk/RiskManager.h"
#include "simdjson.h"

using namespace hft_system;

namespace
{
    struct Row
    {
        double open, high, low, close, volume;
    };

    // A quiet range, a clean rally, a sell-off, then a flat tail. With entry 5 / exit 3 the
    // Donchian strategy buys on the first rally bar (close 102 over a 101 high) and sells on
    // the second sell-off bar (close 114 under a 116 three-bar low). Nothing else trades.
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

    void write_csv(const std::filesystem::path& path,
                   const std::vector<Row>&      rows)
    {
        std::ofstream file(path, std::ios::trunc);
        file << "timestamp,open,high,low,close,volume\n";
        long long timestamp = 1700000000;
        for (const Row& row : rows)
        {
            file << timestamp << ',' << row.open << ',' << row.high << ',' << row.low << ','
                 << row.close << ',' << row.volume << '\n';
            timestamp += 86400;
        }
    }

    Config donchian_config(const std::string& data_path)
    {
        Config config;
        config.run_mode                    = RunMode::BACKTEST;
        config.initial_capital             = 1000.0;
        config.data.symbol                 = "SYNTH";
        config.data.file_path              = data_path;
        config.execution.commission_pct    = 0.001;
        config.execution.slippage_pct      = 0.0005;
        config.execution.fill_timing       = FillTiming::NEXT_OPEN;
        config.risk.risk_per_trade_pct     = 0.5;
        config.risk.whole_units            = true;
        config.risk.long_only              = true;
        config.risk.use_dynamic_sizing     = true;
        // A model path is set on purpose: it used to switch on random order sizing.
        config.machine_learning.model_path = "models/confidence_model.placeholder";
        config.analytics.bars_per_year     = 252.0;

        StrategyConfig strategy;
        strategy.name                     = "DONCHIAN_BREAKOUT";
        strategy.symbol                   = "SYNTH";
        strategy.params.entry_lookback    = 5;
        strategy.params.exit_lookback     = 3;
        strategy.params.atr_length        = 3;
        strategy.params.atr_stop_multiple = 2.0;
        strategy.params.volume_multiple   = 0.0;
        config.strategies.push_back(strategy);
        return config;
    }
}  // namespace

class BacktestPipelineTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        Log::init();
        spdlog::set_level(spdlog::level::warn);
        const auto* info = ::testing::UnitTest::GetInstance()->current_test_info();
        dir_ = std::filesystem::temp_directory_path() /
               ("hft_pipeline_" + std::string(info->name()) + "_" + std::to_string(::getpid()));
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

TEST_F(BacktestPipelineTest,
       CsvReplayCarriesTheWholeBar)
{
    const auto path = dir_ / "bars.csv";
    {
        std::ofstream file(path);
        file << "timestamp,open,high,low,close,volume\n"
             << "1,10.5,12.25,9.75,11,4200\n"
             << "2,11,13,10,12.5,3100\n";
    }

    auto               bus = std::make_shared<EventBus>();
    std::mutex         mutex;
    std::vector<Row>   seen;
    std::promise<void> done;
    bus->subscribe(EventType::MARKET,
                   [&](const Event& event)
                   {
                       const auto&                 bar = static_cast<const MarketEvent&>(event);
                       std::lock_guard<std::mutex> lock(mutex);
                       seen.push_back({bar.open, bar.high, bar.low, bar.close, bar.volume});
                   });
    bus->subscribe(EventType::SYSTEM, [&](const Event&) { done.set_value(); });

    HistoricCSVDataHandler handler(bus, "TEST", path.string());
    bus->start();
    handler.start();
    ASSERT_EQ(done.get_future().wait_for(std::chrono::seconds(5)), std::future_status::ready);
    handler.stop();
    bus->stop();

    ASSERT_EQ(seen.size(), 2u);
    EXPECT_DOUBLE_EQ(seen[0].open, 10.5);
    EXPECT_DOUBLE_EQ(seen[0].high, 12.25);
    EXPECT_DOUBLE_EQ(seen[0].low, 9.75);
    EXPECT_DOUBLE_EQ(seen[0].close, 11.0);
    EXPECT_DOUBLE_EQ(seen[0].volume, 4200.0);
    EXPECT_DOUBLE_EQ(seen[1].high, 13.0);
}

TEST_F(BacktestPipelineTest,
       WaitUntilIdleCoversEventsPublishedBySubscribers)
{
    auto             bus = std::make_shared<EventBus>();
    std::atomic<int> fills{0};

    // SIGNAL -> ORDER -> FILL, with a delay in the middle to give a race room to show.
    bus->subscribe(
        EventType::SIGNAL,
        [&](const Event&)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            bus->publish(std::make_shared<OrderEvent>("X", OrderDirection::BUY, 1.0, 10.0));
        });
    bus->subscribe(
        EventType::ORDER,
        [&](const Event&)
        { bus->publish(std::make_shared<FillEvent>("X", OrderDirection::BUY, 1.0, 10.0, 0.0)); });
    bus->subscribe(EventType::FILL, [&](const Event&) { ++fills; });

    bus->start();
    bus->publish(std::make_shared<SignalEvent>("X", OrderDirection::BUY));
    bus->wait_until_idle();
    EXPECT_EQ(fills.load(), 1);
    bus->stop();
}

TEST_F(BacktestPipelineTest,
       WaitUntilIdleReturnsWhenTheBusIsNotRunning)
{
    EventBus bus;
    bus.publish(std::make_shared<SignalEvent>("X", OrderDirection::BUY));
    bus.wait_until_idle();  // would block forever if it waited on a dispatcher that never started
    SUCCEED();
}

TEST_F(BacktestPipelineTest,
       NextOpenOrdersFillAtTheFollowingBarsOpen)
{
    auto            bus = std::make_shared<EventBus>();
    ExecutionConfig config;
    config.fill_timing    = FillTiming::NEXT_OPEN;
    config.slippage_pct   = 0.001;
    config.commission_pct = 0.002;
    ExecutionHandler execution(bus, "ExecutionHandler", config);

    std::vector<std::pair<double, double>> fills;  // price, commission
    bus->subscribe(EventType::FILL,
                   [&](const Event& event)
                   {
                       const auto& fill = static_cast<const FillEvent&>(event);
                       fills.emplace_back(fill.fill_price, fill.commission);
                   });

    bus->start();
    bus->publish(std::make_shared<OrderEvent>("SYNTH", OrderDirection::BUY, 3.0, 100.0));
    bus->wait_until_idle();
    EXPECT_TRUE(fills.empty()) << "filled at the signal price instead of waiting for the next bar";

    bus->publish(std::make_shared<MarketEvent>("OTHER", 50, 51, 49, 50, 10));
    bus->wait_until_idle();
    EXPECT_TRUE(fills.empty()) << "filled on another symbol's bar";

    bus->publish(std::make_shared<MarketEvent>("SYNTH", 105, 106, 104, 105.5, 10));
    bus->wait_until_idle();
    ASSERT_EQ(fills.size(), 1u);
    EXPECT_DOUBLE_EQ(fills[0].first, 105.0 * 1.001);
    EXPECT_DOUBLE_EQ(fills[0].second, 105.0 * 1.001 * 3.0 * 0.002);

    bus->publish(std::make_shared<MarketEvent>("SYNTH", 107, 108, 106, 107, 10));
    bus->wait_until_idle();
    EXPECT_EQ(fills.size(), 1u) << "an order filled twice";

    bus->publish(std::make_shared<OrderEvent>("SYNTH", OrderDirection::SELL, 3.0, 107.0));
    bus->publish(std::make_shared<MarketEvent>("SYNTH", 110, 111, 109, 110, 10));
    bus->wait_until_idle();
    ASSERT_EQ(fills.size(), 2u);
    EXPECT_DOUBLE_EQ(fills[1].first, 110.0 * 0.999);
    bus->stop();
}

class RiskSizingTest : public BacktestPipelineTest
{
protected:
    std::vector<std::pair<OrderDirection,
                          double>>
    run(const RiskConfig&                   risk,
        double                              price,
        std::vector<std::shared_ptr<Event>> before_signal,
        OrderDirection                      signal)
    {
        auto   bus = std::make_shared<EventBus>();
        Config config;
        config.initial_capital = 1000.0;
        config.risk            = risk;
        auto        ml = std::make_shared<MLModelManager>(bus, "MLModelManager", MLConfig{});
        RiskManager risk_manager(bus, "RiskManager", config, ml);

        std::vector<std::pair<OrderDirection, double>> orders;
        bus->subscribe(EventType::ORDER,
                       [&](const Event& event)
                       {
                           const auto& order = static_cast<const OrderEvent&>(event);
                           orders.emplace_back(order.direction, order.quantity);
                       });

        bus->start();
        bus->publish(std::make_shared<MarketEvent>("SYNTH", price, price, price, price, 10));
        for (auto& event : before_signal)
        {
            bus->publish(event);
        }
        bus->publish(std::make_shared<SignalEvent>("SYNTH", signal));
        bus->wait_until_idle();
        bus->stop();
        return orders;
    }
};

TEST_F(RiskSizingTest,
       AnOppositeSignalClosesExactlyTheHeldQuantity)
{
    RiskConfig risk;
    risk.risk_per_trade_pct = 0.5;
    const auto orders =
        run(risk,
            80.0,
            {std::make_shared<FillEvent>("SYNTH", OrderDirection::BUY, 7.0, 100.0, 0.0)},
            OrderDirection::SELL);

    // Sized afresh this would be 1000 x 0.5 / 80 = 6.25 units, leaving 0.75 behind.
    ASSERT_EQ(orders.size(), 1u);
    EXPECT_EQ(orders[0].first, OrderDirection::SELL);
    EXPECT_DOUBLE_EQ(orders[0].second, 7.0);
}

TEST_F(RiskSizingTest,
       LongOnlyRefusesToOpenAShort)
{
    RiskConfig risk;
    risk.long_only = true;
    EXPECT_TRUE(run(risk, 100.0, {}, OrderDirection::SELL).empty());

    risk.long_only = false;
    EXPECT_EQ(run(risk, 100.0, {}, OrderDirection::SELL).size(), 1u);
}

TEST_F(RiskSizingTest,
       WholeUnitsRoundDownAndRefuseLessThanOne)
{
    RiskConfig risk;
    risk.risk_per_trade_pct = 0.5;
    risk.whole_units        = true;

    const auto orders = run(risk, 102.0, {}, OrderDirection::BUY);
    ASSERT_EQ(orders.size(), 1u);
    EXPECT_DOUBLE_EQ(orders[0].second, 4.0);                         // 500 / 102 = 4.9

    EXPECT_TRUE(run(risk, 600.0, {}, OrderDirection::BUY).empty());  // 500 buys no whole share
}

TEST_F(BacktestPipelineTest,
       EquityIsMarkedToMarketOnEveryBar)
{
    auto                                   bus = std::make_shared<EventBus>();
    PortfolioManager                       portfolio(bus, "PortfolioManager", 1000.0);
    std::vector<std::pair<double, double>> updates;  // equity, cash
    bus->subscribe(EventType::PORTFOLIO_UPDATE,
                   [&](const Event& event)
                   {
                       const auto& update = static_cast<const PortfolioUpdateEvent&>(event);
                       updates.emplace_back(update.total_equity, update.cash);
                   });

    bus->start();
    bus->publish(std::make_shared<FillEvent>("SYNTH", OrderDirection::BUY, 5.0, 100.0, 1.0));
    bus->publish(std::make_shared<MarketEvent>("SYNTH", 108, 111, 107, 110, 10));
    bus->wait_until_idle();
    ASSERT_FALSE(updates.empty());
    EXPECT_DOUBLE_EQ(updates.back().second, 499.0);           // 1000 - 5 x 100 - 1
    EXPECT_DOUBLE_EQ(updates.back().first, 499.0 + 5 * 110);  // an open gain counts

    bus->publish(std::make_shared<MarketEvent>("SYNTH", 95, 96, 89, 90, 10));
    bus->wait_until_idle();
    EXPECT_DOUBLE_EQ(updates.back().first, 499.0 + 5 * 90);  // and so does an open loss
    bus->stop();
}

TEST_F(BacktestPipelineTest,
       AShortIsValuedAsALiability)
{
    auto             bus = std::make_shared<EventBus>();
    PortfolioManager portfolio(bus, "PortfolioManager", 1000.0);
    double           equity = 0.0;
    bus->subscribe(EventType::PORTFOLIO_UPDATE,
                   [&](const Event& event)
                   { equity = static_cast<const PortfolioUpdateEvent&>(event).total_equity; });

    bus->start();
    bus->publish(std::make_shared<FillEvent>("SYNTH", OrderDirection::SELL, 5.0, 100.0, 1.0));
    bus->publish(std::make_shared<MarketEvent>("SYNTH", 90, 91, 89, 90, 10));
    bus->wait_until_idle();
    EXPECT_DOUBLE_EQ(equity, 1499.0 - 5 * 90);  // proceeds held as cash, minus the buy-back
    bus->stop();
}

TEST_F(BacktestPipelineTest,
       TheSameInputGivesTheSameReportEveryTime)
{
    const auto path = dir_ / "rally.csv";
    write_csv(path, rally_and_selloff());
    const Config config = donchian_config(path.string());

    std::vector<std::map<std::string, double>> reports;
    for (int run = 0; run < 3; ++run)
    {
        Application app(config);
        reports.push_back(app.run_backtest());
    }

    ASSERT_FALSE(reports[0].empty());
    EXPECT_EQ(reports[1], reports[0]);
    EXPECT_EQ(reports[2], reports[0]);
}

TEST_F(BacktestPipelineTest,
       TheReportMatchesAHandComputedTrade)
{
    const auto path = dir_ / "rally.csv";
    write_csv(path, rally_and_selloff());
    Application app(donchian_config(path.string()));
    const auto  report = app.run_backtest();
    ASSERT_FALSE(report.empty());

    // Signal on bar 10 (close 102): 1000 x 0.5 / 102 -> 4 whole shares.
    // Filled at bar 11's open, 103, plus 0.05% slippage.
    const double buy            = 103.0 * 1.0005;
    // Signal on bar 21 (close 114): close the 4 held. Filled at bar 22's open, 112, less slippage.
    const double sell           = 112.0 * 0.9995;
    const double commissions    = (buy + sell) * 4 * 0.001;
    const double expected_final = 1000.0 + (sell - buy) * 4 - commissions;

    EXPECT_NEAR(report.at("final_equity"), expected_final, 1e-9);
    EXPECT_NEAR(report.at("initial_equity"), 1000.0, 1e-9);
    EXPECT_EQ(report.at("total_trades"), 1.0);
    EXPECT_EQ(report.at("win_rate_pct"), 100.0);
    // Drawdown is measured on the per-bar marked-to-market curve, so the open position's
    // slide from its peak shows up even though the trade closed at a profit.
    EXPECT_GT(report.at("max_drawdown_pct"), 0.0);
}

TEST_F(BacktestPipelineTest,
       AnUnknownStrategyNameIsAnErrorNotAnEmptyRun)
{
    const auto path = dir_ / "rally.csv";
    write_csv(path, rally_and_selloff());
    Config config             = donchian_config(path.string());
    config.strategies[0].name = "DONCHAIN_BREAKOUT";

    Application app(config);
    EXPECT_TRUE(app.run_backtest().empty());
}

TEST_F(BacktestPipelineTest,
       AMissingDataFileEndsTheRunInsteadOfHanging)
{
    Config      config = donchian_config((dir_ / "does_not_exist.csv").string());
    Application app(config);
    auto        finished = std::async(std::launch::async, [&] { return app.run_backtest(); });
    ASSERT_EQ(finished.wait_for(std::chrono::seconds(10)), std::future_status::ready);
    EXPECT_TRUE(finished.get().empty());
}

// --- the run file the web UI reads ---------------------------------------------------------

namespace
{
    std::string read_file(const std::filesystem::path& path)
    {
        std::ifstream      file(path, std::ios::binary);
        std::ostringstream buffer;
        buffer << file.rdbuf();
        return buffer.str();
    }
}  // namespace

TEST_F(BacktestPipelineTest,
       TheRunFileRecordsEveryBarEventAndTradeOnTheRightBar)
{
    const auto data     = dir_ / "rally.csv";
    const auto run_file = dir_ / "run.json";
    write_csv(data, rally_and_selloff());
    Application app(donchian_config(data.string()));
    RunHeader   header;
    header.kind             = "backtest";
    header.symbol           = "SYNTH";
    header.strategy         = "DONCHIAN_BREAKOUT";
    header.interval_minutes = 1440;
    header.initial_capital  = 1000.0;
    header.details          = {
        {"Data", "rally \"quoted\"\n"}
    };
    app.record_run(run_file.string(), header);
    const auto report = app.run_backtest();

    simdjson::dom::parser  parser;
    simdjson::dom::element run;
    ASSERT_EQ(parser.load(run_file.string()).get(run), simdjson::SUCCESS) << read_file(run_file);
    EXPECT_EQ(std::string_view(run["format"]), "hft-run/1");
    EXPECT_EQ(std::string_view(run["status"]), "finished");
    EXPECT_EQ(std::string_view(run["details"].at(0).at(1)), "rally \"quoted\"\n");

    simdjson::dom::array bars = run["bars"];
    ASSERT_EQ(bars.size(), 40u);
    EXPECT_EQ(int64_t(bars.at(0).at(0)), 1700000000);    // the bar's own timestamp
    EXPECT_DOUBLE_EQ(double(bars.at(11).at(1)), 103.0);  // bar 11's open
    EXPECT_DOUBLE_EQ(double(bars.at(11).at(9)), 4.0);    // holding after the buy filled
    EXPECT_DOUBLE_EQ(double(bars.at(22).at(9)), 0.0);    // flat after the sell filled

    // Decided on bar 10's close, ordered then, filled at bar 11's open; the same for the exit.
    std::vector<std::tuple<int64_t, std::string, std::string>> events;
    for (simdjson::dom::element event : simdjson::dom::array(run["events"]))
    {
        events.emplace_back(int64_t(event["bar"]),
                            std::string(std::string_view(event["type"])),
                            std::string(std::string_view(event["side"])));
    }
    const std::vector<std::tuple<int64_t, std::string, std::string>> expected = {
        {10, "signal",  "BUY"},
        {10,  "order",  "BUY"},
        {11,   "fill",  "BUY"},
        {21, "signal", "SELL"},
        {21,  "order", "SELL"},
        {22,   "fill", "SELL"}
    };
    EXPECT_EQ(events, expected);

    simdjson::dom::array trades = run["trades"];
    ASSERT_EQ(trades.size(), 1u);
    EXPECT_EQ(int64_t(trades.at(0)["entry_bar"]), 11);
    EXPECT_EQ(int64_t(trades.at(0)["exit_bar"]), 22);
    EXPECT_DOUBLE_EQ(double(run["metrics"]["final_equity"]), report.at("final_equity"));
    EXPECT_DOUBLE_EQ(double(bars.at(39).at(7)),
                     report.at("final_equity"));  // equity after the last bar
}

TEST_F(BacktestPipelineTest,
       TheSameRunWritesTheSameRunFile)
{
    const auto data = dir_ / "rally.csv";
    write_csv(data, rally_and_selloff());
    for (const char* name : {"a.json", "b.json"})
    {
        Application app(donchian_config(data.string()));
        app.record_run((dir_ / name).string(),
                       RunHeader{"backtest", "SYNTH", "DONCHIAN_BREAKOUT", 1440, 1000.0, {}});
        app.run_backtest();
    }
    const std::string a = read_file(dir_ / "a.json");
    ASSERT_FALSE(a.empty());
    EXPECT_EQ(a, read_file(dir_ / "b.json"));  // no clock, no randomness, in the file either
}

TEST_F(BacktestPipelineTest,
       AFailedRunFileSaysWhy)
{
    const auto data     = dir_ / "rally.csv";
    const auto run_file = dir_ / "run.json";
    write_csv(data, rally_and_selloff());
    Config config             = donchian_config(data.string());
    config.strategies[0].name = "DONCHAIN_BREAKOUT";
    Application app(config);
    app.record_run(run_file.string(),
                   RunHeader{"backtest", "SYNTH", "DONCHAIN_BREAKOUT", 1440, 1000.0, {}});
    app.run_backtest();

    simdjson::dom::parser  parser;
    simdjson::dom::element run;
    ASSERT_EQ(parser.load(run_file.string()).get(run), simdjson::SUCCESS);
    EXPECT_EQ(std::string_view(run["status"]), "failed");
    EXPECT_NE(std::string(std::string_view(run["note"])).find("unknown strategy"),
              std::string::npos);
}
