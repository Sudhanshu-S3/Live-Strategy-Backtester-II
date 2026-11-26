#include "../../../include/live/core/Result.h"

namespace hft_system::live
{

    const char* to_string(ErrorCode code)
    {
        switch (code)
        {
            case ErrorCode::NETWORK:
                return "NETWORK";
            case ErrorCode::TIMEOUT:
                return "TIMEOUT";
            case ErrorCode::HTTP_STATUS:
                return "HTTP_STATUS";
            case ErrorCode::PARSE:
                return "PARSE";
            case ErrorCode::RATE_LIMITED:
                return "RATE_LIMITED";
            case ErrorCode::TOKEN_MISSING:
                return "TOKEN_MISSING";
            case ErrorCode::TOKEN_EXPIRED:
                return "TOKEN_EXPIRED";
            case ErrorCode::TOKEN_UNREADABLE:
                return "TOKEN_UNREADABLE";
            case ErrorCode::AUTH_REJECTED:
                return "AUTH_REJECTED";
            case ErrorCode::ORDER_REJECTED:
                return "ORDER_REJECTED";
            case ErrorCode::INSUFFICIENT_FUNDS:
                return "INSUFFICIENT_FUNDS";
            case ErrorCode::AUTHORISATION_REQUIRED:
                return "AUTHORISATION_REQUIRED";
            case ErrorCode::NOT_FOUND:
                return "NOT_FOUND";
            case ErrorCode::STALE_DATA:
                return "STALE_DATA";
            case ErrorCode::RECONCILIATION_MISMATCH:
                return "RECONCILIATION_MISMATCH";
            case ErrorCode::GUARD_REJECTED:
                return "GUARD_REJECTED";
            case ErrorCode::KILL_SWITCH:
                return "KILL_SWITCH";
            case ErrorCode::HALTED:
                return "HALTED";
            case ErrorCode::NOT_A_TRADING_DAY:
                return "NOT_A_TRADING_DAY";
            case ErrorCode::INVALID_REQUEST:
                return "INVALID_REQUEST";
            case ErrorCode::INTERNAL:
                return "INTERNAL";
        }
        return "UNKNOWN";
    }

    bool is_outcome_unknown(ErrorCode code)
    {
        // A timeout or a dropped connection may have left an order live at the broker.
        // So may a body we could not parse, since the order may well have been accepted
        // and only our reading of the reply failed.
        switch (code)
        {
            case ErrorCode::TIMEOUT:
            case ErrorCode::NETWORK:
            case ErrorCode::PARSE:
                return true;
            default:
                return false;
        }
    }

    std::string Error::describe() const
    {
        std::string out = to_string(code);
        if (!message.empty())
        {
            out += ": ";
            out += message;
        }
        return out;
    }

}  // namespace hft_system::live
