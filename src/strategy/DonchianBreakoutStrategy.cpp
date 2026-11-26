#include "../../include/strategy/DonchianBreakoutStrategy.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

#include "../../include/core/Log.h"
#include "../../include/utils/PerformanceMonitor.h"
#include "../../include/utils/Timer.h"

namespace hft_system
{

    DonchianBreakoutStrategy::DonchianBreakoutStrategy(std::string symbol,
                                                       int         entry_lookback,
                                                       int         exit_lookback,
                                                       int         atr_length,
                                                       double      atr_stop_multiple,
                                                       double      volume_multiple)
        : symbol_(std::move(symbol))
        , entry_lookback_(entry_lookback)
        , exit_lookback_(exit_lookback)
        , atr_length_(atr_length)
        , atr_stop_multiple_(atr_stop_multiple)
        , volume_multiple_(volume_multiple)
    {
        if (entry_lookback_ < 1 || exit_lookback_ < 1 || atr_length_ < 1)
        {
            throw std::invalid_argument(
                "DonchianBreakoutStrategy: entry_lookback, exit_lookback and atr_length must be at "
                "least 1");
        }
        if (!(atr_stop_multiple_ >= 0.0) || !(volume_multiple_ >= 0.0))
        {
            throw std::invalid_argument(
                "DonchianBreakoutStrategy: atr_stop_multiple and volume_multiple must be 0 or "
                "more");
        }
    }

    std::unique_ptr<SignalEvent> DonchianBreakoutStrategy::calculate_signal(
        const MarketEvent& event)
    {
        TIME_FUNCTION("DonchianBreakoutStrategy_calculate_signal");

        const auto bar = accept(event);
        if (!bar)
        {
            return nullptr;
        }

        // The current bar's true range is known at its close, so it counts toward the ATR used
        // for a stop set on this bar. The channels, by contrast, are built from earlier bars only.
        update_atr(*bar);
        auto signal = evaluate(*bar);
        remember(*bar);
        return signal;
    }

    void DonchianBreakoutStrategy::warm_up(const MarketEvent& event)
    {
        const auto bar = accept(event);
        if (!bar)
        {
            return;
        }
        update_atr(*bar);
        remember(*bar);
    }

    std::optional<DonchianBreakoutStrategy::Bar> DonchianBreakoutStrategy::accept(
        const MarketEvent& event) const
    {
        if (event.symbol != symbol_)
        {
            return std::nullopt;
        }

        // A bar that cannot be real is skipped rather than allowed to set a channel or an ATR.
        const bool finite = std::isfinite(event.high) &&
                            std::isfinite(event.low) &&
                            std::isfinite(event.close) &&
                            std::isfinite(event.volume);
        if (!finite ||
            event.low <=
            0.0 ||
            event.high <
            event.low ||
            event.close <
            event.low ||
            event.close >
            event.high ||
            event.volume < 0.0)
        {
            Log::get_logger()->warn("Donchian {}: skipping malformed bar H={} L={} C={} V={}",
                                    symbol_,
                                    event.high,
                                    event.low,
                                    event.close,
                                    event.volume);
            return std::nullopt;
        }
        return Bar{event.high, event.low, event.close, event.volume};
    }

    void DonchianBreakoutStrategy::remember(const Bar& bar)
    {
        history_.push_back(bar);
        const std::size_t keep =
            static_cast<std::size_t>(std::max(entry_lookback_, exit_lookback_));
        while (history_.size() > keep)
        {
            history_.pop_front();
        }
    }

    void DonchianBreakoutStrategy::update_atr(const Bar& bar)
    {
        double true_range = bar.high - bar.low;
        if (have_prev_close_)
        {
            true_range = std::max(
                {true_range, std::abs(bar.high - prev_close_), std::abs(bar.low - prev_close_)});
        }
        prev_close_      = bar.close;
        have_prev_close_ = true;

        if (tr_count_ < atr_length_)
        {
            // Seed with the simple average of the first atr_length true ranges.
            tr_sum_ += true_range;
            ++tr_count_;
            if (tr_count_ == atr_length_)
            {
                atr_ = tr_sum_ / atr_length_;
            }
        }
        else
        {
            // Wilder's smoothing.
            atr_ = (atr_ * (atr_length_ - 1) + true_range) / atr_length_;
        }
    }

    std::unique_ptr<SignalEvent> DonchianBreakoutStrategy::evaluate(const Bar& bar)
    {
        const std::size_t warm_up =
            static_cast<std::size_t>(std::max(entry_lookback_, exit_lookback_));

        if (!in_position_)
        {
            if (history_.size() < warm_up || !atr_ready())
            {
                return nullptr;
            }

            const auto entry_begin = history_.end() - entry_lookback_;
            double     upper       = entry_begin->high;
            double     volume_sum  = 0.0;
            for (auto it = entry_begin; it != history_.end(); ++it)
            {
                upper       = std::max(upper, it->high);
                volume_sum += it->volume;
            }

            if (bar.close <= upper)
            {
                return nullptr;
            }

            if (volume_multiple_ > 0.0)
            {
                const double average_volume = volume_sum / entry_lookback_;
                if (bar.volume < volume_multiple_ * average_volume)
                {
                    Log::get_logger()->info(
                        "Donchian {}: close {:.2f} broke the {}-bar high {:.2f}, but volume {:.0f} "
                        "is under {:.2f}x the average {:.0f}; no entry",
                        symbol_,
                        bar.close,
                        entry_lookback_,
                        upper,
                        bar.volume,
                        volume_multiple_,
                        average_volume);
                    return nullptr;
                }
            }

            in_position_ = true;
            stop_price_  = (atr_stop_multiple_ > 0.0) ? bar.close - atr_stop_multiple_ * atr_ : 0.0;
            Log::get_logger()->info(
                "Donchian {}: close {:.2f} broke above the {}-bar high {:.2f} (ATR {:.2f}, stop "
                "{:.2f}) -> BUY",
                symbol_,
                bar.close,
                entry_lookback_,
                upper,
                atr_,
                stop_price_);
            return std::make_unique<SignalEvent>(symbol_, OrderDirection::BUY);
        }

        const auto exit_begin = history_.end() - exit_lookback_;
        double     lower      = exit_begin->low;
        for (auto it = exit_begin; it != history_.end(); ++it)
        {
            lower = std::min(lower, it->low);
        }

        if (atr_stop_multiple_ > 0.0 && bar.close < stop_price_)
        {
            Log::get_logger()->info("Donchian {}: close {:.2f} hit the ATR stop {:.2f} -> SELL",
                                    symbol_,
                                    bar.close,
                                    stop_price_);
        }
        else if (bar.close < lower)
        {
            Log::get_logger()->info(
                "Donchian {}: close {:.2f} broke below the {}-bar low {:.2f} -> SELL",
                symbol_,
                bar.close,
                exit_lookback_,
                lower);
        }
        else
        {
            return nullptr;
        }

        in_position_ = false;
        stop_price_  = 0.0;
        return std::make_unique<SignalEvent>(symbol_, OrderDirection::SELL);
    }

}  // namespace hft_system
