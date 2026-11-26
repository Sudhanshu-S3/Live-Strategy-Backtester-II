#include "gtest/gtest.h"
#include "live/broker/CostModel.h"

using namespace hft_system::live;

namespace
{
    // Rates chosen to be round numbers so the expected charges below can be computed by
    // hand and checked by eye. These are NOT the real Groww rates; the point of these
    // tests is that the arithmetic is right, not that the figures are current.
    CostConfig simple_rates()
    {
        CostConfig c;
        c.brokerage_delivery       = Rate::parse_percent("0.1").value();    // 0.1%
        c.stt_rate                 = Rate::parse_percent("0.1").value();    // 0.1%, both sides
        c.exchange_txn_rate        = Rate::parse_percent("0.01").value();   // 0.01%
        c.sebi_fee_rate            = Rate::parse_percent("0.001").value();  // 0.001%
        c.stamp_duty_rate          = Rate::parse_percent("0.015").value();  // 0.015%, buy only
        c.gst_rate                 = Rate::parse_percent("18").value();     // 18%
        c.dp_charge_per_sell_scrip = Paise::parse_rupees("13.50").value();
        return c;
    }

    // Everything zero, so a single charge can be isolated.
    CostConfig no_charges()
    {
        CostConfig c;
        c.brokerage_delivery       = Rate::zero();
        c.stt_rate                 = Rate::zero();
        c.exchange_txn_rate        = Rate::zero();
        c.sebi_fee_rate            = Rate::zero();
        c.stamp_duty_rate          = Rate::zero();
        c.gst_rate                 = Rate::zero();
        c.dp_charge_per_sell_scrip = Paise::zero();
        return c;
    }
}  // namespace

// --- turnover and the basics -------------------------------------------------

TEST(CostModelTest,
     ComputesTurnoverAsPriceTimesQuantity)
{
    CostModel model(no_charges());
    auto      r = model.compute(Side::BUY, Paise::parse_rupees("142.55").value(), 7);
    ASSERT_TRUE(r.is_ok()) << r.error().describe();
    EXPECT_EQ(r.value().turnover.to_string(), "997.85");
    EXPECT_EQ(r.value().total_charges().raw(), 0);
    EXPECT_EQ(r.value().net_debit_for_buy().to_string(), "997.85");
}

TEST(CostModelTest,
     AZeroQuantityOrderCostsNothingAtAll)
{
    // Including the flat DP charge: an order that does not exist cannot incur a fee.
    CostModel model(simple_rates());
    for (Side side : {Side::BUY, Side::SELL})
    {
        auto r = model.compute(side, Paise::parse_rupees("100.00").value(), 0);
        ASSERT_TRUE(r.is_ok());
        EXPECT_EQ(r.value().turnover.raw(), 0) << to_string(side);
        EXPECT_EQ(r.value().total_charges().raw(), 0) << to_string(side);
        EXPECT_EQ(r.value().dp_charge.raw(), 0) << to_string(side);
    }
}

TEST(CostModelTest,
     RejectsNonsenseInputs)
{
    CostModel model(simple_rates());
    EXPECT_EQ(model.compute(Side::BUY, Paise::parse_rupees("100.00").value(), -1).error().code,
              ErrorCode::INVALID_REQUEST);
    EXPECT_EQ(model.compute(Side::BUY, Paise::zero(), 1).error().code, ErrorCode::INVALID_REQUEST);
    EXPECT_EQ(model.compute(Side::BUY, Paise(-100), 1).error().code, ErrorCode::INVALID_REQUEST);
}

TEST(CostModelTest,
     TotalChargesAreNeverNegative)
{
    CostModel model(simple_rates());
    for (std::int64_t qty : {1LL, 7LL, 100LL})
    {
        for (Side side : {Side::BUY, Side::SELL})
        {
            auto r = model.compute(side, Paise::parse_rupees("142.55").value(), qty);
            ASSERT_TRUE(r.is_ok());
            EXPECT_FALSE(r.value().total_charges().is_negative());
        }
    }
}

// --- each charge in isolation -------------------------------------------------

TEST(CostModelTest,
     ChargesBrokerageOnTurnover)
{
    CostConfig c         = no_charges();
    c.brokerage_delivery = Rate::parse_percent("0.1").value();
    CostModel model(c);

    // 0.1% of 1000.00 = 1.00
    auto r = model.compute(Side::BUY, Paise::parse_rupees("100.00").value(), 10);
    ASSERT_TRUE(r.is_ok());
    EXPECT_EQ(r.value().brokerage.to_string(), "1.00");
    EXPECT_EQ(r.value().total_charges().to_string(), "1.00");
}

// "0.1% or a flat ₹20 per order, whichever is lower."
TEST(CostModelTest,
     AppliesTheBrokerageCapWhenThePercentageExceedsIt)
{
    CostConfig c              = no_charges();
    c.brokerage_delivery      = Rate::parse_percent("0.1").value();
    c.brokerage_max_per_order = Paise::parse_rupees("20.00").value();
    CostModel model(c);

    // 0.1% of 100000.00 would be 100.00, so the cap binds.
    auto capped = model.compute(Side::BUY, Paise::parse_rupees("1000.00").value(), 100);
    ASSERT_TRUE(capped.is_ok());
    EXPECT_EQ(capped.value().brokerage.to_string(), "20.00");

    // 0.1% of 1000.00 is 1.00, well under the cap, so the percentage applies.
    auto uncapped = model.compute(Side::BUY, Paise::parse_rupees("100.00").value(), 10);
    ASSERT_TRUE(uncapped.is_ok());
    EXPECT_EQ(uncapped.value().brokerage.to_string(), "1.00");
}

TEST(CostModelTest,
     WithoutACapBrokerageIsAPurePercentage)
{
    CostConfig c         = no_charges();
    c.brokerage_delivery = Rate::parse_percent("0.1").value();
    ASSERT_FALSE(c.brokerage_max_per_order.has_value());
    CostModel model(c);

    auto r = model.compute(Side::BUY, Paise::parse_rupees("1000.00").value(), 100);
    ASSERT_TRUE(r.is_ok());
    EXPECT_EQ(r.value().brokerage.to_string(), "100.00");
}

// STT is charged on both sides for delivery equity.
TEST(CostModelTest,
     ChargesSttOnBothBuyAndSell)
{
    CostConfig c = no_charges();
    c.stt_rate   = Rate::parse_percent("0.1").value();
    CostModel model(c);

    const Paise price = Paise::parse_rupees("100.00").value();
    auto        buy   = model.compute(Side::BUY, price, 10);
    auto        sell  = model.compute(Side::SELL, price, 10);
    ASSERT_TRUE(buy.is_ok());
    ASSERT_TRUE(sell.is_ok());
    EXPECT_EQ(buy.value().stt.to_string(), "1.00");
    EXPECT_EQ(sell.value().stt.to_string(), "1.00");
}

// Stamp duty is a purchase-side levy only.
TEST(CostModelTest,
     ChargesStampDutyOnBuysOnly)
{
    CostConfig c      = no_charges();
    c.stamp_duty_rate = Rate::parse_percent("0.015").value();
    CostModel model(c);

    const Paise price = Paise::parse_rupees("100.00").value();
    auto        buy   = model.compute(Side::BUY, price, 10);  // 0.015% of 1000 = 0.15
    auto        sell  = model.compute(Side::SELL, price, 10);
    ASSERT_TRUE(buy.is_ok());
    ASSERT_TRUE(sell.is_ok());
    EXPECT_EQ(buy.value().stamp_duty.to_string(), "0.15");
    EXPECT_EQ(sell.value().stamp_duty.raw(), 0);
}

// The depository charge is flat per scrip, sell side only, and does not scale with size.
TEST(CostModelTest,
     ChargesTheDpFeeOnSellsOnlyAndFlat)
{
    CostConfig c               = no_charges();
    c.dp_charge_per_sell_scrip = Paise::parse_rupees("13.50").value();
    CostModel model(c);

    const Paise price = Paise::parse_rupees("100.00").value();
    auto        buy   = model.compute(Side::BUY, price, 10);
    ASSERT_TRUE(buy.is_ok());
    EXPECT_EQ(buy.value().dp_charge.raw(), 0);

    for (std::int64_t qty : {1LL, 10LL, 500LL})
    {
        auto sell = model.compute(Side::SELL, price, qty);
        ASSERT_TRUE(sell.is_ok());
        EXPECT_EQ(sell.value().dp_charge.to_string(), "13.50") << "quantity " << qty;
    }
}

// --- GST, and what it does and does not apply to -----------------------------

// GST is on the service charges (brokerage + exchange + SEBI), NOT on STT or stamp duty,
// which are taxes in their own right. Getting this wrong inflates or deflates every
// cost estimate, so it is tested directly rather than only via a total.
TEST(CostModelTest,
     AppliesGstToBrokerageExchangeAndSebiOnly)
{
    CostConfig c         = no_charges();
    c.brokerage_delivery = Rate::parse_percent("0.1").value();    // 1.00 on 1000
    c.exchange_txn_rate  = Rate::parse_percent("0.01").value();   // 0.10 on 1000
    c.sebi_fee_rate      = Rate::parse_percent("0.001").value();  // 0.01 on 1000
    c.stt_rate           = Rate::parse_percent("0.1").value();    // 1.00, must NOT be taxed
    c.stamp_duty_rate    = Rate::parse_percent("0.015").value();  // 0.15, must NOT be taxed
    c.gst_rate           = Rate::parse_percent("18").value();
    CostModel model(c);

    auto r = model.compute(Side::BUY, Paise::parse_rupees("100.00").value(), 10);
    ASSERT_TRUE(r.is_ok());

    EXPECT_EQ(r.value().brokerage.to_string(), "1.00");
    EXPECT_EQ(r.value().exchange_txn.to_string(), "0.10");
    EXPECT_EQ(r.value().sebi_fee.to_string(), "0.01");

    // GST base is 1.00 + 0.10 + 0.01 = 1.11; 18% of that is 0.1998, rounded up to 0.20.
    EXPECT_EQ(r.value().gst.to_string(), "0.20");

    // A naive implementation taxing everything would have used a base of 2.26 and
    // produced 0.41, so this assertion is what distinguishes the two.
    EXPECT_NE(r.value().gst.to_string(), "0.41");
}

TEST(CostModelTest,
     ChargesNoGstWhenThereAreNoServiceCharges)
{
    CostConfig c = no_charges();
    c.stt_rate   = Rate::parse_percent("0.1").value();
    c.gst_rate   = Rate::parse_percent("18").value();
    CostModel model(c);

    auto r = model.compute(Side::BUY, Paise::parse_rupees("100.00").value(), 10);
    ASSERT_TRUE(r.is_ok());
    EXPECT_EQ(r.value().gst.raw(), 0);
}

// --- a full hand-computed order ----------------------------------------------

// One order, every charge active, each line computed by hand:
//   price 100.00, quantity 10, turnover 1000.00
//   brokerage    0.1%   of 1000.00 = 1.00
//   stt          0.1%   of 1000.00 = 1.00
//   exchange     0.01%  of 1000.00 = 0.10
//   sebi         0.001% of 1000.00 = 0.01
//   stamp duty   0.015% of 1000.00 = 0.15   (buy only)
//   gst          18% of (1.00+0.10+0.01) = 0.1998 -> 0.20 rounded up
//   dp           0.00                         (buy)
//   total charges = 1.00+1.00+0.10+0.01+0.15+0.20 = 2.46
TEST(CostModelTest,
     AFullBuyOrderMatchesTheHandComputedBreakdown)
{
    CostModel model(simple_rates());
    auto      r = model.compute(Side::BUY, Paise::parse_rupees("100.00").value(), 10);
    ASSERT_TRUE(r.is_ok()) << r.error().describe();
    const CostBreakdown& b = r.value();

    EXPECT_EQ(b.turnover.to_string(), "1000.00");
    EXPECT_EQ(b.brokerage.to_string(), "1.00");
    EXPECT_EQ(b.stt.to_string(), "1.00");
    EXPECT_EQ(b.exchange_txn.to_string(), "0.10");
    EXPECT_EQ(b.sebi_fee.to_string(), "0.01");
    EXPECT_EQ(b.stamp_duty.to_string(), "0.15");
    EXPECT_EQ(b.gst.to_string(), "0.20");
    EXPECT_EQ(b.dp_charge.to_string(), "0.00");
    EXPECT_EQ(b.total_charges().to_string(), "2.46");
    EXPECT_EQ(b.net_debit_for_buy().to_string(), "1002.46");
}

// The same order sold: no stamp duty, but a flat 13.50 depository charge.
//   total charges = 1.00+1.00+0.10+0.01+0.20+13.50 = 15.81
TEST(CostModelTest,
     AFullSellOrderMatchesTheHandComputedBreakdown)
{
    CostModel model(simple_rates());
    auto      r = model.compute(Side::SELL, Paise::parse_rupees("100.00").value(), 10);
    ASSERT_TRUE(r.is_ok()) << r.error().describe();
    const CostBreakdown& b = r.value();

    EXPECT_EQ(b.stamp_duty.to_string(), "0.00");
    EXPECT_EQ(b.dp_charge.to_string(), "13.50");
    EXPECT_EQ(b.total_charges().to_string(), "15.81");
    EXPECT_EQ(b.net_credit_for_sell().to_string(), "984.19");
}

// On a ₹1000 account the flat DP charge dominates everything else on the sell side.
// Worth asserting explicitly, because it is the reason round trips are expensive here.
TEST(CostModelTest,
     SellingCostsMoreThanBuyingBecauseOfTheFlatDpCharge)
{
    CostModel   model(simple_rates());
    const Paise price = Paise::parse_rupees("100.00").value();
    auto        buy   = model.compute(Side::BUY, price, 10);
    auto        sell  = model.compute(Side::SELL, price, 10);
    ASSERT_TRUE(buy.is_ok());
    ASSERT_TRUE(sell.is_ok());
    EXPECT_GT(sell.value().total_charges().raw(), buy.value().total_charges().raw());
}

TEST(CostBreakdownTest,
     DescribesEveryLine)
{
    CostModel model(simple_rates());
    auto      r = model.compute(Side::SELL, Paise::parse_rupees("100.00").value(), 10);
    ASSERT_TRUE(r.is_ok());
    const std::string text = r.value().describe();
    for (const char* needle : {"turnover",
                               "brokerage",
                               "stt",
                               "exchange",
                               "sebi",
                               "stamp",
                               "gst",
                               "dp",
                               "total_charges"})
    {
        EXPECT_NE(text.find(needle), std::string::npos)
            << "missing '" << needle << "' in: " << text;
    }
}

// --- rounding direction ------------------------------------------------------

// Charges round up, so the bot's estimate is never below what the broker debits. A
// CashGuard working from an optimistic estimate would approve an order that overdraws.
TEST(CostModelTest,
     RoundsChargesUpSoEstimatesAreNeverTooLow)
{
    CostConfig c        = no_charges();
    c.exchange_txn_rate = Rate::parse_percent("0.00325").value();
    CostModel model(c);

    // 0.00325% of 1000.00 = 3.25 paise, which is not a whole paisa.
    auto r = model.compute(Side::BUY, Paise::parse_rupees("100.00").value(), 10);
    ASSERT_TRUE(r.is_ok());
    EXPECT_EQ(r.value().exchange_txn.raw(), 4);  // 3.25 rounded up, not down to 3
}

// --- sizing ------------------------------------------------------------------

TEST(SizingTest,
     NeverReturnsAQuantityThatBreachesTheBudget)
{
    CostModel   model(simple_rates());
    const Paise budget = Paise::parse_rupees("1000.00").value();

    for (const char* price_text : {"1.00", "9.99", "37.45", "100.00", "142.55", "333.33", "999.99"})
    {
        const Paise price = Paise::parse_rupees(price_text).value();
        auto        qty   = model.max_affordable_buy_quantity(price, budget);
        ASSERT_TRUE(qty.is_ok()) << price_text;

        auto cost = model.compute(Side::BUY, price, qty.value());
        ASSERT_TRUE(cost.is_ok()) << price_text;
        EXPECT_LE(cost.value().net_debit_for_buy().raw(), budget.raw())
            << "price " << price_text << " quantity " << qty.value();
    }
}

// The returned quantity must be the largest affordable one, not merely an affordable one.
TEST(SizingTest,
     ReturnsTheLargestAffordableQuantity)
{
    CostModel   model(simple_rates());
    const Paise budget = Paise::parse_rupees("1000.00").value();

    for (const char* price_text : {"1.00", "9.99", "37.45", "100.00", "142.55", "333.33"})
    {
        const Paise price = Paise::parse_rupees(price_text).value();
        auto        qty   = model.max_affordable_buy_quantity(price, budget);
        ASSERT_TRUE(qty.is_ok());

        auto one_more = model.compute(Side::BUY, price, qty.value() + 1);
        ASSERT_TRUE(one_more.is_ok());
        EXPECT_GT(one_more.value().net_debit_for_buy().raw(), budget.raw())
            << "price " << price_text << ": " << (qty.value() + 1) << " should not have fitted";
    }
}

// This is the case that a naive budget/price calculation gets wrong: the charges push
// the last share out of reach.
TEST(SizingTest,
     AccountsForChargesNotJustTurnover)
{
    CostModel   model(simple_rates());
    const Paise budget = Paise::parse_rupees("1000.00").value();
    const Paise price  = Paise::parse_rupees("100.00").value();

    // Turnover alone would allow 10 shares (exactly 1000.00), but charges of 2.46 mean
    // only 9 fit.
    auto qty = model.max_affordable_buy_quantity(price, budget);
    ASSERT_TRUE(qty.is_ok());
    EXPECT_EQ(qty.value(), 9);
}

TEST(SizingTest,
     ReturnsZeroWhenNotEvenOneShareFits)
{
    CostModel model(simple_rates());
    auto      qty = model.max_affordable_buy_quantity(Paise::parse_rupees("5000.00").value(),
                                                      Paise::parse_rupees("1000.00").value());
    ASSERT_TRUE(qty.is_ok());
    EXPECT_EQ(qty.value(), 0);
}

TEST(SizingTest,
     ReturnsZeroForAZeroBudget)
{
    CostModel model(simple_rates());
    auto      qty =
        model.max_affordable_buy_quantity(Paise::parse_rupees("100.00").value(), Paise::zero());
    ASSERT_TRUE(qty.is_ok());
    EXPECT_EQ(qty.value(), 0);
}

TEST(SizingTest,
     RejectsNonsenseInputs)
{
    CostModel model(simple_rates());
    EXPECT_TRUE(model.max_affordable_buy_quantity(Paise::zero(), Paise(1000)).is_err());
    EXPECT_TRUE(model.max_affordable_buy_quantity(Paise(100), Paise(-1)).is_err());
}

TEST(SizingTest,
     WorksWithNoChargesAtAll)
{
    CostModel model(no_charges());
    auto      qty = model.max_affordable_buy_quantity(Paise::parse_rupees("100.00").value(),
                                                      Paise::parse_rupees("1000.00").value());
    ASSERT_TRUE(qty.is_ok());
    EXPECT_EQ(qty.value(), 10);  // exactly 1000.00, nothing added
}
