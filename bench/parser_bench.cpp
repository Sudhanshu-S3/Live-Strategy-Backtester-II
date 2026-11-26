// Depth-message parser benchmark on a recorded Binance capture (see DepthCapture.h).
//
// Replays the capture in recorded order through one DepthSync per symbol, exactly as the live
// handler processed it, with one of two parsers:
//   --variant naive : parse_depth_update_naive (new simdjson parser + padded_string copy per
//   message,
//                     std::stod(std::string(...)) per number)
//   --variant fast  : DepthParser (reused parser, reused padded buffer, std::from_chars)
// Timed region: parse + book apply of every recorded frame. Everything is in memory before timing
// (no I/O); REST snapshots are parsed before timing and loading them into a book is excluded from
// the timed region (the timer is paused around it). Checkpoint snapshots are skipped (verification
// only). The final books are hashed (LocalOrderBook::checksum) so both variants can be shown to end
// in exactly the same state.
//   --per-message 1 : time every frame separately instead (adds two clock reads per frame) and
//   report
//                     nearest-rank p50/p99/p99.9/max of per-frame parse+apply time.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>

#include "core/Log.h"
#include "market/DepthCapture.h"
#include "market/DepthParser.h"
#include "market/DepthSync.h"
#include "utils/CpuAffinity.h"

using namespace hft_system;

namespace
{
    inline int64_t now_ns()
    {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(
                   std::chrono::steady_clock::now().time_since_epoch())
            .count();
    }

    int64_t nearest_rank(const std::vector<int64_t>& sorted,
                         double                      q)
    {
        size_t rank = static_cast<size_t>(std::ceil(q * static_cast<double>(sorted.size())));
        return sorted[std::max<size_t>(rank, 1) - 1];
    }

    struct Replay
    {
        uint64_t             frames = 0, updates = 0, applied = 0, gaps = 0, errors = 0;
        int64_t              elapsed_ns = 0;
        uint64_t             checksum   = 0;
        std::vector<int64_t> per_frame_ns;
    };

    Replay replay(const std::vector<CaptureRecord>& records,
                  const std::vector<DepthSnapshot>& snapshots,
                  bool                              fast,
                  bool                              per_message)
    {
        std::map<std::string, DepthSync> syncs;
        for (const auto& r : records)
        {
            if (r.is_snapshot)
            {
                syncs.try_emplace(r.symbol, r.symbol);
            }
        }

        Replay out;
        if (per_message)
        {
            out.per_frame_ns.reserve(records.size());
        }
        DepthParser parser;
        DepthUpdate update;
        auto        handle_frame = [&](const CaptureRecord& r)
        {
            const ParseResult result =
                fast ? parser.parse(r.text, update) : parse_depth_update_naive(r.text, update);
            if (result == ParseResult::Update)
            {
                ++out.updates;
                auto it = syncs.find(update.symbol);
                if (it != syncs.end() && it->second.on_update(update))
                {
                    ++out.applied;
                }
            }
            else if (result == ParseResult::Error)
            {
                ++out.errors;
            }
        };

        int64_t segment_start = now_ns();
        for (size_t i = 0; i < records.size(); ++i)
        {
            const CaptureRecord& r = records[i];
            if (r.is_snapshot)
            {
                if (r.purpose != SnapshotPurpose::Sync)
                {
                    continue;
                }
                out.elapsed_ns += now_ns() - segment_start;  // pause: snapshot loading is not timed
                syncs.at(r.symbol).on_snapshot(snapshots[i]);
                segment_start = now_ns();
                continue;
            }
            ++out.frames;
            if (per_message)
            {
                const int64_t t0 = now_ns();
                handle_frame(r);
                out.per_frame_ns.push_back(now_ns() - t0);
            }
            else
            {
                handle_frame(r);
            }
        }
        out.elapsed_ns += now_ns() - segment_start;

        uint64_t h = 1469598103934665603ull;
        for (const auto& [symbol, sync] : syncs)
        {
            h         = (h ^ sync.book().checksum()) * 1099511628211ull;
            out.gaps += sync.stats().gaps;
        }
        out.checksum = h;
        return out;
    }
}  // namespace

int main(int    argc,
         char** argv)
{
    std::string capture, variant = "fast";
    bool        per_message = false;
    int         cpu         = 2;
    for (int i = 1; i + 1 < argc; i += 2)
    {
        std::string flag = argv[i], value = argv[i + 1];
        if (flag == "--capture")
        {
            capture = value;
        }
        else if (flag == "--variant")
        {
            variant = value;
        }
        else if (flag == "--per-message")
        {
            per_message = value == "1";
        }
        else if (flag == "--cpu")
        {
            cpu = std::atoi(value.c_str());
        }
        else if (flag == "--label")
        {
            continue;  // accepted for bench/run_ab.sh; grouping uses the variant
        }
        else
        {
            std::fprintf(stderr, "unknown flag %s\n", flag.c_str());
            return 2;
        }
    }
    if (capture.empty() || (variant != "fast" && variant != "naive"))
    {
        std::fprintf(stderr,
                     "usage: parser_bench --capture FILE --variant naive|fast [--per-message 1] "
                     "[--cpu N]\n");
        return 2;
    }
    Log::init();
    spdlog::set_level(spdlog::level::warn);
    pin_current_thread_to_cpu(cpu);

    // Untimed: load the file and pre-parse the REST snapshots.
    const std::vector<CaptureRecord> records = load_capture(capture);
    std::vector<DepthSnapshot>       snapshots(records.size());
    DepthParser                      snapshot_parser;
    for (size_t i = 0; i < records.size(); ++i)
    {
        if (records[i].is_snapshot && records[i].purpose == SnapshotPurpose::Sync)
        {
            if (!snapshot_parser.parse_snapshot(records[i].text, records[i].symbol, snapshots[i]))
            {
                std::fprintf(stderr, "bad snapshot at record %zu\n", i);
                return 1;
            }
        }
    }

    const bool fast = variant == "fast";
    replay(records, snapshots, fast, false);  // warm-up pass (caches, allocator, branch predictors)
    const Replay r = replay(records, snapshots, fast, per_message);

    std::printf(
        "PARSE variant=%s per_message=%d frames=%llu depth_updates=%llu applied=%llu "
        "parse_errors=%llu gaps=%llu "
        "elapsed_ns=%lld ns_per_frame=%.1f frames_per_s=%.0f book_checksum=%016llx",
        variant.c_str(),
        per_message,
        (unsigned long long) r.frames,
        (unsigned long long) r.updates,
        (unsigned long long) r.applied,
        (unsigned long long) r.errors,
        (unsigned long long) r.gaps,
        (long long) r.elapsed_ns,
        double(r.elapsed_ns) / double(r.frames),
        double(r.frames) / (double(r.elapsed_ns) / 1e9),
        (unsigned long long) r.checksum);
    if (per_message)
    {
        std::vector<int64_t> sorted = r.per_frame_ns;
        std::sort(sorted.begin(), sorted.end());
        std::printf(" p50_ns=%lld p99_ns=%lld p999_ns=%lld max_ns=%lld",
                    (long long) nearest_rank(sorted, 0.5),
                    (long long) nearest_rank(sorted, 0.99),
                    (long long) nearest_rank(sorted, 0.999),
                    (long long) sorted.back());
    }
    std::printf("\n");
    Log::shutdown();
    return 0;
}
