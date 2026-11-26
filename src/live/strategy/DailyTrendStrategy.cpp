#include "../../../include/live/strategy/DailyTrendStrategy.h"

namespace hft_system::live
{
    const char* to_string(TrendSignal signal)
    {
        switch (signal)
        {
            case TrendSignal::ENTER_LONG:
                return "ENTER_LONG";
            case TrendSignal::STAY_LONG:
                return "STAY_LONG";
            case TrendSignal::EXIT_LONG:
                return "EXIT_LONG";
            case TrendSignal::STAY_FLAT:
                return "STAY_FLAT";
        }
        return "UNKNOWN";
    }

    bool requires_order(TrendSignal signal)
    {
        return signal == TrendSignal::ENTER_LONG || signal == TrendSignal::EXIT_LONG;
    }

    DailyTrendStrategy::DailyTrendStrategy(int sma_length) : sma_length_(sma_length) {}

    Result<TrendDecision> DailyTrendStrategy::evaluate(const std::vector<Bar>& completed_bars,
                                                       bool currently_holding) const
    {
        if (sma_length_ < 2)
        {
            return Result<TrendDecision>::fail(
                ErrorCode::INVALID_REQUEST,
                "sma_length must be at least 2, got " + std::to_string(sma_length_));
        }

        const int available = static_cast<int>(completed_bars.size());
        if (available < sma_length_)
        {
            return Result<TrendDecision>::fail(ErrorCode::STALE_DATA,
                                               "need " +
                                                   std::to_string(sma_length_) +
                                                   " completed daily bars, have " +
                                                   std::to_string(available) +
                                                   "; an SMA over a shorter window is a different "
                                                   "indicator, not a warm-up");
        }

        // Ascending, strictly. A series handed over backwards would invert every signal and
        // look perfectly plausible doing it.
        for (std::size_t i = 1; i < completed_bars.size(); ++i)
        {
            const IstDate& previous = completed_bars[i - 1].date;
            const IstDate& current  = completed_bars[i].date;
            if (!(previous < current))
            {
                return Result<TrendDecision>::fail(ErrorCode::INVALID_REQUEST,
                                                   "daily bars are not in ascending date order: " +
                                                       previous.to_string() +
                                                       " is followed by " +
                                                       current.to_string());
            }
        }

        // The last completed bar. In a run at 09:45 this is yesterday's session, which is
        // exactly the "previous completed close" the rule calls for.
        const Bar& latest = completed_bars.back();

        for (const Bar& bar : completed_bars)
        {
            if (!bar.close.is_positive())
            {
                return Result<TrendDecision>::fail(ErrorCode::PARSE,
                                                   "bar " +
                                                       bar.date.to_string() +
                                                       " has a non-positive close of " +
                                                       bar.close.to_string());
            }
        }

        // SMA over the last N closes, ending at the previous completed bar. Summed in paise
        // and divided once, so there is no accumulated rounding.
        Paise sum = Paise::zero();
        for (int i = available - sma_length_; i < available; ++i)
        {
            sum += completed_bars[static_cast<std::size_t>(i)].close;
        }
        const Paise sma = sum.divided_by(sma_length_, Rounding::NEAREST_HALF_UP);

        TrendDecision decision;
        decision.as_of          = latest.date;
        decision.previous_close = latest.close;
        decision.sma            = sma;
        decision.sma_length     = sma_length_;
        decision.bars_available = available;

        const std::string context = "previous completed close " +
                                    latest.close.to_string() +
                                    " on " +
                                    latest.date.to_string() +
                                    " vs SMA(" +
                                    std::to_string(sma_length_) +
                                    ") " +
                                    sma.to_string();

        if (latest.close > sma)
        {
            decision.signal = currently_holding ? TrendSignal::STAY_LONG : TrendSignal::ENTER_LONG;
            decision.reason = context +
                              ": above, so the trend filter says be long. " +
                              (currently_holding ? "Already holding, so nothing to do."
                                                 : "Not holding, so this is an entry.");
        }
        else if (latest.close < sma)
        {
            decision.signal = currently_holding ? TrendSignal::EXIT_LONG : TrendSignal::STAY_FLAT;
            decision.reason = context +
                              ": below, so the trend filter says be flat. " +
                              (currently_holding ? "Holding, so this is an exit."
                                                 : "Not holding, so nothing to do.");
        }
        else
        {
            // Exactly equal. The rule as specified says hold when above and exit when below,
            // and says nothing about equality, so equality changes nothing. Doing otherwise
            // would invent a tie-breaking rule that was never asked for, and on integer paise
            // an exact tie is a real possibility rather than a floating point curiosity.
            decision.signal = currently_holding ? TrendSignal::STAY_LONG : TrendSignal::STAY_FLAT;
            decision.reason = context +
                              ": exactly equal, which the rule does not act on, so the position is "
                              "left as it is.";
        }

        return Result<TrendDecision>::ok(decision);
    }

}  // namespace hft_system::live
