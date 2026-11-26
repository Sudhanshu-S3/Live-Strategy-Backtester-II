#include <chrono>
#include <deque>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "gtest/gtest.h"
#include "live/data/GrowwBarSource.h"

using namespace hft_system::live;

namespace
{
    // Replays scripted responses in order, repeating the last one. No network.
    class ScriptedHttpClient : public IHttpClient
    {
    public:
        void then(long        status,
                  std::string body)
        {
            script_.push_back({status, std::move(body)});
        }

        Result<HttpResponse> get(const HttpRequest& request) override
        {
            last_url_ = request.url;
            ++calls_;
            HttpResponse response;
            const auto& [status, body] = script_.size() > 1 ? script_.front() : script_.back();
            response.status_code       = status;
            response.body              = body;
            if (script_.size() > 1)
            {
                script_.pop_front();
            }
            return Result<HttpResponse>::ok(response);
        }

        int calls() const
        {
            return calls_;
        }

        const std::string& last_url() const
        {
            return last_url_;
        }

    private:
        std::deque<std::pair<long, std::string>> script_;
        int                                      calls_ = 0;
        std::string                              last_url_;
    };

    const IstDate kFriday{2026, 9, 25};
    const IstDate kMonday{2026, 9, 28};

    Instant at(IstDate date,
               int     hour,
               int     minute,
               int     second = 0)
    {
        return instant_of_ist(date, IstTimeOfDay{hour, minute, second});
    }

    long long epoch(Instant instant)
    {
        return std::chrono::duration_cast<std::chrono::seconds>(instant.time_since_epoch()).count();
    }

    // `count` five-minute candles from 09:15, epoch-second timestamps and a running-total
    // volume of 1000 a bar, as the live API sends them.
    void add_session(std::ostringstream& rows,
                     IstDate             date,
                     int                 count,
                     bool&               first)
    {
        for (int i = 0; i < count; ++i)
        {
            const Instant start = at(date, 9, 15) + std::chrono::minutes{5 * i};
            rows << (first ? "" : ",") << "[" << epoch(start) << "," << 100 +
                i << ","
                 << 101 + i << "," << 99 + i << "," << 100 + i << ".5," << 1000 * (i + 1) << "]";
            first = false;
        }
    }

    std::string body(int friday_bars,
                     int monday_bars)
    {
        std::ostringstream rows;
        bool               first = true;
        add_session(rows, kFriday, friday_bars, first);
        add_session(rows, kMonday, monday_bars, first);
        return R"({"status":"SUCCESS","payload":{"candles":[)" + rows.str() + "]}}";
    }

    struct Rig
    {
        std::shared_ptr<ScriptedHttpClient> http = std::make_shared<ScriptedHttpClient>();
        std::shared_ptr<FixedClock>         clock;
        std::vector<std::string>            notices;
        std::unique_ptr<GrowwBarSource>     source;

        Rig(Instant               now,
            int                   history_days,
            std::function<void()> on_sleep = {})
        {
            clock = std::make_shared<FixedClock>(now);
            GrowwBarSource::Settings settings;
            settings.trading_symbol   = "WIPRO";
            settings.interval_minutes = 5;
            settings.session.open     = IstTimeOfDay{9, 15, 0};
            settings.session.close    = IstTimeOfDay{15, 30, 0};
            settings.history_days     = history_days;
            settings.poll_interval    = std::chrono::seconds{15};
            settings.settle           = std::chrono::seconds{10};
            settings.min_request_gap  = std::chrono::milliseconds{0};
            auto client               = std::make_shared<GrowwDataClient>(http, "test-token");
            auto clock_ref            = clock;
            source                    = std::make_unique<GrowwBarSource>(
                client,
                clock,
                settings,
                [clock_ref, on_sleep](std::chrono::milliseconds duration)
                {
                    clock_ref->set(clock_ref->now() + duration);
                    if (on_sleep)
                    {
                        on_sleep();
                    }
                },
                [this](const std::string& message) { notices.push_back(message); });
        }
    };

    std::string hhmm(const hft_system::OhlcvBar& bar)
    {
        return format_ist(Instant{std::chrono::seconds{bar.start_epoch_seconds}}).substr(11, 5);
    }
}  // namespace

TEST(GrowwBarSourceTest,
     HistoryIsWhatHadSettledWhenTheRunStarted)
{
    Rig rig(at(kMonday, 9, 31), /*history_days=*/5);
    rig.http->then(200, body(75, 5));  // Monday's 09:30 and 09:35 bars have not settled by 09:31

    ASSERT_TRUE(rig.source->load_history().is_ok());
    const auto history = rig.source->history();
    ASSERT_EQ(history.size(), 75u + 3u);
    EXPECT_EQ(hhmm(history.front()), "09:15");
    EXPECT_EQ(hhmm(history.back()), "09:25");
    EXPECT_EQ(history.back().close, "102.5");
}

TEST(GrowwBarSourceTest,
     RunningTotalVolumesBecomePerBarVolumes)
{
    Rig rig(at(kMonday, 9, 31), 5);
    rig.http->then(200, body(75, 5));
    ASSERT_TRUE(rig.source->load_history().is_ok());
    const auto history = rig.source->history();

    // Each day starts again: the first bar keeps its total, the rest are differences.
    EXPECT_EQ(history[0].volume, "1000");
    EXPECT_EQ(history[74].volume, "1000");
    EXPECT_EQ(history[75].volume, "1000");  // Monday 09:15, not 76000
    EXPECT_EQ(history[77].volume, "1000");
}

TEST(GrowwBarSourceTest,
     AFallingTotalIsAnErrorNotAGuess)
{
    std::vector<DecimalBar> bars(3);
    for (int i = 0; i < 3; ++i)
    {
        bars[i].start = at(kMonday, 9, 15) + std::chrono::minutes{5 * i};
    }
    bars[0].volume = 5000;
    bars[1].volume = 7000;
    bars[2].volume = 6000;
    auto converted = GrowwBarSource::to_per_bar_volume(bars);
    ASSERT_TRUE(converted.is_err());
    EXPECT_NE(converted.error().message.find("not a running total"), std::string::npos);
}

TEST(GrowwBarSourceTest,
     PollHandsOverOnlySettledBarsItHasNotHandedOverBefore)
{
    Rig rig(at(kMonday, 9, 31), 5);
    rig.http->then(200, body(75, 7));
    ASSERT_TRUE(rig.source->load_history().is_ok());

    auto early = rig.source->poll(at(kMonday, 9, 35, 9));
    ASSERT_TRUE(early.is_ok());
    EXPECT_TRUE(early.value().empty()) << "handed over the 09:30 bar before it settled";

    auto settled = rig.source->poll(at(kMonday, 9, 35, 10));
    ASSERT_TRUE(settled.is_ok());
    ASSERT_EQ(settled.value().size(), 1u);
    EXPECT_EQ(hhmm(settled.value()[0]), "09:30");

    auto again = rig.source->poll(at(kMonday, 9, 35, 10));
    ASSERT_TRUE(again.is_ok());
    EXPECT_TRUE(again.value().empty()) << "handed over the same bar twice";
}

TEST(GrowwBarSourceTest,
     NeverHandsOverABarThatCompletedBeforeTheRun)
{
    Rig rig(at(kMonday, 9, 31), /*history_days=*/0);
    rig.http->then(200, body(0, 7));
    ASSERT_TRUE(rig.source->load_history().is_ok());
    EXPECT_TRUE(rig.source->history().empty());

    // 09:15 to 09:25 closed before the run began: past data, not trades.
    auto polled = rig.source->poll(at(kMonday, 9, 31));
    ASSERT_TRUE(polled.is_ok());
    EXPECT_TRUE(polled.value().empty());
}

TEST(GrowwBarSourceTest,
     NextSleepsUntilTheNextBarIsDueRatherThanPolling)
{
    Rig rig(at(kMonday, 9, 31), 5);
    rig.http->then(200, body(75, 7));
    ASSERT_TRUE(rig.source->load_history().is_ok());

    auto bars = rig.source->next();
    ASSERT_EQ(bars.size(), 1u);
    EXPECT_EQ(hhmm(bars[0]), "09:30");
    EXPECT_EQ(rig.clock->now(), at(kMonday, 9, 35, 10));
    // History, one look at 09:31, one at 09:35:10: not a request every few seconds.
    EXPECT_EQ(rig.http->calls(), 3);
}

// With no history, the bars that closed before the run are skipped but still count as dealt
// with, so it waits for the next bar instead of asking every poll interval.
TEST(GrowwBarSourceTest,
     WithoutHistoryItStillWaitsForTheNextBar)
{
    Rig rig(at(kMonday, 9, 31), 0);
    rig.http->then(200, body(0, 7));
    ASSERT_TRUE(rig.source->load_history().is_ok());

    auto bars = rig.source->next();
    ASSERT_EQ(bars.size(), 1u);
    EXPECT_EQ(hhmm(bars[0]), "09:30");
    EXPECT_EQ(rig.http->calls(), 2);
}

TEST(GrowwBarSourceTest,
     BeforeTheOpenItWaitsWithoutAsking)
{
    Rig rig(at(kMonday, 8, 0), 0);
    rig.http->then(200, body(0, 3));
    ASSERT_TRUE(rig.source->load_history().is_ok());

    auto bars = rig.source->next();
    ASSERT_EQ(bars.size(), 1u);
    EXPECT_EQ(hhmm(bars[0]), "09:15");
    EXPECT_EQ(rig.clock->now(), at(kMonday, 9, 20, 10));
    EXPECT_EQ(rig.http->calls(), 1) << "asked Groww for bars before the market opened";
}

TEST(GrowwBarSourceTest,
     TheSessionEndsAfterTheLastBarSettles)
{
    Rig rig(at(kMonday, 15, 29), 1);
    rig.http->then(200, body(0, 75));
    ASSERT_TRUE(rig.source->load_history().is_ok());
    EXPECT_EQ(hhmm(rig.source->history().back()), "15:20");

    auto last = rig.source->next();
    ASSERT_EQ(last.size(), 1u);
    EXPECT_EQ(hhmm(last[0]), "15:25");
    EXPECT_TRUE(rig.source->next().empty());
    EXPECT_FALSE(rig.source->failure().has_value());
}

TEST(GrowwBarSourceTest,
     ARejectedTokenEndsTheRunWithTheReason)
{
    Rig rig(at(kMonday, 10, 0), 0);
    rig.http->then(401, R"({"status":"FAILURE"})");
    ASSERT_TRUE(rig.source->load_history().is_ok());

    EXPECT_TRUE(rig.source->next().empty());
    ASSERT_TRUE(rig.source->failure().has_value());
    EXPECT_EQ(rig.source->failure()->code, ErrorCode::AUTH_REJECTED);
}

TEST(GrowwBarSourceTest,
     ATransientFailureIsRetried)
{
    Rig rig(at(kMonday, 9, 31), 0);
    rig.http->then(500, "");
    rig.http->then(200, body(0, 7));
    ASSERT_TRUE(rig.source->load_history().is_ok());

    auto bars = rig.source->next();
    ASSERT_EQ(bars.size(), 1u);
    EXPECT_EQ(hhmm(bars[0]), "09:30");
    ASSERT_EQ(rig.notices.size(), 1u);
    EXPECT_NE(rig.notices[0].find("retrying"), std::string::npos);
    EXPECT_FALSE(rig.source->failure().has_value());
    EXPECT_EQ(rig.http->calls(), 3);  // the failure, its retry, and the 09:30 bar
}

TEST(GrowwBarSourceTest,
     AStopRequestEndsAWait)
{
    GrowwBarSource* self = nullptr;
    Rig             rig(at(kMonday, 9, 31), 0, [&] { self->request_stop(); });
    self = rig.source.get();
    rig.http->then(200, body(0, 7));
    ASSERT_TRUE(rig.source->load_history().is_ok());

    EXPECT_TRUE(rig.source->next().empty());
    EXPECT_LT(rig.clock->now(), at(kMonday, 9, 32));
}

TEST(GrowwBarSourceTest,
     BarsKeepTheExactTextAndTheirStart)
{
    DecimalBar bar;
    bar.start      = at(kMonday, 11, 45);
    bar.open       = "162.05";
    bar.high       = "162.3";
    bar.low        = "204.075";
    bar.close      = "162.1";
    bar.volume     = 12345;
    const auto out = GrowwBarSource::to_ohlcv(bar);
    EXPECT_EQ(out.start_epoch_seconds, epoch(bar.start));
    EXPECT_EQ(out.label, "2026-09-28 11:45:00 IST");
    EXPECT_EQ(out.low, "204.075");
    EXPECT_EQ(out.volume, "12345");
}

TEST(GrowwBarSourceTest,
     ValidateRefusesWhatGrowwDoesNotOffer)
{
    GrowwBarSource::Settings settings;
    settings.trading_symbol = "WIPRO";
    settings.session.open   = IstTimeOfDay{9, 15, 0};
    settings.session.close  = IstTimeOfDay{15, 30, 0};
    EXPECT_TRUE(GrowwBarSource::validate(settings).is_ok());

    auto with = [&](auto change)
    {
        auto copy = settings;
        change(copy);
        return GrowwBarSource::validate(copy).is_ok();
    };
    EXPECT_FALSE(with([](auto& s) { s.interval_minutes = 7; }));
    EXPECT_FALSE(with([](auto& s) { s.interval_minutes = 1440; }))
        << "daily bars are not a live session";
    EXPECT_FALSE(with([](auto& s) { s.history_days = 16; }))
        << "5-minute history is limited to 15 days";
    EXPECT_TRUE(with(
        [](auto& s)
        {
            s.interval_minutes = 60;
            s.history_days     = 150;
        }));
    EXPECT_FALSE(with([](auto& s) { s.poll_interval = std::chrono::seconds{0}; }));
    EXPECT_FALSE(with([](auto& s) { s.session.open = IstTimeOfDay{16, 0, 0}; }));
    EXPECT_FALSE(with([](auto& s) { s.trading_symbol.clear(); }));
}
