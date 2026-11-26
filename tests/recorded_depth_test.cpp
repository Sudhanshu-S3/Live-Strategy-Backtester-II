#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "market/DepthCapture.h"
#include "market/DepthParser.h"
#include "market/DepthSync.h"

using namespace hft_system;

// tests/data/binance_depth_fixture.jsonl is an excerpt of a live capture
// (data/binance_depth_capture_*.jsonl, recorded by tools/live_book_verify): every frame and REST
// snapshot of one symbol, from the start of the capture through its third REST checkpoint. It was
// cut with
//   python3 -I bench/extract_fixture.py <capture> LTCUSDT 3 >
//   tests/data/binance_depth_fixture.jsonl
// Replaying it through DepthSync (the code the live handler runs) must reproduce every checkpoint
// the live run recorded: an independent REST snapshot, brought forward with the recorded diffs,
// equals the book built from the stream. Both parsers must end with exactly the same book.
TEST(RecordedDepthTest,
     RecordedStreamMatchesEveryRecordedRestCheckpoint)
{
    const auto records =
        load_capture(std::string(PROJECT_SOURCE_DIR) + "/tests/data/binance_depth_fixture.jsonl");
    ASSERT_FALSE(records.empty());
    std::string symbol;
    for (const auto& r : records)
    {
        if (r.is_snapshot)
        {
            symbol = r.symbol;
            break;
        }
    }
    ASSERT_FALSE(symbol.empty());

    uint64_t checksums[2] = {0, 0};
    for (int fast = 0; fast < 2; ++fast)
    {
        DepthSync   sync(symbol, /*history_limit=*/5000);
        DepthParser parser;
        DepthUpdate update;
        size_t      frames = 0;
        for (const auto& r : records)
        {
            if (r.is_snapshot)
            {
                DepthSnapshot snapshot;
                std::string   error;
                ASSERT_TRUE(parser.parse_snapshot(r.text, r.symbol, snapshot, &error)) << error;
                if (r.purpose == SnapshotPurpose::Sync)
                {
                    sync.on_snapshot(snapshot);
                }
                else
                {
                    sync.begin_checkpoint(snapshot, r.depth);
                }
                continue;
            }
            const ParseResult result =
                fast ? parser.parse(r.text, update) : parse_depth_update_naive(r.text, update);
            ASSERT_NE(result, ParseResult::Error) << r.text.substr(0, 200);
            if (result == ParseResult::Update && update.symbol == symbol)
            {
                sync.on_update(update);
                ++frames;
            }
        }
        const auto& s = sync.stats();
        EXPECT_GT(frames, 100u);
        EXPECT_EQ(sync.state(), DepthSync::State::Synced);
        EXPECT_GE(s.checkpoints_compared, 3u);
        EXPECT_EQ(s.checkpoints_matched, s.checkpoints_compared) << s.last_mismatch;
        EXPECT_EQ(s.checkpoints_skipped, 0u) << s.last_skip_reason;
        EXPECT_EQ(s.gaps, 0u);
        EXPECT_EQ(s.crossed_books, 0u);
        checksums[fast] = sync.book().checksum();
    }
    EXPECT_EQ(checksums[0], checksums[1]) << "naive and fast parsers built different books";
}
