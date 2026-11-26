#ifndef HFT_SYSTEM_LIVE_STATESTORE_H
#define HFT_SYSTEM_LIVE_STATESTORE_H

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "../broker/BrokerTypes.h"
#include "../core/Clock.h"
#include "../core/Money.h"
#include "../core/Result.h"

struct sqlite3;

namespace hft_system::live
{

    // One execution of the bot.
    struct RunRecord
    {
        std::int64_t id = 0;
        IstDate      trading_date{};
        Instant      started_at;
        std::string  mode;     // backtest / paper / dry_run / live
        std::string  outcome;  // set when the run finishes
        std::string  detail;
    };

    // What the bot decided, and why. This is the audit trail: every run writes one of these
    // whether it traded or not, so "why did it do nothing on Tuesday" is always answerable.
    struct DecisionRecord
    {
        std::int64_t id     = 0;
        std::int64_t run_id = 0;
        IstDate      trading_date{};
        Instant      decided_at;

        std::string trading_symbol;
        std::string signal;  // ENTER_LONG / STAY_LONG / EXIT_LONG / STAY_FLAT
        Paise       previous_close;
        Paise       sma;
        int         sma_length = 0;

        bool order_intended = false;
        bool order_allowed  = false;

        std::string reason;          // the strategy's reasoning
        std::string guard_verdicts;  // every guard's verdict, one per line
    };

    struct OrderRecord
    {
        std::int64_t id     = 0;
        std::int64_t run_id = 0;
        IstDate      trading_date{};
        Instant      placed_at;

        std::string  order_reference_id;  // our deterministic tag
        std::string  broker_order_id;
        std::string  trading_symbol;
        std::string  side;
        std::int64_t quantity = 0;
        Paise        limit_price;
        std::string  state;
        std::string  status_message;
    };

    struct FillRecord
    {
        std::int64_t id       = 0;
        std::int64_t order_id = 0;
        Instant      filled_at;
        std::int64_t quantity = 0;
        Paise        price;
        Paise        charges;
    };

    struct EquitySnapshot
    {
        std::int64_t id     = 0;
        std::int64_t run_id = 0;
        Instant      taken_at;
        Paise        cash;
        Paise        holdings_value;
        Paise        equity;
    };

    // The bot's memory: a SQLite database holding runs, decisions, orders, fills and equity
    // snapshots.
    //
    // This is what turns a script into a bot. Without it there is no idempotency (a second run
    // cannot tell that the first one happened), no reconciliation (nothing to compare the
    // broker against), and no audit trail.
    //
    // Money is stored as INTEGER paise, never as REAL. Timestamps are stored as IST ISO-8601
    // text with an explicit offset, which sorts correctly as text for a fixed offset and is
    // readable when someone opens the database by hand at 4am.
    class StateStore
    {
    public:
        StateStore() = default;
        ~StateStore();

        StateStore(const StateStore&)            = delete;
        StateStore& operator=(const StateStore&) = delete;

        // Opens (creating if needed) and brings the schema up to date. Enables foreign keys
        // and WAL.
        Status open(const std::string& path);
        void   close();

        bool is_open() const
        {
            return db_ != nullptr;
        }

        int schema_version() const;

        // --- writing ---

        Result<std::int64_t> begin_run(const RunRecord& run);
        Status               finish_run(std::int64_t       run_id,
                                        const std::string& outcome,
                                        const std::string& detail);

        Result<std::int64_t> record_decision(const DecisionRecord& decision);
        Result<std::int64_t> record_order(const OrderRecord& order);
        Status               update_order_state(const std::string& order_reference_id,
                                                const std::string& state,
                                                const std::string& status_message);
        Result<std::int64_t> record_fill(const FillRecord& fill);
        Result<std::int64_t> record_equity(const EquitySnapshot& snapshot);

        // --- reading ---

        // The idempotency check: has this exact tag already been recorded? Our own record is
        // checked in addition to the broker's order list, so a crash between placing and
        // recording is visible from either side.
        Result<bool> has_order_with_reference(const std::string& order_reference_id) const;

        Result<std::optional<OrderRecord>> find_order_by_reference(
            const std::string& order_reference_id) const;

        Result<std::vector<OrderRecord>>    orders_on(IstDate date) const;
        Result<std::vector<DecisionRecord>> decisions_on(IstDate date) const;

        // The most recent run that finished, for reconciliation: a mismatch that the last run
        // explains is not a mismatch.
        Result<std::optional<RunRecord>> last_finished_run() const;

        Result<std::optional<EquitySnapshot>> latest_equity() const;

        Result<int> count(const std::string& table) const;

    private:
        Status exec(const std::string& sql) const;
        Status migrate();

        sqlite3* db_ = nullptr;
    };

}  // namespace hft_system::live

#endif  // HFT_SYSTEM_LIVE_STATESTORE_H
