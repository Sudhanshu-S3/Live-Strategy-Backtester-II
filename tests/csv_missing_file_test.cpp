#include <gtest/gtest.h>

#include <chrono>
#include <future>
#include <memory>

#include "core/EventBus.h"
#include "core/Log.h"
#include "data/HistoricCSVDataHandler.h"
#include "events/Event.h"

using namespace hft_system;
using namespace std::chrono_literals;

class CsvMissingFileTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        Log::init();
    }

    void TearDown() override
    {
        Log::shutdown();
    }
};

// Application::main_loop blocks until it sees a SYSTEM event. If the data handler gives up on a
// file it cannot open without publishing SYSTEM, a backtest with a bad path hangs forever.
TEST_F(CsvMissingFileTest,
       PublishesSystemEventWhenFileCannotBeOpened)
{
    auto               bus = std::make_shared<EventBus>();
    std::promise<void> system_seen;
    bus->subscribe(EventType::SYSTEM, [&](const Event&) { system_seen.set_value(); });

    HistoricCSVDataHandler data(bus, "TEST", "/nonexistent/definitely_missing.csv");
    bus->start();
    data.start();
    auto status = system_seen.get_future().wait_for(2s);
    data.stop();
    bus->stop();

    ASSERT_EQ(status, std::future_status::ready)
        << "no SYSTEM event: Application would wait forever";
}
