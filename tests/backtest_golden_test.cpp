#include <gtest/gtest.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "config/Config.h"
#include "core/Application.h"
#include "core/Log.h"

using namespace hft_system;

// The same backtest (tests/data/benchmark_data.csv: 10,000 one-minute BTCUSDT bars) must give
// identical results on every run, and match the golden values in tests/data/golden_backtest.txt.
// Regenerate the golden file (only after an intended behaviour change) with HFT_WRITE_GOLDEN=1.
namespace
{
    using Results = std::map<std::string, double>;

    Config golden_config()
    {
        Config config;
        config.run_mode        = RunMode::BACKTEST;
        config.initial_capital = 100000.0;
        config.data.symbol     = "BTCUSDT";
        config.data.file_path  = std::string(PROJECT_SOURCE_DIR) + "/tests/data/benchmark_data.csv";
        config.execution.commission_pct = 0.001;
        config.execution.slippage_pct   = 0.0005;
        config.risk.risk_per_trade_pct  = 0.01;
        config.risk.use_dynamic_sizing  = true;
        config.machine_learning.model_path =
            "models/confidence_model.placeholder";  // exercises the "model" path
        StrategyConfig strategy;
        strategy.name                       = "ORDER_BOOK_IMBALANCE";
        strategy.symbol                     = "BTCUSDT";
        strategy.params.lookback_levels     = 10;
        strategy.params.imbalance_threshold = 1.2;
        config.strategies.push_back(strategy);
        return config;
    }

    Results run_backtest_once()
    {
        Application app(golden_config());
        Results     results;
        for (const auto& [k, v] : app.run_backtest())
        {
            results["report." + k] = v;
        }
        for (const auto& [k, v] : app.get_pnl_snapshot())
        {
            results["pnl." + k] = v;
        }
        return results;
    }

    std::string golden_path()
    {
        return std::string(PROJECT_SOURCE_DIR) + "/tests/data/golden_backtest.txt";
    }

    std::string format(const Results& r)
    {
        std::ostringstream out;
        char               buf[64];
        for (const auto& [k, v] : r)
        {
            std::snprintf(buf, sizeof(buf), "%.17g", v);
            out << k << "=" << buf << "\n";
        }
        return out.str();
    }
}  // namespace

class BacktestGoldenTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        Log::init();
        spdlog::set_level(spdlog::level::warn);  // the backtest logs every order and fill at info
    }

    void TearDown() override
    {
        Log::shutdown();
    }
};

TEST_F(BacktestGoldenTest,
       FiveRunsAreIdenticalAndMatchGoldenValues)
{
    constexpr int        kRuns = 5;
    std::vector<Results> runs;
    for (int i = 0; i < kRuns; ++i)
    {
        runs.push_back(run_backtest_once());
        std::printf("run %d:\n%s", i + 1, format(runs.back()).c_str());
    }

    // Identical across runs: exact (bitwise) equality of every reported number.
    for (int i = 1; i < kRuns; ++i)
    {
        EXPECT_EQ(format(runs[i]), format(runs[0])) << "run " << i + 1 << " differs from run 1";
    }

    const Results& r = runs[0];
    ASSERT_TRUE(r.count("pnl.total_trades"));
    EXPECT_GT(r.at("pnl.total_trades"), 0.0) << "the strategy should trade on this data";
    if (r.count("pnl.invariant_violations"))
    {
        EXPECT_EQ(r.at("pnl.invariant_violations"), 0.0)
            << "cash + sum(position * mark) != equity after some fill";
    }

    if (const char* write = std::getenv("HFT_WRITE_GOLDEN"); write && std::string(write) == "1")
    {
        std::ofstream(golden_path()) << format(r);
        std::printf("wrote %s\n", golden_path().c_str());
        return;
    }
    std::ifstream golden(golden_path());
    ASSERT_TRUE(golden) << "missing " << golden_path() << " (create it with HFT_WRITE_GOLDEN=1)";
    for (std::string line; std::getline(golden, line);)
    {
        const auto eq = line.find('=');
        if (eq == std::string::npos)
        {
            continue;
        }
        const std::string key      = line.substr(0, eq);
        const double      expected = std::stod(line.substr(eq + 1));
        ASSERT_TRUE(r.count(key)) << "missing result " << key;
        // Exact on this toolchain; the small tolerance only allows for another compiler's rounding.
        EXPECT_NEAR(r.at(key), expected, 1e-9 * std::max(1.0, std::fabs(expected))) << key;
    }
}
