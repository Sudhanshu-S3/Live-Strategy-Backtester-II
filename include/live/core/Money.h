#ifndef HFT_SYSTEM_LIVE_MONEY_H
#define HFT_SYSTEM_LIVE_MONEY_H

#include <compare>
#include <cstdint>
#include <string>
#include <string_view>

#include "Result.h"

namespace hft_system::live
{

    // How a division that does not come out exact should land.
    enum class Rounding
    {
        DOWN,            // toward negative infinity (floor)
        UP,              // toward positive infinity (ceil)
        NEAREST_HALF_UP  // nearest; exact halves go away from zero
    };

    // A signed amount of money in paise. 1 rupee == 100 paise.
    //
    // This is a strong type on purpose. Rule 10 says money and prices are integers,
    // never floating point, and the only way to make that hold in practice is to
    // give money a type that has no conversion to or from double at all. There is
    // deliberately no operator double(), no constructor from double, and no
    // from_rupees(double): if you find yourself wanting one, you are about to
    // introduce the bug this type exists to prevent.
    //
    // Multiplication is only ever by a dimensionless integer (a quantity), and
    // division is only ever by an integer or a rate, both with an explicit rounding
    // mode. There is no Paise * Paise, because paise-squared is not a thing.
    class Paise
    {
    public:
        constexpr Paise() = default;

        constexpr explicit Paise(std::int64_t paise) : p_(paise) {}

        static constexpr Paise zero()
        {
            return Paise(0);
        }

        static constexpr Paise from_rupees(std::int64_t whole_rupees)
        {
            return Paise(whole_rupees * 100);
        }

        constexpr std::int64_t raw() const
        {
            return p_;
        }

        constexpr bool is_zero() const
        {
            return p_ == 0;
        }

        constexpr bool is_negative() const
        {
            return p_ < 0;
        }

        constexpr bool is_positive() const
        {
            return p_ > 0;
        }

        // --- additive arithmetic (paise + paise is paise) ---
        constexpr Paise operator+(Paise other) const
        {
            return Paise(p_ + other.p_);
        }

        constexpr Paise operator-(Paise other) const
        {
            return Paise(p_ - other.p_);
        }

        constexpr Paise operator-() const
        {
            return Paise(-p_);
        }

        constexpr Paise& operator+=(Paise other)
        {
            p_ += other.p_;
            return *this;
        }

        constexpr Paise& operator-=(Paise other)
        {
            p_ -= other.p_;
            return *this;
        }

        // --- scaling by a dimensionless integer quantity ---
        constexpr Paise operator*(std::int64_t quantity) const
        {
            return Paise(p_ * quantity);
        }

        // Integer division with an explicit rounding mode. There is no operator/
        // because silently truncating money is how paise go missing.
        Paise divided_by(std::int64_t divisor,
                         Rounding     mode) const;

        // --- comparison ---
        constexpr auto operator<= > (const Paise&) const = default;
        constexpr bool operator==(const Paise&) const    = default;

        // "1234.50" for 123450 paise. Always exactly two decimal places, no
        // thousands separators, a leading '-' when negative. No currency symbol,
        // so it is safe to embed in JSON, SQL and log lines.
        std::string to_string() const;

        // Parses an exact decimal rupee amount: "1234.5", "1234.50", "-0.05", "1234".
        // At most two decimal places; a third decimal digit is an error rather than
        // a silent rounding. Rejects empty strings, stray characters, and anything
        // that would overflow. Never goes via double.
        static Result<Paise> parse_rupees(std::string_view text);

    private:
        std::int64_t p_ = 0;
    };

    // A dimensionless rate, held as parts per billion, so that a percentage can be
    // applied to money without ever touching a float.
    //   0.1%     == 1'000'000 ppb   (STT, delivery)
    //   18%      == 180'000'000 ppb (GST)
    //   0.015%   == 150'000 ppb     (stamp duty)
    //   0.00325% == 32'500 ppb      (an exchange transaction charge)
    //
    // Parts per billion rather than per million because the real exchange and SEBI
    // charges genuinely need it: 0.00325% is 32.5 ppm, which whole parts-per-million
    // cannot represent. Rounding it to 32 or 33 ppm would put a small permanent error
    // into every cost estimate, and cost correctness is what keeps the ₹1000 cap honest.
    class Rate
    {
    public:
        constexpr Rate() = default;

        constexpr explicit Rate(std::int64_t ppb) : ppb_(ppb) {}

        static constexpr Rate zero()
        {
            return Rate(0);
        }

        constexpr std::int64_t ppb() const
        {
            return ppb_;
        }

        constexpr bool is_zero() const
        {
            return ppb_ == 0;
        }

        // Parses a percentage written as an exact decimal string: "0.1", "18",
        // "0.015", "0.00325". Resolution is 0.0000001% (1 ppb); a finer figure is an
        // error, not a rounding. Never goes via double, which is why the config holds
        // these as quoted strings.
        static Result<Rate> parse_percent(std::string_view text);

        // "0.00325" for 32500 ppb: the inverse of parse_percent, for logs and reports.
        std::string to_percent_string() const;

        constexpr auto operator<= > (const Rate&) const = default;
        constexpr bool operator==(const Rate&) const    = default;

    private:
        std::int64_t ppb_ = 0;
    };

    // Applies a rate to an amount: amount * ppb / 1'000'000'000, rounded as asked.
    // The intermediate product is computed in 128 bits, so it cannot overflow for
    // any amount this bot will ever see.
    Paise apply_rate(Paise    amount,
                     Rate     rate,
                     Rounding mode);

    // Rounds a price onto the instrument's tick grid. `tick` must be positive;
    // a non-positive tick is a programming error and yields INVALID_REQUEST,
    // because silently treating it as 1 paise would place an order at a price the
    // exchange may reject.
    //
    // Direction matters: for a BUY limit, Rounding::DOWN keeps the bid no more
    // aggressive than intended; for a SELL limit, Rounding::UP does the same for
    // the ask. The caller picks, because only the caller knows the side.
    Result<Paise> snap_to_tick(Paise    price,
                               Paise    tick,
                               Rounding mode);

    // True when `price` sits exactly on the tick grid.
    bool is_on_tick(Paise price,
                    Paise tick);

}  // namespace hft_system::live

#endif  // HFT_SYSTEM_LIVE_MONEY_H
