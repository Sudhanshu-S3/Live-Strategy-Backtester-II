#include "../../../include/live/core/Money.h"

#include <cstdlib>
#include <limits>

namespace hft_system::live
{
    namespace
    {
        // Floor division for signed integers. C++'s built-in / truncates toward zero,
        // which is not floor for negative numerators, so we correct for that.
        std::int64_t div_floor(__int128     numerator,
                               std::int64_t denominator)
        {
            __int128 q = numerator / denominator;
            __int128 r = numerator % denominator;
            if (r != 0 && ((r < 0) != (denominator < 0)))
            {
                --q;
            }
            return static_cast<std::int64_t>(q);
        }

        std::int64_t div_ceil(__int128     numerator,
                              std::int64_t denominator)
        {
            __int128 q = numerator / denominator;
            __int128 r = numerator % denominator;
            if (r != 0 && ((r < 0) == (denominator < 0)))
            {
                ++q;
            }
            return static_cast<std::int64_t>(q);
        }

        // Nearest, with exact halves going away from zero (so 0.5 -> 1, -0.5 -> -1).
        // This is the rounding a human doing the sum on paper would use.
        std::int64_t div_nearest_half_up(__int128     numerator,
                                         std::int64_t denominator)
        {
            const bool         negative = (numerator < 0) != (denominator < 0);
            __int128           abs_num  = numerator < 0 ? -numerator : numerator;
            const std::int64_t abs_den  = denominator < 0 ? -denominator : denominator;

            __int128 q = (abs_num * 2 + abs_den) / (static_cast<__int128>(abs_den) * 2);
            return static_cast<std::int64_t>(negative ? -q : q);
        }

        std::int64_t divide(__int128     numerator,
                            std::int64_t denominator,
                            Rounding     mode)
        {
            switch (mode)
            {
                case Rounding::DOWN:
                    return div_floor(numerator, denominator);
                case Rounding::UP:
                    return div_ceil(numerator, denominator);
                case Rounding::NEAREST_HALF_UP:
                    return div_nearest_half_up(numerator, denominator);
            }
            return div_floor(numerator, denominator);
        }

        // Parses an exact decimal string into an integer scaled by 10^scale_digits.
        // Rejects anything that is not [-]digits[.digits], more fractional digits
        // than the scale allows, or a value that would overflow int64.
        //
        // Deliberately hand-rolled rather than going through strtod: the whole point
        // is that no value in this system is ever represented as a double, not even
        // in transit.
        Result<std::int64_t> parse_scaled_decimal(std::string_view text,
                                                  int              scale_digits,
                                                  const char*      what)
        {
            if (text.empty())
            {
                return Result<std::int64_t>::fail(ErrorCode::PARSE, std::string("empty ") + what);
            }

            std::size_t i        = 0;
            bool        negative = false;
            if (text[i] == '+' || text[i] == '-')
            {
                negative = (text[i] == '-');
                ++i;
            }

            std::string_view  digits_before;
            const std::size_t int_start = i;
            while (i < text.size() && text[i] >= '0' && text[i] <= '9')
            {
                ++i;
            }
            digits_before = text.substr(int_start, i - int_start);

            std::string_view digits_after;
            if (i < text.size() && text[i] == '.')
            {
                ++i;
                const std::size_t frac_start = i;
                while (i < text.size() && text[i] >= '0' && text[i] <= '9')
                {
                    ++i;
                }
                digits_after = text.substr(frac_start, i - frac_start);

                // "1." is a typo, not the number 1. Accepting it would mean a
                // truncated config entry silently becomes a valid rate or price.
                if (digits_after.empty())
                {
                    return Result<std::int64_t>::fail(
                        ErrorCode::PARSE,
                        std::string(what) +
                            " '" +
                            std::string(text) +
                            "' has a decimal point with no digits after it");
                }
            }

            if (i != text.size())
            {
                return Result<std::int64_t>::fail(ErrorCode::PARSE,
                                                  std::string("unexpected character in ") +
                                                      what +
                                                      " '" +
                                                      std::string(text) +
                                                      "'");
            }
            if (digits_before.empty() && digits_after.empty())
            {
                return Result<std::int64_t>::fail(
                    ErrorCode::PARSE,
                    std::string("no digits in ") + what + " '" + std::string(text) + "'");
            }
            if (static_cast<int>(digits_after.size()) > scale_digits)
            {
                return Result<std::int64_t>::fail(
                    ErrorCode::PARSE,
                    std::string(what) +
                        " '" +
                        std::string(text) +
                        "' has more precision than " +
                        std::to_string(scale_digits) +
                        " decimal places; refusing to round it silently");
            }

            // Accumulate in 128 bits so we can detect overflow instead of wrapping.
            __int128       value = 0;
            const __int128 limit = std::numeric_limits<std::int64_t>::max();

            for (char c : digits_before)
            {
                value = value * 10 + (c - '0');
                if (value > limit)
                {
                    return Result<std::int64_t>::fail(
                        ErrorCode::PARSE,
                        std::string(what) + " '" + std::string(text) + "' overflows");
                }
            }
            for (int d = 0; d < scale_digits; ++d)
            {
                const int digit =
                    d < static_cast<int>(digits_after.size()) ? digits_after[d] - '0' : 0;
                value = value * 10 + digit;
                if (value > limit)
                {
                    return Result<std::int64_t>::fail(
                        ErrorCode::PARSE,
                        std::string(what) + " '" + std::string(text) + "' overflows");
                }
            }

            return Result<std::int64_t>::ok(static_cast<std::int64_t>(negative ? -value : value));
        }

        // Renders a scaled integer back as a decimal string with a fixed number of
        // decimal places.
        std::string format_scaled(std::int64_t scaled,
                                  int          scale_digits,
                                  bool         trim_trailing_zeros)
        {
            std::int64_t divisor = 1;
            for (int d = 0; d < scale_digits; ++d)
            {
                divisor *= 10;
            }

            const bool          negative  = scaled < 0;
            // Use unsigned magnitude so that INT64_MIN does not overflow on negation.
            const std::uint64_t magnitude = negative ? (~static_cast<std::uint64_t>(scaled) + 1u)
                                                     : static_cast<std::uint64_t>(scaled);

            const std::uint64_t whole = magnitude / static_cast<std::uint64_t>(divisor);
            const std::uint64_t frac  = magnitude % static_cast<std::uint64_t>(divisor);

            std::string frac_text = std::to_string(frac);
            frac_text.insert(
                frac_text.begin(), static_cast<std::size_t>(scale_digits) - frac_text.size(), '0');

            if (trim_trailing_zeros)
            {
                while (frac_text.size() > 1 && frac_text.back() == '0')
                {
                    frac_text.pop_back();
                }
                if (frac_text == "0")
                {
                    frac_text.clear();
                }
            }

            std::string out;
            if (negative)
            {
                out += '-';
            }
            out += std::to_string(whole);
            if (!frac_text.empty())
            {
                out += '.';
                out += frac_text;
            }
            return out;
        }
    }  // namespace

    Paise Paise::divided_by(std::int64_t divisor,
                            Rounding     mode) const
    {
        if (divisor == 0)
        {
            // Division by zero is a bug in the caller. Returning zero keeps this
            // function total (it cannot throw and has no error channel) and is the
            // safe direction: a zero cost or a zero size never places a bigger order
            // than intended.
            return Paise::zero();
        }
        return Paise(divide(static_cast<__int128>(p_), divisor, mode));
    }

    std::string Paise::to_string() const
    {
        return format_scaled(p_, 2, /*trim_trailing_zeros=*/false);
    }

    Result<Paise> Paise::parse_rupees(std::string_view text)
    {
        auto scaled = parse_scaled_decimal(text, 2, "rupee amount");
        if (scaled.is_err())
        {
            return Result<Paise>(scaled.error());
        }
        return Result<Paise>::ok(Paise(scaled.value()));
    }

    Result<Rate> Rate::parse_percent(std::string_view text)
    {
        // A percentage with 7 decimal places is exactly a ppb figure:
        // 0.0000001% == 1 ppb, so scaling the percent by 10^7 gives ppb directly.
        auto scaled = parse_scaled_decimal(text, 7, "percentage");
        if (scaled.is_err())
        {
            return Result<Rate>(scaled.error());
        }
        if (scaled.value() < 0)
        {
            return Result<Rate>::fail(ErrorCode::PARSE,
                                      "percentage '" + std::string(text) + "' is negative");
        }
        return Result<Rate>::ok(Rate(scaled.value()));
    }

    std::string Rate::to_percent_string() const
    {
        return format_scaled(ppb_, 7, /*trim_trailing_zeros=*/true);
    }

    Paise apply_rate(Paise    amount,
                     Rate     rate,
                     Rounding mode)
    {
        const __int128 product = static_cast<__int128>(amount.raw()) * rate.ppb();
        return Paise(divide(product, 1'000'000'000, mode));
    }

    Result<Paise> snap_to_tick(Paise    price,
                               Paise    tick,
                               Rounding mode)
    {
        if (!tick.is_positive())
        {
            return Result<Paise>::fail(ErrorCode::INVALID_REQUEST,
                                       "tick size must be positive, got " +
                                           tick.to_string() +
                                           "; refusing to guess a tick size for a live order");
        }
        const std::int64_t ticks = divide(static_cast<__int128>(price.raw()), tick.raw(), mode);
        return Result<Paise>::ok(Paise(ticks * tick.raw()));
    }

    bool is_on_tick(Paise price,
                    Paise tick)
    {
        if (!tick.is_positive())
        {
            return false;
        }
        return price.raw() % tick.raw() == 0;
    }

}  // namespace hft_system::live
