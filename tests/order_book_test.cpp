#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <memory>
#include <string>
#include <vector>

#include "core/EventBus.h"
#include "core/Log.h"
#include "data/WebSocketDataHandler.h"
#include "events/Event.h"
#include "market/DepthParser.h"
#include "market/DepthSync.h"
#include "market/LocalOrderBook.h"

using namespace hft_system;

namespace
{
    using Levels = std::vector<PriceLevel>;

    DepthUpdate diff(uint64_t first,
                     uint64_t last,
                     Levels   bids,
                     Levels   asks)
    {
        DepthUpdate u;
        u.symbol          = "BTCUSDT";
        u.first_update_id = first;
        u.last_update_id  = last;
        u.bids            = std::move(bids);
        u.asks            = std::move(asks);
        return u;
    }

    DepthSnapshot snapshot(uint64_t last_update_id,
                           Levels   bids,
                           Levels   asks)
    {
        DepthSnapshot s;
        s.symbol         = "BTCUSDT";
        s.last_update_id = last_update_id;
        s.bids           = std::move(bids);
        s.asks           = std::move(asks);
        return s;
    }

    Levels top_bids(const LocalOrderBook& book,
                    size_t                n = 100)
    {
        Levels b, a;
        book.top_levels(n, b, a);
        return b;
    }

    Levels top_asks(const LocalOrderBook& book,
                    size_t                n = 100)
    {
        Levels b, a;
        book.top_levels(n, b, a);
        return a;
    }

    MATCHER_P(LevelsAre,
              expected,
              "")
    {
        if (arg.size() != expected.size())
        {
            return false;
        }
        for (size_t i = 0; i < arg.size(); ++i)
        {
            if (arg[i].price != expected[i].price || arg[i].quantity != expected[i].quantity)
            {
                return false;
            }
        }
        return true;
    }

    // A synced DepthSync: snapshot at 100, then events [101..105], [106..110] applied.
    DepthSync synced_book()
    {
        DepthSync sync("BTCUSDT", /*history_limit=*/100);
        sync.on_update(diff(98,
                            101,
                            {
                                {99.0, 7.0}
        },
                            {}));
        EXPECT_TRUE(sync.take_snapshot_request());
        sync.on_snapshot(snapshot(100,
                                  {
                                      {100.0, 1.0},
                                      { 99.0, 2.0},
                                      { 98.0, 3.0}
        },
                                  {{101.0, 1.5}, {102.0, 2.5}}));
        sync.on_update(diff(102,
                            105,
                            {
                                {100.0, 4.0}
        },
                            {{103.0, 1.0}}));
        sync.on_update(diff(106,
                            110,
                            {
        },
                            {{101.0, 0.5}}));
        return sync;
    }
}  // namespace

// (a) a diff stream applied to a snapshot gives the expected book
TEST(LocalOrderBookTest,
     DiffsAppliedToSnapshotGiveExpectedBook)
{
    LocalOrderBook book;
    book.load_snapshot(snapshot(100,
                                {
                                    {100.0, 1.0},
                                    { 99.0, 2.0}
    },
                                {{101.0, 1.5}, {102.0, 2.5}}));
    book.apply(diff(101,
                    103,
                    {
                        {100.0,  3.0},
                        { 99.5, 0.25}
    },
                    {{101.0, 1.0}}));  // change, insert, change
    book.apply(diff(104,
                    107,
                    {
                        {98.0, 5.0}
    },
                    {{100.5, 0.75}, {102.0, 0.0}}));  // insert, insert at top, delete

    EXPECT_EQ(book.last_update_id(), 107u);
    EXPECT_THAT(top_bids(book),
                LevelsAre(Levels{
                    {100.0,  3.0},
                    { 99.5, 0.25},
                    { 99.0,  2.0},
                    { 98.0,  5.0}
    }));
    EXPECT_THAT(top_asks(book),
                LevelsAre(Levels{
                    {100.5, 0.75},
                    {101.0,  1.0}
    }));
    EXPECT_EQ(book.best_bid()->price, 100.0);
    EXPECT_EQ(book.best_ask()->price, 100.5);
}

// (c) quantity 0 deletes a level; deleting an unknown level changes nothing
TEST(LocalOrderBookTest,
     ZeroQuantityDeletesLevel)
{
    LocalOrderBook book;
    book.load_snapshot(snapshot(10,
                                {
                                    {100.0, 1.0},
                                    { 99.0, 2.0}
    },
                                {{101.0, 1.0}}));
    const uint64_t before = book.checksum();

    book.apply(diff(11,
                    11,
                    {
                        {97.0, 0.0}
    },
                    {}));  // not in the book
    EXPECT_THAT(top_bids(book),
                LevelsAre(Levels{
                    {100.0, 1.0},
                    { 99.0, 2.0}
    }));
    EXPECT_NE(book.checksum(), before);  // only the update id changed

    book.apply(diff(12,
                    12,
                    {
                        {100.0, 0.0}
    },
                    {{101.0, 0.0}}));  // remove both bests
    EXPECT_THAT(top_bids(book),
                LevelsAre(Levels{
                    {99.0, 2.0}
    }));
    EXPECT_TRUE(top_asks(book).empty());
    EXPECT_EQ(book.best_bid()->price, 99.0);
    EXPECT_FALSE(book.best_ask().has_value());
}

TEST(DepthSyncTest,
     BuffersUntilSnapshotThenAppliesTheStraddlingEvent)
{
    DepthSync sync("BTCUSDT");
    EXPECT_FALSE(
        sync.take_snapshot_request());  // docs: fetch only after the first event is buffered
    EXPECT_FALSE(sync.on_update(diff(95,
                                     98,
                                     {
                                         {97.0, 1.0}
    },
                                     {})));
    EXPECT_FALSE(sync.on_update(diff(99,
                                     101,
                                     {
                                         {99.0, 7.0}
    },
                                     {})));
    EXPECT_FALSE(sync.on_update(diff(102,
                                     104,
                                     {
                                         {100.0, 4.0}
    },
                                     {})));
    EXPECT_TRUE(sync.take_snapshot_request());
    EXPECT_FALSE(sync.take_snapshot_request());  // once per needed snapshot
    EXPECT_EQ(sync.state(), DepthSync::State::AwaitingSnapshot);

    // Snapshot at 100: [95..98] is dropped (u <= 100); [99..101] contains 101 = 100+1 and is
    // applied.
    sync.on_snapshot(snapshot(100,
                              {
                                  {100.0, 1.0},
                                  { 99.0, 2.0}
    },
                              {{101.0, 1.5}}));
    ASSERT_EQ(sync.state(), DepthSync::State::Synced);
    EXPECT_EQ(sync.book().last_update_id(), 104u);
    EXPECT_THAT(top_bids(sync.book()),
                LevelsAre(Levels{
                    {100.0, 4.0},
                    { 99.0, 7.0}
    }));
    EXPECT_EQ(sync.stats().syncs, 1u);
    EXPECT_EQ(sync.stats().updates_applied, 2u);

    // Stale events (u <= book id) are ignored.
    EXPECT_FALSE(sync.on_update(diff(103,
                                     104,
                                     {
                                         {100.0, 9.0}
    },
                                     {})));
    EXPECT_EQ(sync.stats().stale_dropped, 1u);
    EXPECT_EQ(top_bids(sync.book())[0].quantity, 4.0);
}

TEST(DepthSyncTest,
     SnapshotOlderThanFirstBufferedEventIsRefetched)
{
    DepthSync sync("BTCUSDT");
    sync.on_update(diff(200,
                        205,
                        {
                            {100.0, 1.0}
    },
                        {}));
    ASSERT_TRUE(sync.take_snapshot_request());
    sync.on_snapshot(snapshot(150,
                              {
                                  {100.0, 2.0}
    },
                              {}));  // 150 < U=200: cannot be bridged
    EXPECT_EQ(sync.state(), DepthSync::State::AwaitingSnapshot);
    EXPECT_EQ(sync.stats().snapshots_too_old, 1u);
    EXPECT_TRUE(sync.take_snapshot_request());

    sync.on_snapshot(snapshot(202,
                              {
                                  {100.0, 2.0}
    },
                              {}));
    EXPECT_EQ(sync.state(), DepthSync::State::Synced);
    EXPECT_EQ(sync.book().last_update_id(), 205u);
}

TEST(DepthSyncTest,
     SnapshotAheadOfTheStreamWaitsForTheNextEvent)
{
    DepthSync sync("BTCUSDT");
    sync.on_update(diff(90,
                        95,
                        {
                            {100.0, 1.0}
    },
                        {}));
    ASSERT_TRUE(sync.take_snapshot_request());
    sync.on_snapshot(snapshot(97,
                              {
                                  {100.0, 2.0}
    },
                              {}));  // newer than everything buffered
    EXPECT_EQ(sync.state(), DepthSync::State::AwaitingSnapshot);
    EXPECT_TRUE(sync.on_update(diff(96,
                                    99,
                                    {
                                        {100.0, 3.0}
    },
                                    {})));  // contains 98 = 97+1
    EXPECT_EQ(sync.state(), DepthSync::State::Synced);
    EXPECT_EQ(sync.book().last_update_id(), 99u);
    EXPECT_EQ(top_bids(sync.book())[0].quantity, 3.0);
}

// (b) an injected sequence gap discards the book and triggers a resync
TEST(DepthSyncTest,
     SequenceGapTriggersResync)
{
    DepthSync sync = synced_book();  // book id 110
    ASSERT_EQ(sync.state(), DepthSync::State::Synced);
    ASSERT_FALSE(sync.take_snapshot_request());

    // Next event should start at 111; it starts at 115, so 111..114 were missed.
    EXPECT_FALSE(sync.on_update(diff(115,
                                     120,
                                     {
                                         {100.0, 9.0}
    },
                                     {})));
    EXPECT_EQ(sync.stats().gaps, 1u);
    EXPECT_EQ(sync.state(), DepthSync::State::AwaitingSnapshot);
    EXPECT_TRUE(sync.book().empty());  // the stale book is discarded, not patched
    EXPECT_TRUE(sync.take_snapshot_request());

    sync.on_update(diff(121,
                        125,
                        {
                            {99.0, 8.0}
    },
                        {}));
    sync.on_snapshot(snapshot(118,
                              {
                                  {100.0, 5.0},
                                  { 99.0, 1.0}
    },
                              {{101.0, 1.0}}));
    ASSERT_EQ(sync.state(), DepthSync::State::Synced);
    EXPECT_EQ(sync.stats().resyncs(), 1u);
    EXPECT_EQ(sync.book().last_update_id(), 125u);
    EXPECT_THAT(top_bids(sync.book()),
                LevelsAre(Levels{
                    {100.0, 9.0},
                    { 99.0, 8.0}
    }));
}

TEST(DepthSyncTest,
     CheckpointMatchesWhenSnapshotIsBehindOrAheadOfTheBook)
{
    DepthSync sync = synced_book();  // live book id 110; the true book is known at every id

    // Behind: the true book at id 105, i.e. after the event [102..105]. The checkpoint replays
    // [106..110] from history and compares at 110.
    sync.begin_checkpoint(snapshot(105,
                                   {
                                       {100.0, 4.0},
                                       { 99.0, 7.0},
                                       { 98.0, 3.0}
    },
                                   {{101.0, 1.5}, {102.0, 2.5}, {103.0, 1.0}}),
                          20);
    EXPECT_EQ(sync.stats().checkpoints_compared, 1u);
    EXPECT_EQ(sync.stats().checkpoints_matched, 1u) << sync.stats().last_mismatch;

    // Ahead: a snapshot at 112, compared when the live book applies the event containing 113.
    sync.begin_checkpoint(snapshot(112,
                                   {
                                       {100.0, 4.0},
                                       { 99.0, 7.0},
                                       { 98.0, 3.0}
    },
                                   {{101.0, 0.5}, {102.0, 2.5}, {103.0, 1.0}, {104.0, 6.0}}),
                          20);
    EXPECT_EQ(sync.stats().checkpoints_compared, 1u);
    sync.on_update(diff(111,
                        114,
                        {
    },
                        {{104.0, 6.0}}));
    EXPECT_EQ(sync.stats().checkpoints_compared, 2u);
    EXPECT_EQ(sync.stats().checkpoints_matched, 2u) << sync.stats().last_mismatch;
}

TEST(DepthSyncTest,
     CheckpointReportsAMismatch)
{
    DepthSync sync = synced_book();
    // Claims the 99.0 bid holds 6.0 at id 110, but the stream says 7.0.
    sync.begin_checkpoint(snapshot(110,
                                   {
                                       {100.0, 4.0},
                                       { 99.0, 6.0},
                                       { 98.0, 3.0}
    },
                                   {{101.0, 0.5}, {102.0, 2.5}, {103.0, 1.0}}),
                          20);
    EXPECT_EQ(sync.stats().checkpoints_mismatched, 1u);
    EXPECT_NE(sync.stats().last_mismatch.find("bid[1]"), std::string::npos)
        << sync.stats().last_mismatch;
}

TEST(DepthParserTest,
     FastParserMatchesNaiveParser)
{
    const std::vector<std::string> messages = {
        R"({"e":"depthUpdate","E":1672515782136,"s":"BNBBTC","U":157,"u":160,"b":[["0.0024","10"]],"a":[["0.0026","100"]]})",
        R"({"e":"depthUpdate","E":1760891234567,"s":"BTCUSDT","U":101642264129,"u":101642264140,"b":[["82024.87000000","3.01479000"],["82024.86000000","0.00000000"]],"a":[["82024.88000000","10.19935000"]]})",
        R"({"e":"depthUpdate","E":1,"s":"ETHUSDT","U":5,"u":5,"b":[],"a":[["4000.01000000","0.00410000"]]})",
    };
    DepthParser fast;
    for (const auto& m : messages)
    {
        DepthUpdate a, b;
        std::string err;
        ASSERT_EQ(parse_depth_update_naive(m, a, &err), ParseResult::Update) << err;
        ASSERT_EQ(fast.parse(m, b, &err), ParseResult::Update) << err;
        EXPECT_EQ(a.symbol, b.symbol);
        EXPECT_EQ(a.event_time_ms, b.event_time_ms);
        EXPECT_EQ(a.first_update_id, b.first_update_id);
        EXPECT_EQ(a.last_update_id, b.last_update_id);
        EXPECT_THAT(b.bids, LevelsAre(a.bids));
        EXPECT_THAT(b.asks, LevelsAre(a.asks));
    }
    DepthUpdate u;
    EXPECT_EQ(fast.parse(R"({"result":null,"id":1})", u), ParseResult::Ack);
    EXPECT_EQ(fast.parse(R"({"e":"trade","E":1})", u), ParseResult::Other);
    EXPECT_EQ(fast.parse("not json", u), ParseResult::Error);
    EXPECT_EQ(fast.parse(R"({"e":"depthUpdate","s":"X","U":1,"u":2,"b":[["1"]],"a":[]})", u),
              ParseResult::Error);
}

TEST(DepthParserTest,
     ParsesRestSnapshot)
{
    DepthParser   parser;
    DepthSnapshot s;
    std::string   err;
    ASSERT_TRUE(parser.parse_snapshot(
        R"({"lastUpdateId":1027024,"bids":[["4.00000000","431.00000000"]],"asks":[["4.00000200","12.00000000"]]})",
        "BNBBTC",
        s,
        &err))
        << err;
    EXPECT_EQ(s.last_update_id, 1027024u);
    EXPECT_THAT(s.bids,
                LevelsAre(Levels{
                    {4.0, 431.0}
    }));
    EXPECT_THAT(s.asks,
                LevelsAre(Levels{
                    {4.000002, 12.0}
    }));
    EXPECT_FALSE(parser.parse_snapshot(R"({"code":-1121,"msg":"Invalid symbol."})", "X", s, &err));
}

// The handler now publishes the top of the real book, not the raw diff.
TEST(WebSocketDataHandlerTest,
     PublishesTopOfTheRealBookAfterEachDiff)
{
    Log::init();
    auto                   bus = std::make_shared<EventBus>();
    std::vector<OrderBook> published;
    bus->subscribe(EventType::ORDER_BOOK,
                   [&](const Event& e)
                   { published.push_back(static_cast<const OrderBookEvent&>(e).book); });

    WebSocketConfig config;
    config.symbol         = "btcusdt";
    config.publish_levels = 2;
    auto handler          = std::make_shared<WebSocketDataHandler>(
        bus,
        config,
        [](const std::string&, int) -> std::string
        { throw std::runtime_error("no network in tests"); });

    handler->handle_message(R"({"result":null,"id":1})");
    handler->handle_message(
        R"({"e":"depthUpdate","E":1,"s":"BTCUSDT","U":99,"u":101,"b":[["100.5","2.0"]],"a":[]})");
    handler->handle_snapshot(
        "BTCUSDT",
        R"({"lastUpdateId":100,"bids":[["100.0","1.0"],["99.0","2.0"]],"asks":[["101.0","3.0"],["102.0","4.0"]]})",
        SnapshotPurpose::Sync,
        0);
    // Delete the best bid (qty 0) and change an ask. A diff-as-book would carry only these 2
    // levels.
    handler->handle_message(
        R"({"e":"depthUpdate","E":2,"s":"BTCUSDT","U":102,"u":102,"b":[["100.5","0.00000000"]],"a":[["102.0","5.0"]]})");

    bus->start();
    bus->stop();                      // drains

    ASSERT_EQ(published.size(), 2u);  // once when synced, once after the deletion
    const OrderBook& book = published.back();
    ASSERT_EQ(book.bids.size(), 2u);
    EXPECT_EQ(book.bids[0].price, 100.0);
    EXPECT_EQ(book.bids[1].price, 99.0);
    ASSERT_EQ(book.asks.size(), 2u);
    EXPECT_EQ(book.asks[0].price, 101.0);
    EXPECT_EQ(book.asks[1].quantity, 5.0);
    auto stats = handler->stats();
    EXPECT_EQ(stats.books.at("BTCUSDT").updates_applied, 2u);
    EXPECT_EQ(stats.order_book_events, 2u);
    Log::shutdown();
}
