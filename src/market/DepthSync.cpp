#include "../../include/market/DepthSync.h"

#include <algorithm>
#include <sstream>
#include <vector>

namespace hft_system
{

    DepthSync::DepthSync(std::string symbol,
                         size_t      history_limit,
                         size_t      buffer_limit)
        : symbol_(std::move(symbol))
        , buffer_limit_(buffer_limit)
        , history_limit_(history_limit)
    {
    }

    bool DepthSync::on_update(const DepthUpdate& update)
    {
        ++stats_.updates_received;
        if (state_ == State::Synced)
        {
            return apply_live(update);
        }

        // Waiting for a snapshot: buffer (docs step 2).
        if (buffer_.size() >= buffer_limit_)
        {
            buffer_.pop_front();
            ++stats_.buffer_overflows;
        }
        buffer_.push_back(update);
        if (pending_snapshot_)
        {
            try_sync();
        }
        return state_ == State::Synced;
    }

    void DepthSync::on_snapshot(const DepthSnapshot& snapshot)
    {
        ++stats_.snapshots_received;
        if (state_ == State::Synced)
        {
            return;  // not waiting for one (e.g. a duplicate that arrived late)
        }
        pending_snapshot_ = snapshot;
        try_sync();
    }

    bool DepthSync::take_snapshot_request()
    {
        // The docs fetch the snapshot only after the first stream event has been buffered.
        if (!snapshot_requested_ || state_ == State::Synced || buffer_.empty())
        {
            return false;
        }
        snapshot_requested_ = false;
        return true;
    }

    void DepthSync::reset()
    {
        book_.clear();
        state_ = State::AwaitingSnapshot;
        buffer_.clear();
        pending_snapshot_.reset();
        history_.clear();
        if (checkpoint_)
        {
            skip_checkpoint("book reset");
        }
        snapshot_requested_ = true;
    }

    // Initial sync, docs steps 4-7.
    void DepthSync::try_sync()
    {
        const uint64_t snapshot_id = pending_snapshot_->last_update_id;

        // Step 4: a snapshot older than the first buffered event cannot be bridged.
        if (!buffer_.empty() && snapshot_id < buffer_.front().first_update_id)
        {
            ++stats_.snapshots_too_old;
            pending_snapshot_.reset();
            snapshot_requested_ = true;
            return;
        }

        // Step 5: drop buffered events already contained in the snapshot.
        while (!buffer_.empty() && buffer_.front().last_update_id <= snapshot_id)
        {
            buffer_.pop_front();
            ++stats_.buffered_dropped;
        }
        if (buffer_.empty())
        {
            return;  // the snapshot is ahead of the stream: wait for the event containing id+1
        }

        // The first event left must contain lastUpdateId + 1 (U <= id+1 <= u; u > id holds here).
        if (buffer_.front().first_update_id > snapshot_id + 1)
        {
            ++stats_.snapshots_too_old;
            pending_snapshot_.reset();
            snapshot_requested_ = true;
            return;
        }

        // Steps 6-7: book := snapshot, then apply the buffered events with the update procedure.
        book_.load_snapshot(*pending_snapshot_);
        pending_snapshot_.reset();
        state_ = State::Synced;
        ++stats_.syncs;
        history_.clear();
        first_event_after_sync_ = true;

        std::deque<DepthUpdate> pending;
        pending.swap(buffer_);
        for (size_t i = 0; i < pending.size(); ++i)
        {
            apply_live(pending[i]);
            if (state_ != State::Synced)
            {
                // A gap inside the buffer: restart_after_gap() re-buffered pending[i]; keep the
                // rest.
                for (size_t j = i + 1; j < pending.size(); ++j)
                {
                    buffer_.push_back(pending[j]);
                }
                return;
            }
        }
    }

    // The update procedure for a synced book.
    bool DepthSync::apply_live(const DepthUpdate& update)
    {
        const uint64_t book_id = book_.last_update_id();
        if (update.last_update_id <= book_id)
        {
            ++stats_.stale_dropped;  // everything in it is already in the book
            return false;
        }
        if (update.first_update_id > book_id + 1)
        {
            restart_after_gap(update);  // we missed the events between book_id and U
            return false;
        }
        if (update.first_update_id != book_id + 1 && !first_event_after_sync_)
        {
            ++stats_.overlaps_applied;
        }
        first_event_after_sync_ = false;

        book_.apply(update);
        ++stats_.updates_applied;

        const auto bid = book_.best_bid();
        const auto ask = book_.best_ask();
        if (bid && ask && bid->price >= ask->price)
        {
            ++stats_.crossed_books;
        }

        if (history_limit_ > 0)
        {
            history_.push_back(update);
            if (history_.size() > history_limit_)
            {
                history_.pop_front();
            }
        }
        if (checkpoint_)
        {
            feed_checkpoint(update);
        }
        return true;
    }

    void DepthSync::restart_after_gap(const DepthUpdate& update)
    {
        ++stats_.gaps;
        book_.clear();
        history_.clear();
        if (checkpoint_)
        {
            skip_checkpoint("sequence gap during checkpoint");
        }
        state_ = State::AwaitingSnapshot;
        pending_snapshot_.reset();
        buffer_.clear();
        buffer_.push_back(update);  // the first event of the new buffer (docs step 2)
        snapshot_requested_ = true;
    }

    void DepthSync::begin_checkpoint(const DepthSnapshot& snapshot,
                                     size_t               depth)
    {
        ++stats_.checkpoints_requested;
        if (checkpoint_)
        {
            skip_checkpoint("replaced by a newer checkpoint");
        }
        if (state_ != State::Synced)
        {
            skip_checkpoint("book not synced");
            return;
        }

        Checkpoint cp;
        cp.book.load_snapshot(snapshot);
        cp.snapshot_id         = snapshot.last_update_id;
        cp.depth               = depth;
        const uint64_t live_id = book_.last_update_id();

        if (cp.snapshot_id >= live_id)
        {
            // The snapshot is at or ahead of the live book: compare now, or after the live book
            // applies the event that contains snapshot_id + 1 (feed_checkpoint).
            checkpoint_ = std::move(cp);
            if (checkpoint_->snapshot_id == live_id)
            {
                compare_checkpoint();
            }
            return;
        }

        // The snapshot is behind the live book: replay the diffs the live book applied after it.
        auto it =
            std::find_if(history_.begin(),
                         history_.end(),
                         [&](const DepthUpdate& u) { return u.last_update_id > cp.snapshot_id; });
        if (it == history_.end() || it->first_update_id > cp.snapshot_id + 1)
        {
            skip_checkpoint("snapshot is older than the kept history");
            return;
        }
        checkpoint_ = std::move(cp);
        for (; it != history_.end(); ++it)
        {
            checkpoint_->book.apply(*it);
        }
        compare_checkpoint();
    }

    void DepthSync::feed_checkpoint(const DepthUpdate& update)
    {
        // Called right after the live book applied `update`.
        if (update.last_update_id <= checkpoint_->snapshot_id)
        {
            return;  // already contained in the snapshot
        }
        if (update.first_update_id > checkpoint_->snapshot_id + 1)
        {
            skip_checkpoint("snapshot id not covered by the next event");
            return;
        }
        checkpoint_->book.apply(update);  // both books are now at update.last_update_id
        compare_checkpoint();
    }

    namespace
    {
        std::string first_difference(const char*                    side,
                                     const std::vector<PriceLevel>& live,
                                     const std::vector<PriceLevel>& snap)
        {
            std::ostringstream out;
            out.precision(12);
            const size_t n = std::max(live.size(), snap.size());
            for (size_t i = 0; i < n; ++i)
            {
                const bool has_live = i < live.size(), has_snap = i < snap.size();
                if (has_live &&
                    has_snap &&
                    live[i].price ==
                    snap[i].price &&
                    live[i].quantity == snap[i].quantity)
                {
                    continue;
                }
                out << side << "[" << i << "]: live ";
                if (has_live)
                {
                    out << live[i].price << " x " << live[i].quantity;
                }
                else
                {
                    out << "(none)";
                }
                out << " vs snapshot ";
                if (has_snap)
                {
                    out << snap[i].price << " x " << snap[i].quantity;
                }
                else
                {
                    out << "(none)";
                }
                return out.str();
            }
            return {};
        }
    }  // namespace

    void DepthSync::compare_checkpoint()
    {
        ++stats_.checkpoints_compared;
        std::vector<PriceLevel> live_bids, live_asks, snap_bids, snap_asks;
        book_.top_levels(checkpoint_->depth, live_bids, live_asks);
        checkpoint_->book.top_levels(checkpoint_->depth, snap_bids, snap_asks);

        std::string diff = first_difference("bid", live_bids, snap_bids);
        if (diff.empty())
        {
            diff = first_difference("ask", live_asks, snap_asks);
        }
        if (diff.empty())
        {
            ++stats_.checkpoints_matched;
        }
        else
        {
            ++stats_.checkpoints_mismatched;
            stats_.last_mismatch = symbol_ +
                                   " at u=" +
                                   std::to_string(book_.last_update_id()) +
                                   " (snapshot lastUpdateId=" +
                                   std::to_string(checkpoint_->snapshot_id) +
                                   "): " +
                                   diff;
        }
        checkpoint_.reset();
    }

    void DepthSync::skip_checkpoint(const char* reason)
    {
        ++stats_.checkpoints_skipped;
        stats_.last_skip_reason = reason;
        checkpoint_.reset();
    }

}  // namespace hft_system
