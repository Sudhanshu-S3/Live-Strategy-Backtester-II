// Offline replay of a live capture (see DepthCapture.h) through DepthSync, including the recorded
// REST checkpoints. Reproduces the live run's per-symbol counters without the network.
//
//   replay_capture data/binance_depth_capture_20261019.jsonl
//
// Exit code 0 only if every checkpoint matched and no book was crossed or had a gap.
#include <cstdio>
#include <map>
#include <string>

#include "market/DepthCapture.h"
#include "market/DepthParser.h"
#include "market/DepthSync.h"

using namespace hft_system;

int main(int    argc,
         char** argv)
{
    if (argc < 2)
    {
        std::fprintf(stderr, "usage: replay_capture CAPTURE.jsonl\n");
        return 2;
    }
    const auto                       records = load_capture(argv[1]);
    std::map<std::string, DepthSync> syncs;
    DepthParser                      parser;
    DepthUpdate                      update;
    uint64_t                         frames = 0, errors = 0;
    for (const auto& r : records)
    {
        if (r.is_snapshot)
        {
            auto          it = syncs.try_emplace(r.symbol, r.symbol, /*history_limit=*/3000)
                                   .first;  // same as the live tool
            DepthSnapshot snapshot;
            if (!parser.parse_snapshot(r.text, r.symbol, snapshot))
            {
                ++errors;
                continue;
            }
            if (r.purpose == SnapshotPurpose::Sync)
            {
                it->second.on_snapshot(snapshot);
            }
            else
            {
                it->second.begin_checkpoint(snapshot, r.depth);
            }
            continue;
        }
        ++frames;
        const ParseResult result = parser.parse(r.text, update);
        if (result == ParseResult::Error)
        {
            ++errors;
        }
        if (result != ParseResult::Update)
        {
            continue;
        }
        auto it = syncs.try_emplace(update.symbol, update.symbol, 3000).first;
        it->second.on_update(update);
    }

    uint64_t compared = 0, matched = 0, bad = 0;
    std::printf("frames=%llu parse_errors=%llu\n",
                (unsigned long long) frames,
                (unsigned long long) errors);
    std::printf("  %-10s %9s %9s %6s %6s %7s %5s %8s %8s %8s %7s %16s\n",
                "symbol",
                "received",
                "applied",
                "bufdrp",
                "gaps",
                "resyncs",
                "cross",
                "cp_cmp",
                "cp_match",
                "cp_mism",
                "cp_skip",
                "book_checksum");
    for (const auto& [symbol, sync] : syncs)
    {
        const auto& s = sync.stats();
        std::printf("  %-10s %9llu %9llu %6llu %6llu %7llu %5llu %8llu %8llu %8llu %7llu %016llx\n",
                    symbol.c_str(),
                    (unsigned long long) s.updates_received,
                    (unsigned long long) s.updates_applied,
                    (unsigned long long) s.buffered_dropped,
                    (unsigned long long) s.gaps,
                    (unsigned long long) s.resyncs(),
                    (unsigned long long) s.crossed_books,
                    (unsigned long long) s.checkpoints_compared,
                    (unsigned long long) s.checkpoints_matched,
                    (unsigned long long) s.checkpoints_mismatched,
                    (unsigned long long) s.checkpoints_skipped,
                    (unsigned long long) sync.book().checksum());
        if (!s.last_mismatch.empty())
        {
            std::printf("    last mismatch: %s\n", s.last_mismatch.c_str());
        }
        compared += s.checkpoints_compared;
        matched  += s.checkpoints_matched;
        bad      += s.checkpoints_mismatched + s.crossed_books + s.gaps;
    }
    std::printf("TOTAL checkpoints_compared=%llu matched=%llu\n",
                (unsigned long long) compared,
                (unsigned long long) matched);
    return (bad == 0 && errors == 0 && matched == compared) ? 0 : 1;
}
