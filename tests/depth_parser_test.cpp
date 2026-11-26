#include <gtest/gtest.h>

#include <string>

#include "market/DepthParser.h"

using namespace hft_system;

// Example payload from Binance's "Diff. Depth Stream" documentation.
static const std::string kDocExample =
    R"({"e":"depthUpdate","E":1672515782136,"s":"BNBBTC","U":157,"u":160,"b":[["0.0024","10"]],"a":[["0.0026","100"]]})";

// Several levels per side, including qty "0.00000000" (a deletion in a diff).
static const std::string kMultiLevel =
    R"({"e":"depthUpdate","E":1760891234567,"s":"BTCUSDT","U":101642264129,"u":101642264140,)"
    R"("b":[["82024.87000000","3.01479000"],["82024.86000000","0.00000000"]],)"
    R"("a":[["82024.88000000","10.19935000"],["82025.00000000","0.50000000"],["82026.00000000","0.00000000"]]})";

TEST(DepthParserTest,
     ParsesDocumentedDiffDepthExample)
{
    DepthUpdate u;
    std::string error;
    ASSERT_EQ(parse_depth_update_naive(kDocExample, u, &error), ParseResult::Update) << error;
    EXPECT_EQ(u.symbol, "BNBBTC");
    EXPECT_EQ(u.event_time_ms, 1672515782136);
    EXPECT_EQ(u.first_update_id, 157u);
    EXPECT_EQ(u.last_update_id, 160u);
    ASSERT_EQ(u.bids.size(), 1u);
    EXPECT_DOUBLE_EQ(u.bids[0].price, 0.0024);
    EXPECT_DOUBLE_EQ(u.bids[0].quantity, 10.0);
    ASSERT_EQ(u.asks.size(), 1u);
    EXPECT_DOUBLE_EQ(u.asks[0].price, 0.0026);
    EXPECT_DOUBLE_EQ(u.asks[0].quantity, 100.0);
}

TEST(DepthParserTest,
     ReadsBothPriceAndQuantityOfEveryLevel)
{
    DepthUpdate u;
    std::string error;
    ASSERT_EQ(parse_depth_update_naive(kMultiLevel, u, &error), ParseResult::Update) << error;
    EXPECT_EQ(u.first_update_id, 101642264129u);
    EXPECT_EQ(u.last_update_id, 101642264140u);
    ASSERT_EQ(u.bids.size(), 2u);
    EXPECT_DOUBLE_EQ(u.bids[0].price, 82024.87);
    EXPECT_DOUBLE_EQ(u.bids[0].quantity, 3.01479);
    EXPECT_DOUBLE_EQ(u.bids[1].price, 82024.86);
    EXPECT_DOUBLE_EQ(u.bids[1].quantity, 0.0);  // the parser keeps deletions; the book applies them
    ASSERT_EQ(u.asks.size(), 3u);
    EXPECT_DOUBLE_EQ(u.asks[2].price, 82026.0);
    EXPECT_DOUBLE_EQ(u.asks[2].quantity, 0.0);
}

TEST(DepthParserTest,
     RecognisesSubscriptionAckAndOtherMessages)
{
    DepthUpdate u;
    EXPECT_EQ(parse_depth_update_naive(R"({"result":null,"id":1})", u), ParseResult::Ack);
    EXPECT_EQ(parse_depth_update_naive(R"({"e":"trade","E":1,"s":"BTCUSDT"})", u),
              ParseResult::Other);
    EXPECT_EQ(parse_depth_update_naive(
                  R"({"e":"depthUpdate","E":1,"s":"X","U":1,"u":2,"b":[["1"]],"a":[]})", u),
              ParseResult::Error);  // a level must have both price and quantity
    EXPECT_EQ(parse_depth_update_naive("not json", u), ParseResult::Error);
}
