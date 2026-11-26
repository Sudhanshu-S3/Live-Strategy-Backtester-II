#include "../../../include/live/broker/BrokerTypes.h"

#include <cctype>
#include <cstdio>

namespace hft_system::live
{
    const char* to_string(Side side)
    {
        return side == Side::BUY ? "BUY" : "SELL";
    }

    const char* to_string(Exchange)
    {
        return "NSE";
    }

    const char* to_string(Segment)
    {
        return "CASH";
    }

    const char* to_string(Product)
    {
        return "CNC";
    }

    const char* to_string(OrderType)
    {
        return "LIMIT";
    }

    const char* to_string(Validity)
    {
        return "DAY";
    }

    const char* to_string(OrderState state)
    {
        switch (state)
        {
            case OrderState::PENDING:
                return "PENDING";
            case OrderState::OPEN:
                return "OPEN";
            case OrderState::PARTIALLY_FILLED:
                return "PARTIALLY_FILLED";
            case OrderState::FILLED:
                return "FILLED";
            case OrderState::CANCELLED:
                return "CANCELLED";
            case OrderState::REJECTED:
                return "REJECTED";
            case OrderState::UNKNOWN:
                return "UNKNOWN";
        }
        return "UNKNOWN";
    }

    bool is_terminal(OrderState state)
    {
        switch (state)
        {
            case OrderState::FILLED:
            case OrderState::CANCELLED:
            case OrderState::REJECTED:
                return true;
            case OrderState::PENDING:
            case OrderState::OPEN:
            case OrderState::PARTIALLY_FILLED:
                return false;
            case OrderState::UNKNOWN:
                // Deliberately not terminal. An unrecognised state means we do not know what
                // is happening, and constraint 7 says uncertainty must not be resolved
                // optimistically: the runner should reconcile, not assume the order is done.
                return false;
        }
        return false;
    }

    bool is_valid_order_reference(std::string_view reference)
    {
        if (reference.size() <
            kOrderReferenceMinLength ||
            reference.size() > kOrderReferenceMaxLength)
        {
            return false;
        }
        for (unsigned char c : reference)
        {
            if (std::isalnum(c) == 0)
            {
                return false;
            }
        }
        return true;
    }

    std::string make_order_reference(IstDate          date,
                                     Side             side,
                                     std::string_view trading_symbol)
    {
        std::string out = "bot";

        char date_text[9];
        std::snprintf(
            date_text, sizeof(date_text), "%04d%02d%02d", date.year, date.month, date.day);
        out += date_text;

        out += (side == Side::BUY) ? 'B' : 'S';

        // Four alphanumeric characters of the symbol, uppercased. Symbols can contain
        // characters the reference field does not allow (Groww's `trading_symbol` may hold
        // '-' or '&'), so non-alphanumerics are skipped rather than passed through.
        int taken = 0;
        for (unsigned char c : trading_symbol)
        {
            if (std::isalnum(c) == 0)
            {
                continue;
            }
            out += static_cast<char>(std::toupper(c));
            if (++taken == 4)
            {
                break;
            }
        }
        // Pad short symbols so the tag keeps a fixed width and stays above the 8-character
        // minimum even for a one-letter symbol.
        while (taken < 4)
        {
            out += 'X';
            ++taken;
        }

        return out;
    }

}  // namespace hft_system::live
