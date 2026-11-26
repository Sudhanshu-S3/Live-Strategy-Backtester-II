#ifndef HFT_SYSTEM_EVENT_H
#define HFT_SYSTEM_EVENT_H

#include <chrono>
#include <memory>
#include <string>

#include "../core/DataTypes.h"

namespace hft_system
{

    enum class EventType
    {
        MARKET,
        ORDER_BOOK,
        SIGNAL,
        ORDER,
        FILL,
        PORTFOLIO_UPDATE,
        NEWS,
        MARKET_REGIME_CHANGED,  // Add this
        SYSTEM
    };

    // This struct holds the current market state
    struct MarketState
    {
        enum class Volatility
        {
            LOW,
            NORMAL,
            HIGH
        } volatility = Volatility::NORMAL;
        enum class Trend
        {
            SIDEWAYS,
            TRENDING_UP,
            TRENDING_DOWN
        } trend = Trend::SIDEWAYS;
    };

    struct Event
    {
        explicit Event(EventType type) : type(type)
        {
            timestamp = std::chrono::duration_cast<std::chrono::nanoseconds>(
                            std::chrono::system_clock::now().time_since_epoch())
                            .count();
        }

        virtual ~Event() = default;

        const EventType type;
        long long       timestamp;
    };

    // --- ADD THIS NEW EVENT ---
    struct MarketRegimeChangedEvent : public Event
    {
        MarketRegimeChangedEvent(MarketState new_state)
            : Event(EventType::MARKET_REGIME_CHANGED)
            , state(new_state)
        {
        }

        const MarketState state;
    };

    // --- ADD THIS NEW EVENT STRUCT ---
    struct NewsEvent : public Event
    {
        NewsEvent(std::string symbol,
                  std::string headline,
                  double      sentiment_score)
            : Event(EventType::NEWS)
            , symbol(std::move(symbol))
            , headline(std::move(headline))
            , sentiment_score(sentiment_score)
        {
        }

        const std::string symbol;
        const std::string headline;
        const double      sentiment_score;  // e.g., -1.0 (very negative) to 1.0 (very positive)
    };

    struct MarketEvent : public Event
    {
        MarketEvent(std::string symbol,
                    double      price)
            : Event(EventType::MARKET)
            , symbol(std::move(symbol))
            , price(price)
            , open(price)
            , high(price)
            , low(price)
            , close(price)
            , volume(0.0)
        {
        }

        MarketEvent(std::string symbol,
                    double      open,
                    double      high,
                    double      low,
                    double      close,
                    double      volume)
            : Event(EventType::MARKET)
            , symbol(std::move(symbol))
            , price(close)
            , open(open)
            , high(high)
            , low(low)
            , close(close)
            , volume(volume)
        {
        }

        const std::string symbol;
        const double      price;  // alias for close, preserved for existing callers
        const double      open;
        const double      high;
        const double      low;
        const double      close;
        const double      volume;
    };

    struct OrderBookEvent : public Event
    {
        OrderBookEvent(OrderBook book)
            : Event(EventType::ORDER_BOOK)
            , book(std::move(book))
        {
        }

        const OrderBook book;
    };

    struct SignalEvent : public Event
    {
        SignalEvent(std::string    symbol,
                    OrderDirection direction)
            : Event(EventType::SIGNAL)
            , symbol(std::move(symbol))
            , direction(direction)
        {
        }

        const std::string    symbol;
        const OrderDirection direction;
    };

    struct OrderEvent : public Event
    {
        OrderEvent(std::string    symbol,
                   OrderDirection direction,
                   double         quantity,
                   double         market_price)  // Changed int to double
            : Event(EventType::ORDER)
            , symbol(std::move(symbol))
            , direction(direction)
            , quantity(quantity)
            , market_price(market_price)
        {
        }

        const std::string    symbol;
        const OrderDirection direction;
        const double         quantity;  // Already correct
        const double         market_price;
    };

    struct FillEvent : public Event
    {
        FillEvent(std::string    symbol,
                  OrderDirection direction,
                  double         quantity,
                  double         fill_price,
                  double         commission)  // Changed int to double
            : Event(EventType::FILL)
            , symbol(std::move(symbol))
            , direction(direction)
            , quantity(quantity)
            , fill_price(fill_price)
            , commission(commission)
        {
        }

        const std::string    symbol;
        const OrderDirection direction;
        const double         quantity;  // Changed from int to double
        const double         fill_price;
        const double         commission;
    };

    struct PortfolioUpdateEvent : public Event
    {
        PortfolioUpdateEvent(double equity,
                             double cash)
            : Event(EventType::PORTFOLIO_UPDATE)
            , total_equity(equity)
            , cash(cash)
        {
        }

        const double total_equity;
        const double cash;
    };
}  // namespace hft_system
#endif  // HFT_SYSTEM_EVENT_H