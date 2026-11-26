#ifndef HFT_SYSTEM_DEPTHSYNC_H
#define HFT_SYSTEM_DEPTHSYNC_H

#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <string>

#include "DepthTypes.h"
#include "LocalOrderBook.h"

namespace hft_system
{

    struct DepthSyncStats
    {
        uint64_t updates_received = 0;  // diffs handed to on_update()
        uint64_t updates_applied  = 0;  // diffs applied to the live book
        uint64_t stale_dropped    = 0;  // u <= book id: already contained in the book
        uint64_t buffered_dropped =
            0;  // buffered while syncing, but already contained in the snapshot
        uint64_t overlaps_applied   = 0;  // applied with U < id+1 (allowed: U <= id+1 <= u)
        uint64_t gaps               = 0;  // U > id+1: events were missed, book discarded
        uint64_t syncs              = 0;  // times the book was (re)built from a snapshot
        uint64_t snapshots_received = 0;
        uint64_t snapshots_too_old =
            0;  // could not be lined up with the buffered stream: fetch again
        uint64_t buffer_overflows = 0;
        uint64_t crossed_books    = 0;  // best bid >= best ask after an update (must stay 0)

        // Verification against fresh REST snapshots (begin_checkpoint).
        uint64_t    checkpoints_requested  = 0;
        uint64_t    checkpoints_compared   = 0;
        uint64_t    checkpoints_matched    = 0;
        uint64_t    checkpoints_mismatched = 0;
        uint64_t    checkpoints_skipped    = 0;
        std::string last_mismatch;
        std::string last_skip_reason;

        uint64_t resyncs() const
        {
            return syncs > 0 ? syncs - 1 : 0;
        }
    };

    // Keeps one symbol's LocalOrderBook in sync with Binance's diff-depth stream, following
    // "How to manage a local order book correctly" (Binance spot WebSocket docs):
    //   1. buffer stream events; ask for a REST snapshot once the first event has arrived;
    //   2. if snapshot.lastUpdateId < U of the first buffered event, the snapshot is too old: fetch
    //   again;
    //   3. drop buffered events with u <= lastUpdateId; the first remaining one must have
    //      U <= lastUpdateId + 1 <= u;
    //   4. book := snapshot, then apply buffered and later events with the update procedure:
    //      u <= book id  -> ignore (stale);  U > book id + 1 -> gap: discard book, restart at 1;
    //      otherwise set every level (qty 0 = delete) and book id := u.
    // Not thread-safe: one thread (the WebSocket thread) owns each DepthSync.
    class DepthSync
    {
    public:
        enum class State
        {
            AwaitingSnapshot,
            Synced
        };

        // history_limit: how many recently applied diffs to keep for begin_checkpoint (0 = none).
        explicit DepthSync(std::string symbol,
                           size_t      history_limit = 0,
                           size_t      buffer_limit  = 10000);

        // A diff from the stream. Returns true if the live book changed.
        bool on_update(const DepthUpdate& update);

        // A REST snapshot for this symbol. Ignored unless we are waiting for one.
        void on_snapshot(const DepthSnapshot& snapshot);

        // Returns true once per needed snapshot (and only after the first event has been buffered,
        // as the docs require); the caller should then fetch one and pass it to on_snapshot().
        bool take_snapshot_request();

        // Ask again (e.g. the previous fetch failed).
        void request_snapshot()
        {
            snapshot_requested_ = true;
        }

        // Forget the book (e.g. the connection dropped) and start over.
        void reset();

        // Verify the live book against a fresh REST snapshot. The snapshot (as of L = lastUpdateId)
        // is loaded into a separate book and brought forward with the same diffs the live book
        // applied after L, so both books reach the same update id u; the top `depth` levels per
        // side must then be identical. Binance only sends aggregated diffs, so the live book is
        // never observable at exactly L; comparing at a common later u is the exact equivalent.
        // Needs history_limit > 0 when L is older than the live book.
        void begin_checkpoint(const DepthSnapshot& snapshot,
                              size_t               depth);

        State state() const
        {
            return state_;
        }

        const std::string& symbol() const
        {
            return symbol_;
        }

        const LocalOrderBook& book() const
        {
            return book_;
        }

        const DepthSyncStats& stats() const
        {
            return stats_;
        }

    private:
        bool apply_live(const DepthUpdate& update);
        void restart_after_gap(const DepthUpdate& update);
        void try_sync();
        void feed_checkpoint(const DepthUpdate& update);
        void compare_checkpoint();
        void skip_checkpoint(const char* reason);

        struct Checkpoint
        {
            LocalOrderBook book;
            uint64_t       snapshot_id = 0;
            size_t         depth       = 0;
        };

        std::string             symbol_;
        State                   state_ = State::AwaitingSnapshot;
        LocalOrderBook          book_;
        std::deque<DepthUpdate> buffer_;  // events received while waiting for a snapshot
        std::optional<DepthSnapshot>
                                  pending_snapshot_;  // a snapshot newer than every buffered event
        bool                      snapshot_requested_     = true;
        bool                      first_event_after_sync_ = false;
        size_t                    buffer_limit_;
        size_t                    history_limit_;
        std::deque<DepthUpdate>   history_;  // recently applied events, for checkpoints
        std::optional<Checkpoint> checkpoint_;
        DepthSyncStats            stats_;
    };

}  // namespace hft_system
#endif  // HFT_SYSTEM_DEPTHSYNC_H
