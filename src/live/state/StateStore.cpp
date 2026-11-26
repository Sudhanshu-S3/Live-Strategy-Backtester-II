#include "../../../include/live/state/StateStore.h"

#include <sqlite3.h>

#include <algorithm>
#include <utility>

namespace hft_system::live
{
    namespace
    {
        constexpr int kSchemaVersion = 1;

        // A statement that always finalises, however the function exits.
        class Stmt
        {
        public:
            Stmt(sqlite3*           db,
                 const std::string& sql)
                : db_(db)
            {
                rc_ = sqlite3_prepare_v2(db, sql.c_str(), -1, &stmt_, nullptr);
            }

            ~Stmt()
            {
                if (stmt_ != nullptr)
                {
                    sqlite3_finalize(stmt_);
                }
            }

            Stmt(const Stmt&)            = delete;
            Stmt& operator=(const Stmt&) = delete;

            bool prepared() const
            {
                return rc_ == SQLITE_OK && stmt_ != nullptr;
            }

            sqlite3_stmt* get() const
            {
                return stmt_;
            }

            std::string last_error() const
            {
                return sqlite3_errmsg(db_);
            }

            // 1-based binding, as SQLite numbers parameters.
            void bind(int          index,
                      std::int64_t value)
            {
                sqlite3_bind_int64(stmt_, index, value);
            }

            void bind(int index,
                      int value)
            {
                sqlite3_bind_int(stmt_, index, value);
            }

            void bind(int                index,
                      const std::string& value)
            {
                sqlite3_bind_text(stmt_, index, value.c_str(), -1, SQLITE_TRANSIENT);
            }

            // Money always goes in as INTEGER paise. There is no REAL binding on purpose.
            void bind(int   index,
                      Paise value)
            {
                sqlite3_bind_int64(stmt_, index, value.raw());
            }

            void bind(int  index,
                      bool value)
            {
                sqlite3_bind_int(stmt_, index, value ? 1 : 0);
            }

        private:
            sqlite3*      db_;
            sqlite3_stmt* stmt_ = nullptr;
            int           rc_   = SQLITE_ERROR;
        };

        std::string text_column(sqlite3_stmt* stmt,
                                int           index)
        {
            const unsigned char* text = sqlite3_column_text(stmt, index);
            return text == nullptr ? std::string()
                                   : std::string(reinterpret_cast<const char*>(text));
        }

        // Timestamps are stored as IST ISO-8601 with an explicit offset. Parsing back only
        // needs the date and time parts, since the offset is fixed.
        Instant parse_stored_instant(const std::string& text)
        {
            if (text.size() < 19)
            {
                return Instant{};
            }
            auto date = IstDate::parse(text.substr(0, 10));
            auto time = IstTimeOfDay::parse(text.substr(11, 8));
            if (date.is_err() || time.is_err())
            {
                return Instant{};
            }
            return instant_of_ist(date.value(), time.value());
        }

        IstDate parse_stored_date(const std::string& text)
        {
            auto date = IstDate::parse(text);
            return date.is_ok() ? date.value() : IstDate{};
        }
    }  // namespace

    StateStore::~StateStore()
    {
        close();
    }

    void StateStore::close()
    {
        if (db_ != nullptr)
        {
            sqlite3_close(db_);
            db_ = nullptr;
        }
    }

    Status StateStore::exec(const std::string& sql) const
    {
        char* message = nullptr;
        if (sqlite3_exec(db_, sql.c_str(), nullptr, nullptr, &message) != SQLITE_OK)
        {
            const std::string detail = message == nullptr ? "unknown error" : message;
            sqlite3_free(message);
            return fail_status(ErrorCode::INTERNAL, "SQLite: " + detail);
        }
        return ok_status();
    }

    Status StateStore::open(const std::string& path)
    {
        close();
        if (sqlite3_open(path.c_str(), &db_) != SQLITE_OK)
        {
            const std::string detail = db_ == nullptr ? "could not allocate" : sqlite3_errmsg(db_);
            close();
            return fail_status(ErrorCode::INTERNAL,
                               "could not open state database '" + path + "': " + detail);
        }

        // Foreign keys are off by default in SQLite, which would let a fill reference a
        // non-existent order. WAL keeps a reader (a human with the sqlite3 CLI) from blocking
        // the bot mid-run.
        auto pragmas = exec(
            "PRAGMA foreign_keys = ON;"
            "PRAGMA journal_mode = WAL;"
            "PRAGMA synchronous = FULL;");
        if (pragmas.is_err())
        {
            return pragmas;
        }
        return migrate();
    }

    Status StateStore::migrate()
    {
        auto created = exec(R"SQL(
            CREATE TABLE IF NOT EXISTS schema_info (
                version INTEGER NOT NULL
            );

            CREATE TABLE IF NOT EXISTS runs (
                id            INTEGER PRIMARY KEY AUTOINCREMENT,
                trading_date  TEXT    NOT NULL,
                started_at    TEXT    NOT NULL,
                mode          TEXT    NOT NULL,
                outcome       TEXT    NOT NULL DEFAULT '',
                detail        TEXT    NOT NULL DEFAULT ''
            );
            CREATE INDEX IF NOT EXISTS idx_runs_date ON runs(trading_date);

            CREATE TABLE IF NOT EXISTS decisions (
                id              INTEGER PRIMARY KEY AUTOINCREMENT,
                run_id          INTEGER NOT NULL REFERENCES runs(id),
                trading_date    TEXT    NOT NULL,
                decided_at      TEXT    NOT NULL,
                trading_symbol  TEXT    NOT NULL,
                signal          TEXT    NOT NULL,
                previous_close  INTEGER NOT NULL,
                sma             INTEGER NOT NULL,
                sma_length      INTEGER NOT NULL,
                order_intended  INTEGER NOT NULL,
                order_allowed   INTEGER NOT NULL,
                reason          TEXT    NOT NULL,
                guard_verdicts  TEXT    NOT NULL
            );
            CREATE INDEX IF NOT EXISTS idx_decisions_date ON decisions(trading_date);

            CREATE TABLE IF NOT EXISTS orders (
                id                  INTEGER PRIMARY KEY AUTOINCREMENT,
                run_id              INTEGER NOT NULL REFERENCES runs(id),
                trading_date        TEXT    NOT NULL,
                placed_at           TEXT    NOT NULL,
                order_reference_id  TEXT    NOT NULL UNIQUE,
                broker_order_id     TEXT    NOT NULL,
                trading_symbol      TEXT    NOT NULL,
                side                TEXT    NOT NULL,
                quantity            INTEGER NOT NULL,
                limit_price         INTEGER NOT NULL,
                state               TEXT    NOT NULL,
                status_message      TEXT    NOT NULL DEFAULT ''
            );
            CREATE INDEX IF NOT EXISTS idx_orders_date ON orders(trading_date);

            CREATE TABLE IF NOT EXISTS fills (
                id         INTEGER PRIMARY KEY AUTOINCREMENT,
                order_id   INTEGER NOT NULL REFERENCES orders(id),
                filled_at  TEXT    NOT NULL,
                quantity   INTEGER NOT NULL,
                price      INTEGER NOT NULL,
                charges    INTEGER NOT NULL
            );

            CREATE TABLE IF NOT EXISTS equity_snapshots (
                id              INTEGER PRIMARY KEY AUTOINCREMENT,
                run_id          INTEGER NOT NULL REFERENCES runs(id),
                taken_at        TEXT    NOT NULL,
                cash            INTEGER NOT NULL,
                holdings_value  INTEGER NOT NULL,
                equity          INTEGER NOT NULL
            );
        )SQL");
        if (created.is_err())
        {
            return created;
        }

        // `order_reference_id` is UNIQUE above, so the database itself refuses a duplicate
        // order for the day even if every check above it somehow passed. That is the last line
        // of defence for "running the bot twice must never create two orders".

        if (schema_version() == 0)
        {
            return exec("INSERT INTO schema_info (version) VALUES (" +
                        std::to_string(kSchemaVersion) +
                        ");");
        }
        return ok_status();
    }

    int StateStore::schema_version() const
    {
        if (db_ == nullptr)
        {
            return 0;
        }
        Stmt stmt(db_, "SELECT version FROM schema_info LIMIT 1;");
        if (!stmt.prepared())
        {
            return 0;
        }
        if (sqlite3_step(stmt.get()) == SQLITE_ROW)
        {
            return sqlite3_column_int(stmt.get(), 0);
        }
        return 0;
    }

    // --- writing ---------------------------------------------------------------

    Result<std::int64_t> StateStore::begin_run(const RunRecord& run)
    {
        if (db_ == nullptr)
        {
            return Result<std::int64_t>::fail(ErrorCode::INTERNAL, "state store is not open");
        }
        Stmt stmt(db_,
                  "INSERT INTO runs (trading_date, started_at, mode, outcome, detail) "
                  "VALUES (?, ?, ?, ?, ?);");
        if (!stmt.prepared())
        {
            return Result<std::int64_t>::fail(ErrorCode::INTERNAL, stmt.last_error());
        }
        stmt.bind(1, run.trading_date.to_string());
        stmt.bind(2, format_ist_iso(run.started_at));
        stmt.bind(3, run.mode);
        stmt.bind(4, run.outcome);
        stmt.bind(5, run.detail);
        if (sqlite3_step(stmt.get()) != SQLITE_DONE)
        {
            return Result<std::int64_t>::fail(ErrorCode::INTERNAL, stmt.last_error());
        }
        return Result<std::int64_t>::ok(sqlite3_last_insert_rowid(db_));
    }

    Status StateStore::finish_run(std::int64_t       run_id,
                                  const std::string& outcome,
                                  const std::string& detail)
    {
        Stmt stmt(db_, "UPDATE runs SET outcome = ?, detail = ? WHERE id = ?;");
        if (!stmt.prepared())
        {
            return fail_status(ErrorCode::INTERNAL, stmt.last_error());
        }
        stmt.bind(1, outcome);
        stmt.bind(2, detail);
        stmt.bind(3, run_id);
        if (sqlite3_step(stmt.get()) != SQLITE_DONE)
        {
            return fail_status(ErrorCode::INTERNAL, stmt.last_error());
        }
        return ok_status();
    }

    Result<std::int64_t> StateStore::record_decision(const DecisionRecord& decision)
    {
        Stmt stmt(db_,
                  "INSERT INTO decisions (run_id, trading_date, decided_at, trading_symbol, "
                  "signal, previous_close, sma, sma_length, order_intended, order_allowed, "
                  "reason, guard_verdicts) VALUES (?,?,?,?,?,?,?,?,?,?,?,?);");
        if (!stmt.prepared())
        {
            return Result<std::int64_t>::fail(ErrorCode::INTERNAL, stmt.last_error());
        }
        stmt.bind(1, decision.run_id);
        stmt.bind(2, decision.trading_date.to_string());
        stmt.bind(3, format_ist_iso(decision.decided_at));
        stmt.bind(4, decision.trading_symbol);
        stmt.bind(5, decision.signal);
        stmt.bind(6, decision.previous_close);
        stmt.bind(7, decision.sma);
        stmt.bind(8, decision.sma_length);
        stmt.bind(9, decision.order_intended);
        stmt.bind(10, decision.order_allowed);
        stmt.bind(11, decision.reason);
        stmt.bind(12, decision.guard_verdicts);
        if (sqlite3_step(stmt.get()) != SQLITE_DONE)
        {
            return Result<std::int64_t>::fail(ErrorCode::INTERNAL, stmt.last_error());
        }
        return Result<std::int64_t>::ok(sqlite3_last_insert_rowid(db_));
    }

    Result<std::int64_t> StateStore::record_order(const OrderRecord& order)
    {
        Stmt stmt(db_,
                  "INSERT INTO orders (run_id, trading_date, placed_at, order_reference_id, "
                  "broker_order_id, trading_symbol, side, quantity, limit_price, state, "
                  "status_message) VALUES (?,?,?,?,?,?,?,?,?,?,?);");
        if (!stmt.prepared())
        {
            return Result<std::int64_t>::fail(ErrorCode::INTERNAL, stmt.last_error());
        }
        stmt.bind(1, order.run_id);
        stmt.bind(2, order.trading_date.to_string());
        stmt.bind(3, format_ist_iso(order.placed_at));
        stmt.bind(4, order.order_reference_id);
        stmt.bind(5, order.broker_order_id);
        stmt.bind(6, order.trading_symbol);
        stmt.bind(7, order.side);
        stmt.bind(8, order.quantity);
        stmt.bind(9, order.limit_price);
        stmt.bind(10, order.state);
        stmt.bind(11, order.status_message);
        if (sqlite3_step(stmt.get()) != SQLITE_DONE)
        {
            // A UNIQUE violation here means this tag was already recorded, which is exactly the
            // duplicate the constraint exists to stop. It is reported as such rather than as a
            // generic failure.
            const std::string message   = stmt.last_error();
            const bool        duplicate = message.find("UNIQUE") != std::string::npos;
            return Result<std::int64_t>::fail(
                duplicate ? ErrorCode::GUARD_REJECTED : ErrorCode::INTERNAL,
                duplicate ? "an order with reference '" +
                                order.order_reference_id +
                                "' is already recorded; refusing to record a second one"
                          : message);
        }
        return Result<std::int64_t>::ok(sqlite3_last_insert_rowid(db_));
    }

    Status StateStore::update_order_state(const std::string& order_reference_id,
                                          const std::string& state,
                                          const std::string& status_message)
    {
        Stmt stmt(db_,
                  "UPDATE orders SET state = ?, status_message = ? "
                  "WHERE order_reference_id = ?;");
        if (!stmt.prepared())
        {
            return fail_status(ErrorCode::INTERNAL, stmt.last_error());
        }
        stmt.bind(1, state);
        stmt.bind(2, status_message);
        stmt.bind(3, order_reference_id);
        if (sqlite3_step(stmt.get()) != SQLITE_DONE)
        {
            return fail_status(ErrorCode::INTERNAL, stmt.last_error());
        }
        if (sqlite3_changes(db_) == 0)
        {
            return fail_status(ErrorCode::NOT_FOUND,
                               "no recorded order with reference '" + order_reference_id + "'");
        }
        return ok_status();
    }

    Result<std::int64_t> StateStore::record_fill(const FillRecord& fill)
    {
        Stmt stmt(db_,
                  "INSERT INTO fills (order_id, filled_at, quantity, price, charges) "
                  "VALUES (?,?,?,?,?);");
        if (!stmt.prepared())
        {
            return Result<std::int64_t>::fail(ErrorCode::INTERNAL, stmt.last_error());
        }
        stmt.bind(1, fill.order_id);
        stmt.bind(2, format_ist_iso(fill.filled_at));
        stmt.bind(3, fill.quantity);
        stmt.bind(4, fill.price);
        stmt.bind(5, fill.charges);
        if (sqlite3_step(stmt.get()) != SQLITE_DONE)
        {
            return Result<std::int64_t>::fail(ErrorCode::INTERNAL, stmt.last_error());
        }
        return Result<std::int64_t>::ok(sqlite3_last_insert_rowid(db_));
    }

    Result<std::int64_t> StateStore::record_equity(const EquitySnapshot& snapshot)
    {
        Stmt stmt(db_,
                  "INSERT INTO equity_snapshots (run_id, taken_at, cash, holdings_value, "
                  "equity) VALUES (?,?,?,?,?);");
        if (!stmt.prepared())
        {
            return Result<std::int64_t>::fail(ErrorCode::INTERNAL, stmt.last_error());
        }
        stmt.bind(1, snapshot.run_id);
        stmt.bind(2, format_ist_iso(snapshot.taken_at));
        stmt.bind(3, snapshot.cash);
        stmt.bind(4, snapshot.holdings_value);
        stmt.bind(5, snapshot.equity);
        if (sqlite3_step(stmt.get()) != SQLITE_DONE)
        {
            return Result<std::int64_t>::fail(ErrorCode::INTERNAL, stmt.last_error());
        }
        return Result<std::int64_t>::ok(sqlite3_last_insert_rowid(db_));
    }

    // --- reading ---------------------------------------------------------------

    Result<bool> StateStore::has_order_with_reference(const std::string& reference) const
    {
        Stmt stmt(db_, "SELECT 1 FROM orders WHERE order_reference_id = ? LIMIT 1;");
        if (!stmt.prepared())
        {
            return Result<bool>::fail(ErrorCode::INTERNAL, stmt.last_error());
        }
        stmt.bind(1, reference);
        const int rc = sqlite3_step(stmt.get());
        if (rc == SQLITE_ROW)
        {
            return Result<bool>::ok(true);
        }
        if (rc == SQLITE_DONE)
        {
            return Result<bool>::ok(false);
        }
        return Result<bool>::fail(ErrorCode::INTERNAL, stmt.last_error());
    }

    namespace
    {
        OrderRecord read_order(sqlite3_stmt* stmt)
        {
            OrderRecord order;
            order.id                 = sqlite3_column_int64(stmt, 0);
            order.run_id             = sqlite3_column_int64(stmt, 1);
            order.trading_date       = parse_stored_date(text_column(stmt, 2));
            order.placed_at          = parse_stored_instant(text_column(stmt, 3));
            order.order_reference_id = text_column(stmt, 4);
            order.broker_order_id    = text_column(stmt, 5);
            order.trading_symbol     = text_column(stmt, 6);
            order.side               = text_column(stmt, 7);
            order.quantity           = sqlite3_column_int64(stmt, 8);
            order.limit_price        = Paise(sqlite3_column_int64(stmt, 9));
            order.state              = text_column(stmt, 10);
            order.status_message     = text_column(stmt, 11);
            return order;
        }

        constexpr const char* kOrderColumns =
            "id, run_id, trading_date, placed_at, order_reference_id, broker_order_id, "
            "trading_symbol, side, quantity, limit_price, state, status_message";
    }  // namespace

    Result<std::optional<OrderRecord>> StateStore::find_order_by_reference(
        const std::string& reference) const
    {
        Stmt stmt(db_,
                  std::string("SELECT ") +
                      kOrderColumns +
                      " FROM orders WHERE order_reference_id = ? LIMIT 1;");
        if (!stmt.prepared())
        {
            return Result<std::optional<OrderRecord>>::fail(ErrorCode::INTERNAL, stmt.last_error());
        }
        stmt.bind(1, reference);
        if (sqlite3_step(stmt.get()) == SQLITE_ROW)
        {
            return Result<std::optional<OrderRecord>>::ok(read_order(stmt.get()));
        }
        return Result<std::optional<OrderRecord>>::ok(std::nullopt);
    }

    Result<std::vector<OrderRecord>> StateStore::orders_on(IstDate date) const
    {
        Stmt stmt(db_,
                  std::string("SELECT ") +
                      kOrderColumns +
                      " FROM orders WHERE trading_date = ? ORDER BY id;");
        if (!stmt.prepared())
        {
            return Result<std::vector<OrderRecord>>::fail(ErrorCode::INTERNAL, stmt.last_error());
        }
        stmt.bind(1, date.to_string());
        std::vector<OrderRecord> out;
        while (sqlite3_step(stmt.get()) == SQLITE_ROW)
        {
            out.push_back(read_order(stmt.get()));
        }
        return Result<std::vector<OrderRecord>>::ok(out);
    }

    Result<std::vector<DecisionRecord>> StateStore::decisions_on(IstDate date) const
    {
        Stmt stmt(db_,
                  "SELECT id, run_id, trading_date, decided_at, trading_symbol, signal, "
                  "previous_close, sma, sma_length, order_intended, order_allowed, reason, "
                  "guard_verdicts FROM decisions WHERE trading_date = ? ORDER BY id;");
        if (!stmt.prepared())
        {
            return Result<std::vector<DecisionRecord>>::fail(ErrorCode::INTERNAL,
                                                             stmt.last_error());
        }
        stmt.bind(1, date.to_string());
        std::vector<DecisionRecord> out;
        while (sqlite3_step(stmt.get()) == SQLITE_ROW)
        {
            sqlite3_stmt*  s = stmt.get();
            DecisionRecord d;
            d.id             = sqlite3_column_int64(s, 0);
            d.run_id         = sqlite3_column_int64(s, 1);
            d.trading_date   = parse_stored_date(text_column(s, 2));
            d.decided_at     = parse_stored_instant(text_column(s, 3));
            d.trading_symbol = text_column(s, 4);
            d.signal         = text_column(s, 5);
            d.previous_close = Paise(sqlite3_column_int64(s, 6));
            d.sma            = Paise(sqlite3_column_int64(s, 7));
            d.sma_length     = sqlite3_column_int(s, 8);
            d.order_intended = sqlite3_column_int(s, 9) != 0;
            d.order_allowed  = sqlite3_column_int(s, 10) != 0;
            d.reason         = text_column(s, 11);
            d.guard_verdicts = text_column(s, 12);
            out.push_back(std::move(d));
        }
        return Result<std::vector<DecisionRecord>>::ok(out);
    }

    Result<std::optional<RunRecord>> StateStore::last_finished_run() const
    {
        Stmt stmt(db_,
                  "SELECT id, trading_date, started_at, mode, outcome, detail FROM runs "
                  "WHERE outcome != '' ORDER BY id DESC LIMIT 1;");
        if (!stmt.prepared())
        {
            return Result<std::optional<RunRecord>>::fail(ErrorCode::INTERNAL, stmt.last_error());
        }
        if (sqlite3_step(stmt.get()) == SQLITE_ROW)
        {
            sqlite3_stmt* s = stmt.get();
            RunRecord     run;
            run.id           = sqlite3_column_int64(s, 0);
            run.trading_date = parse_stored_date(text_column(s, 1));
            run.started_at   = parse_stored_instant(text_column(s, 2));
            run.mode         = text_column(s, 3);
            run.outcome      = text_column(s, 4);
            run.detail       = text_column(s, 5);
            return Result<std::optional<RunRecord>>::ok(run);
        }
        return Result<std::optional<RunRecord>>::ok(std::nullopt);
    }

    Result<std::optional<EquitySnapshot>> StateStore::latest_equity() const
    {
        Stmt stmt(db_,
                  "SELECT id, run_id, taken_at, cash, holdings_value, equity "
                  "FROM equity_snapshots ORDER BY id DESC LIMIT 1;");
        if (!stmt.prepared())
        {
            return Result<std::optional<EquitySnapshot>>::fail(ErrorCode::INTERNAL,
                                                               stmt.last_error());
        }
        if (sqlite3_step(stmt.get()) == SQLITE_ROW)
        {
            sqlite3_stmt*  s = stmt.get();
            EquitySnapshot snapshot;
            snapshot.id             = sqlite3_column_int64(s, 0);
            snapshot.run_id         = sqlite3_column_int64(s, 1);
            snapshot.taken_at       = parse_stored_instant(text_column(s, 2));
            snapshot.cash           = Paise(sqlite3_column_int64(s, 3));
            snapshot.holdings_value = Paise(sqlite3_column_int64(s, 4));
            snapshot.equity         = Paise(sqlite3_column_int64(s, 5));
            return Result<std::optional<EquitySnapshot>>::ok(snapshot);
        }
        return Result<std::optional<EquitySnapshot>>::ok(std::nullopt);
    }

    Result<int> StateStore::count(const std::string& table) const
    {
        // The table name cannot be a bound parameter, so it is checked against a fixed list
        // rather than interpolated. This is only ever called with literals from our own code,
        // but a SQL-building helper that accepts arbitrary text is a habit worth not forming.
        static const std::vector<std::string> kTables = {
            "runs", "decisions", "orders", "fills", "equity_snapshots", "schema_info"};
        if (std::find(kTables.begin(), kTables.end(), table) == kTables.end())
        {
            return Result<int>::fail(ErrorCode::INVALID_REQUEST, "unknown table '" + table + "'");
        }
        Stmt stmt(db_, "SELECT COUNT(*) FROM " + table + ";");
        if (!stmt.prepared())
        {
            return Result<int>::fail(ErrorCode::INTERNAL, stmt.last_error());
        }
        if (sqlite3_step(stmt.get()) == SQLITE_ROW)
        {
            return Result<int>::ok(sqlite3_column_int(stmt.get(), 0));
        }
        return Result<int>::fail(ErrorCode::INTERNAL, stmt.last_error());
    }

}  // namespace hft_system::live
