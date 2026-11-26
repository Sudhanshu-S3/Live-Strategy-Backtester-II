// Live verification of the Binance order books maintained by WebSocketDataHandler.
//
// Connects to the public spot market-data stream (no API key, nothing is traded), keeps a local
// book per symbol, and every --checkpoint-every seconds fetches a fresh REST snapshot of each
// symbol and compares it with the local book (DepthSync::begin_checkpoint, top --depth levels per
// side). Optionally records every frame and snapshot to --capture for offline replay.
//
//   live_book_verify --symbols BTCUSDT,ETHUSDT --seconds 1800 --capture data/capture.jsonl
//
// Exit code 0 only if every compared checkpoint matched and no crossed or unsorted book was
// published.
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "core/EventBus.h"
#include "core/Log.h"
#include "data/WebSocketDataHandler.h"
#include "events/Event.h"

using namespace hft_system;

namespace
{
    std::vector<std::string> split(const std::string& s)
    {
        std::vector<std::string> out;
        std::stringstream        in(s);
        for (std::string item; std::getline(in, item, ',');)
        {
            if (!item.empty())
            {
                out.push_back(item);
            }
        }
        return out;
    }

    void print_stats(const WebSocketDataHandler::Stats& s,
                     double                             elapsed_s,
                     uint64_t                           bad_books)
    {
        std::printf(
            "t=%.0fs frames=%llu parse_errors=%llu book_events=%llu reconnects=%llu "
            "rest_errors=%llu bad_published_books=%llu\n",
            elapsed_s,
            (unsigned long long) s.frames,
            (unsigned long long) s.parse_errors,
            (unsigned long long) s.order_book_events,
            (unsigned long long) s.reconnects,
            (unsigned long long) s.rest_errors,
            (unsigned long long) bad_books);
        std::printf("  %-10s %9s %9s %6s %6s %6s %7s %5s %5s %8s %8s %8s %8s %7s\n",
                    "symbol",
                    "received",
                    "applied",
                    "stale",
                    "bufdrp",
                    "gaps",
                    "resyncs",
                    "old",
                    "cross",
                    "cp_req",
                    "cp_cmp",
                    "cp_match",
                    "cp_mism",
                    "cp_skip");
        for (const auto& [symbol, b] : s.books)
        {
            std::printf(
                "  %-10s %9llu %9llu %6llu %6llu %6llu %7llu %5llu %5llu %8llu %8llu %8llu %8llu "
                "%7llu\n",
                symbol.c_str(),
                (unsigned long long) b.updates_received,
                (unsigned long long) b.updates_applied,
                (unsigned long long) b.stale_dropped,
                (unsigned long long) b.buffered_dropped,
                (unsigned long long) b.gaps,
                (unsigned long long) b.resyncs(),
                (unsigned long long) b.snapshots_too_old,
                (unsigned long long) b.crossed_books,
                (unsigned long long) b.checkpoints_requested,
                (unsigned long long) b.checkpoints_compared,
                (unsigned long long) b.checkpoints_matched,
                (unsigned long long) b.checkpoints_mismatched,
                (unsigned long long) b.checkpoints_skipped);
            if (!b.last_mismatch.empty())
            {
                std::printf("    last mismatch: %s\n", b.last_mismatch.c_str());
            }
            if (!b.last_skip_reason.empty())
            {
                std::printf("    last skip reason: %s\n", b.last_skip_reason.c_str());
            }
        }
        std::fflush(stdout);
    }
}  // namespace

int main(int    argc,
         char** argv)
{
    WebSocketConfig config;
    config.symbols = {"BTCUSDT"};
    config.history_limit =
        3000;  // ~5 min of 100 ms diffs per symbol, enough to line up a checkpoint
    double seconds          = 60;
    int    checkpoint_every = 60, checkpoint_limit = 1000;
    size_t depth = 20;
    for (int i = 1; i + 1 < argc; i += 2)
    {
        std::string flag = argv[i], value = argv[i + 1];
        if (flag == "--symbols")
        {
            config.symbols = split(value);
        }
        else if (flag == "--seconds")
        {
            seconds = std::atof(value.c_str());
        }
        else if (flag == "--checkpoint-every")
        {
            checkpoint_every = std::atoi(value.c_str());
        }
        else if (flag == "--checkpoint-limit")
        {
            checkpoint_limit = std::atoi(value.c_str());
        }
        else if (flag == "--depth")
        {
            depth = static_cast<size_t>(std::atoi(value.c_str()));
        }
        else if (flag == "--capture")
        {
            config.capture_path = value;
        }
        else if (flag == "--speed-ms")
        {
            config.depth_update_ms = std::atoi(value.c_str());
        }
        else if (flag == "--host")
        {
            config.host = value;
        }
        else if (flag == "--port")
        {
            config.port = std::atoi(value.c_str());
        }
        else if (flag == "--target")
        {
            config.target = value;
        }
        else
        {
            std::fprintf(stderr, "unknown flag %s\n", flag.c_str());
            return 2;
        }
    }

    Log::init();
    spdlog::set_level(spdlog::level::info);
    auto bus = std::make_shared<EventBus>();

    // Every published book must be sorted best-first and not crossed.
    std::atomic<uint64_t> bad_books{0};
    bus->subscribe(EventType::ORDER_BOOK,
                   [&](const Event& e)
                   {
                       const auto& book = static_cast<const OrderBookEvent&>(e).book;
                       bool        ok   = true;
                       for (size_t i = 1; i < book.bids.size(); ++i)
                       {
                           ok = ok && book.bids[i - 1].price > book.bids[i].price;
                       }
                       for (size_t i = 1; i < book.asks.size(); ++i)
                       {
                           ok = ok && book.asks[i - 1].price < book.asks[i].price;
                       }
                       if (!book.bids.empty() && !book.asks.empty())
                       {
                           ok = ok && book.bids[0].price < book.asks[0].price;
                       }
                       if (!ok)
                       {
                           bad_books.fetch_add(1);
                       }
                   });

    auto handler = std::make_shared<WebSocketDataHandler>(bus, config);
    bus->start();
    handler->start();

    const auto t0      = std::chrono::steady_clock::now();
    auto       elapsed = [&]
    { return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); };
    double next_checkpoint = checkpoint_every;
    while (elapsed() < seconds)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        if (checkpoint_every > 0 && elapsed() >= next_checkpoint)
        {
            handler->request_checkpoints(checkpoint_limit, depth);
            next_checkpoint += checkpoint_every;
            std::this_thread::sleep_for(
                std::chrono::seconds(5));  // let the REST calls land, then report
            print_stats(handler->stats(), elapsed(), bad_books.load());
        }
    }

    handler->stop();
    bus->stop();
    auto final_stats = handler->stats();
    std::printf("FINAL\n");
    print_stats(final_stats, elapsed(), bad_books.load());

    uint64_t compared = 0, matched = 0, mismatched = 0, crossed = 0;
    for (const auto& [symbol, b] : final_stats.books)
    {
        compared   += b.checkpoints_compared;
        matched    += b.checkpoints_matched;
        mismatched += b.checkpoints_mismatched;
        crossed    += b.crossed_books;
    }
    std::printf(
        "TOTAL checkpoints_compared=%llu matched=%llu mismatched=%llu crossed_books=%llu "
        "bad_published_books=%llu\n",
        (unsigned long long) compared,
        (unsigned long long) matched,
        (unsigned long long) mismatched,
        (unsigned long long) crossed,
        (unsigned long long) bad_books.load());
    Log::shutdown();
    return (mismatched == 0 && crossed == 0 && bad_books.load() == 0) ? 0 : 1;
}
