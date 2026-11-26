#ifndef HFT_SYSTEM_LIVE_RESULT_H
#define HFT_SYSTEM_LIVE_RESULT_H

#include <cassert>
#include <string>
#include <utility>
#include <variant>

namespace hft_system::live
{

    // Every failure the live path can observe, as a single closed set. The broker
    // interface returns these instead of throwing, so a caller cannot accidentally
    // ignore a failure by forgetting a catch block.
    //
    // Rule 7 (fail safe) is expressed here: any error at all means "place no new
    // orders, alert, exit non-zero". A few codes are called out separately only
    // because the runner reports them differently, not because any of them are
    // safe to continue on.
    enum class ErrorCode
    {
        // --- transport / protocol ---
        NETWORK,       // could not reach the broker at all
        TIMEOUT,       // request sent, no reply in time: outcome UNKNOWN
        HTTP_STATUS,   // non-2xx response
        PARSE,         // body was not the JSON we expected
        RATE_LIMITED,  // broker told us to slow down

        // --- session / auth (never contains the token itself) ---
        TOKEN_MISSING,     // no token file written by the manual login step
        TOKEN_EXPIRED,     // token file present but past its expiry
        TOKEN_UNREADABLE,  // present but unparseable or bad permissions
        AUTH_REJECTED,     // broker rejected our credentials

        // --- order lifecycle ---
        ORDER_REJECTED,          // broker rejected the order outright
        INSUFFICIENT_FUNDS,      // broker says we cannot afford it
        AUTHORISATION_REQUIRED,  // sell needs DDPI / eDIS / TPIN approval; never retry
        NOT_FOUND,               // unknown order id

        // --- our own safety machinery ---
        STALE_DATA,               // LTP or bar too old to act on
        RECONCILIATION_MISMATCH,  // broker state disagrees with ours
        GUARD_REJECTED,           // a risk guard said no
        KILL_SWITCH,              // state/KILL present
        HALTED,                   // state/HALT present or drawdown floor breached
        NOT_A_TRADING_DAY,        // holiday, weekend, or outside market hours

        // --- everything else ---
        INVALID_REQUEST,  // we built a request that we know is wrong: a bug
        INTERNAL,         // unexpected internal state: a bug
    };

    const char* to_string(ErrorCode code);

    // True when the failure means "we do not know whether an order exists at the
    // broker". The runner must never assume a clean slate after one of these; it
    // has to reconcile against the broker before doing anything else.
    bool is_outcome_unknown(ErrorCode code);

    struct Error
    {
        ErrorCode code = ErrorCode::INTERNAL;

        // Human-readable context. MUST NOT contain access tokens, API keys or any
        // other secret: this string is logged and may be sent to Telegram.
        std::string message;

        Error() = default;

        Error(ErrorCode   code,
              std::string message)
            : code(code)
            , message(std::move(message))
        {
        }

        // Rendered as "CODE: message", for logs and alerts.
        std::string describe() const;
    };

    // Stand-in for "succeeded, but there is no value", so that Result<Unit> can be
    // used where a function would otherwise return void.
    struct Unit
    {
    };

    // A value or an error, never both and never neither. Deliberately has no
    // exception-throwing accessor: misuse is a precondition violation (assert),
    // not a runtime exception, because nothing across the broker boundary throws.
    template <typename T>
    class Result
    {
    public:
        Result(T value) : slot_(std::move(value)) {}

        Result(Error error) : slot_(std::move(error)) {}

        static Result ok(T value)
        {
            return Result(std::move(value));
        }

        static Result fail(ErrorCode   code,
                           std::string message)
        {
            return Result(Error(code, std::move(message)));
        }

        bool is_ok() const
        {
            return std::holds_alternative<T>(slot_);
        }

        bool is_err() const
        {
            return !is_ok();
        }

        explicit operator bool() const
        {
            return is_ok();
        }

        // Precondition: is_ok().
        const T& value() const
        {
            assert(is_ok() && "Result::value() called on an error Result");
            return std::get<T>(slot_);
        }

        T& value()
        {
            assert(is_ok() && "Result::value() called on an error Result");
            return std::get<T>(slot_);
        }

        // Precondition: is_err().
        const Error& error() const
        {
            assert(is_err() && "Result::error() called on an ok Result");
            return std::get<Error>(slot_);
        }

        ErrorCode code() const
        {
            return is_err() ? error().code : ErrorCode::INTERNAL;
        }

        T value_or(T fallback) const
        {
            return is_ok() ? std::get<T>(slot_) : std::move(fallback);
        }

    private:
        std::variant<T, Error> slot_;
    };

    // Result of an operation that either works or fails, carrying no value.
    using Status = Result<Unit>;

    inline Status ok_status()
    {
        return Status(Unit{});
    }

    inline Status fail_status(ErrorCode   code,
                              std::string message)
    {
        return Status(Error(code, std::move(message)));
    }

}  // namespace hft_system::live

#endif  // HFT_SYSTEM_LIVE_RESULT_H
