#ifndef HFT_SYSTEM_PERFORMANCE_H
#define HFT_SYSTEM_PERFORMANCE_H

#include <map>
#include <string>
#include <vector>

namespace hft_system
{

    // The performance report from an equity curve (first point = starting equity) and the P&L of
    // each closed trade. Keys: initial_equity, final_equity, total_return_pct, max_drawdown_pct,
    // sharpe_ratio, sortino_ratio, and, when there are trades, total_trades, win_rate_pct and
    // profit_factor. Empty when the curve has fewer than two points.
    //
    // A plain function so that the engine (Analytics) and the bot score runs identically.
    std::map<std::string,
             double>
    performance_report(const std::vector<double>& equity_curve,
                       const std::vector<double>& trade_pnls,
                       double                     bars_per_year);

}  // namespace hft_system

#endif  // HFT_SYSTEM_PERFORMANCE_H
