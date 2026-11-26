#include <atomic>
#include <chrono>
#include <csignal>
#include <iostream>
#include <string>
#include <thread>

#include "include/config/ConfigParser.h"
#include "include/core/Application.h"
#include "include/core/Log.h"

namespace
{
    std::atomic<bool> g_stop{false};

    void on_signal(int)
    {
        g_stop.store(true);
    }
}  // namespace

int main(int    argc,
         char** argv)
{
    hft_system::Log::init();
    int exit_code = 0;
    try
    {
        // Config path: first argument, or config.json in the source tree.
        std::string config_path =
            argc > 1 ? argv[1] : std::string(PROJECT_SOURCE_DIR) + "/config.json";
        hft_system::Log::get_logger()->info("Loading configuration from: {}", config_path);

        hft_system::Config      config = hft_system::ConfigParser::parse(config_path);
        hft_system::Application app(config);

        if (config.run_mode == hft_system::RunMode::BACKTEST)
        {
            // Fix: run the backtest to completion, print the results and exit. Before, main waited
            // on a promise that nothing could ever set, so the process never exited.
            auto report = app.run_backtest();
            for (const auto& [name, value] : report)
            {
                std::cout << name << " = " << value << "\n";
            }
            for (const auto& [name, value] : app.get_pnl_snapshot())
            {
                std::cout << "pnl." << name << " = " << value << "\n";
            }
        }
        else
        {
            std::signal(SIGINT, on_signal);
            std::signal(SIGTERM, on_signal);
            app.run();
            std::cout << "HFT System is running. Press Ctrl+C to exit." << std::endl;
            while (!g_stop.load())
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(200));
            }
            app.stop();
        }
    }
    catch (const std::exception& e)
    {
        hft_system::Log::get_logger()->critical("Fatal Application Error: {}", e.what());
        exit_code = 1;
    }

    hft_system::Log::shutdown();
    return exit_code;
}
