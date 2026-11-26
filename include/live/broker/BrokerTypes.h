#ifndef HFT_SYSTEM_LIVE_BROKERTYPES_H
#define HFT_SYSTEM_LIVE_BROKERTYPES_H

#include <cstdint>
#include <string>
#include <vector>

#include "../core/Clock.h"
#include "../core/Money.h"
#include "../core/Result.h"

namespace hft_system::live
{

    // Which side of the trade. Also used by CostModel, for the charges that apply
    // asymmetrically (stamp duty on buys, the depository fee on sells).
    enum class Side
    {
        BUY,
        SELL
    };

    const char* to_string(Side side);

    // --- The fixed trading context ---------------------------------------------
    //
    // Constraint 1 says NSE cash segment, delivery (CNC) only: no F&O, no intraday/MIS,
    // no margin/MTF, no short selling. Constraint 2 says limit orders only, and that
    // market orders must be *impossible to send*.
    //
    // Both are enforced here by leaving the alternatives out of the type system entirely.
    // Each of these enums has exactly one value, so there is no runtime choice to get
    // wrong, no config key that can widen it, and no code path that can express
    // "MARKET", "MIS" or "FNO" at all. A future intraday feature would have to add an
    // enumerator, which is a visible, reviewable change rather than a typo in a JSON file.
    //
    // The wire strings that correspond to these live in one place only: the Groww
    // endpoints header (Session 12). Nothing here assumes what they are.

    enum class Exchange
    {
        NSE
    };

    enum class Segment
    {
        CASH
    };

    enum class Product
    {
        CNC  // delivery
    };

    enum class OrderType
    {
        LIMIT
    };

    enum class Validity
    {
        DAY
    };

    const char* to_string(Exchange exchange);
    const char* to_string(Segment segment);
    const char* to_string(Product product);
    const char* to_string(OrderType type);
    const char* to_string(Validity validity);

    // --- Order lifecycle --------------------------------------------------------

    enum class OrderState
    {
        PENDING,           // accepted by the broker, not yet working at the exchange
        OPEN,              // working, nothing filled
        PARTIALLY_FILLED,  // some quantity filled, the rest still working
        FILLED,            // fully filled
        CANCELLED,         // cancelled, possibly after a partial fill
        REJECTED,          // the broker or exchange refused it
        UNKNOWN            // the broker reported a state we do not recognise: treat as unsafe
    };

    const char* to_string(OrderState state);

    // True once the order can no longer change: nothing more will fill.
    bool is_terminal(OrderState state);

    // --- Account and market data ------------------------------------------------

    struct Funds
    {
        // Cash genuinely available to spend on a new order right now. Which broker field
        // this maps to is decided in the endpoints header, not here.
        // TODO(verify) the exact Groww field, and whether it already excludes funds
        // blocked by working orders.
        Paise available_cash;
    };

    struct Holding
    {
        std::string trading_symbol;

        // Settled quantity, free to sell.
        std::int64_t quantity = 0;

        // Bought but not yet settled (T1). Present in the demat position but not
        // necessarily sellable today. Tracked separately because treating it as settled
        // is how a sell gets rejected at the exchange.
        std::int64_t t1_quantity = 0;

        Paise average_price;

        // Everything the account holds of this scrip, settled or not.
        std::int64_t total_quantity() const
        {
            return quantity + t1_quantity;
        }
    };

    struct PositionSnapshot
    {
        std::string  trading_symbol;
        std::int64_t quantity = 0;
        Paise        average_price;
    };

    // A last traded price together with when it was observed.
    //
    // The timestamp is not optional. The stale-LTP guard cannot exist without it, and a
    // limit price computed from an unknown-age LTP is exactly the uncertainty constraint 7
    // says to refuse. If the broker's quote response turns out not to carry a timestamp,
    // that is a finding to raise, not a field to fill in with "now".
    struct Ltp
    {
        std::string trading_symbol;
        Paise       price;
        Instant     as_of;
    };

    // One completed daily bar. Only completed bars are ever used for signals, so there is
    // no partial-bar representation here by design.
    struct Bar
    {
        IstDate      date;
        Paise        open;
        Paise        high;
        Paise        low;
        Paise        close;
        std::int64_t volume = 0;
    };

    // --- Placing an order -------------------------------------------------------

    // A request to place a single delivery limit order.
    //
    // Note what is absent: there is no order_type field, because the only representable
    // order type is a limit order, and no exchange / segment / product field, because
    // those are fixed by constraint 1. A caller cannot construct a market order, an
    // intraday order or an F&O order from this type. That is the point.
    struct PlaceLimitOrderRequest
    {
        std::string  trading_symbol;
        Side         side     = Side::BUY;
        std::int64_t quantity = 0;
        Paise        limit_price;

        // The deterministic idempotency tag, sent in the broker's client reference field.
        // Groww's `order_reference_id` is 8-20 characters and alphanumeric only, so this
        // is validated before use rather than assumed well-formed.
        std::string order_reference_id;

        // The fixed context, exposed as constants so that request-building code reads
        // explicitly rather than relying on the broker layer to remember.
        static constexpr Exchange  kExchange  = Exchange::NSE;
        static constexpr Segment   kSegment   = Segment::CASH;
        static constexpr Product   kProduct   = Product::CNC;
        static constexpr OrderType kOrderType = OrderType::LIMIT;
        static constexpr Validity  kValidity  = Validity::DAY;
    };

    // Groww's constraint on the client reference field.
    inline constexpr std::size_t kOrderReferenceMinLength = 8;
    inline constexpr std::size_t kOrderReferenceMaxLength = 20;

    // Checks the tag against Groww's documented rule: 8-20 characters, alphanumeric only.
    // Called before placing, because a rejected tag means a rejected order, and a tag that
    // differs between placement and the duplicate check means a double order.
    bool is_valid_order_reference(std::string_view reference);

    // Builds the deterministic daily tag. See docs/groww-api.md: the originally specified
    // `bot-YYYYMMDD-SYMBOL-SIDE` cannot be used because it exceeds 20 characters and
    // contains hyphens.
    //
    // Shape: bot<YYYYMMDD><B|S><SYM4>, e.g. "bot20260926BRELI" (16 characters), where
    // SYM4 is the first four alphanumeric characters of the symbol, uppercased and padded
    // with 'X' if the symbol is shorter.
    //
    // Deterministic for a given date, side and symbol, which is what makes the
    // "search today's orders for this tag before placing" check sound.
    std::string make_order_reference(IstDate          date,
                                     Side             side,
                                     std::string_view trading_symbol);

    // What the broker reports back about an order.
    struct BrokerOrder
    {
        std::string broker_order_id;
        std::string order_reference_id;  // our tag, echoed back where the broker supports it

        std::string trading_symbol;
        Side        side = Side::BUY;

        std::int64_t quantity        = 0;  // as placed
        std::int64_t filled_quantity = 0;  // filled so far
        Paise        limit_price;
        Paise        average_fill_price;   // meaningful only when filled_quantity > 0

        OrderState state = OrderState::UNKNOWN;

        // The broker's own message, kept for the decision log. Never contains a token.
        std::string status_message;

        std::int64_t remaining_quantity() const
        {
            return quantity - filled_quantity;
        }
    };

}  // namespace hft_system::live

#endif  // HFT_SYSTEM_LIVE_BROKERTYPES_H
