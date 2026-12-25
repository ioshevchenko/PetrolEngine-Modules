#include "diesel/navigation/NavSearchService.hpp"


namespace world::navigation {
    NavSearchService::NavSearchService(const NavField& field) : field_(&field) {}

    bool NavSearchService::submit(NavSearchId id, NavPathQuery query, NavSearchCallback callback) {
        if (activeIds_.contains(id)) return false;

        // Same start/end room completes
        // synchronously, before submit() returns. The id is intentionally never inserted into
        // activeIds_/pending_ for this branch -- it has already fully resolved, so there is
        // nothing left to cancel or drain, and a later submit() under the same id must succeed.
        if (field_->isSameRoom(query.from, query.to)) {
            auto result = field_->findDetailedPath(query);
            if (callback) callback(id, result);
            return true;
        }

        activeIds_.insert(id);
        // Capture the ROOM GENERATION, not the full topology version: only a change to the room
        // set can invalidate the room ids this query captured. See NavField::roomGeneration().
        pending_.push_back(
            PendingSearch{ id, std::move(query), std::move(callback), field_->roomGeneration() });
        return true;
    }

    bool NavSearchService::cancel(NavSearchId id) {
        if (!activeIds_.contains(id)) return false;
        // Removes the queue entry when it's still sitting in pending_ (the common case: cancel()
        // called before update() runs). During update() itself, pending_ has already been swapped
        // into the local `batch` it dispatches from, so this scan finds nothing there for a
        // reentrant cancel of a later same-batch id -- erasing from activeIds_ below is what
        // actually stops update()'s dispatch loop from invoking that id's callback (see update()).
        for (auto it = pending_.begin(); it != pending_.end(); ++it) {
            if (it->id == id) {
                pending_.erase(it);
                break;
            }
        }
        activeIds_.erase(id);
        return true;
    }

    void NavSearchService::update() {
        std::deque<PendingSearch> batch;
        batch.swap(pending_);
        for (auto& search : batch) {
            // A cancel() reentrantly issued from an earlier callback in this same batch can't
            // remove this entry from `batch` itself (already swapped out of pending_), but it DID
            // erase the id from activeIds_ -- check that here, not just at submit()/cancel() time,
            // so a same-batch cancellation still skips the callback exactly as a pre-update()
            // cancellation does.
            if (!activeIds_.contains(search.id)) continue;
            activeIds_.erase(search.id);
            // The room SET was replaced (or cleared) since submit(), so the room ids this query
            // captured from its trackers may now name different rooms — searching on them would
            // route from somewhere the caller never asked about. Any other topology change (a
            // door, a blocked segment, an obstacle) leaves those ids valid and is simply
            // recomputed below, which is what the original engine does. See NavField::roomGeneration().
            if (search.roomGenerationAtSubmit != field_->roomGeneration()) {
                if (search.callback) {
                    search.callback(search.id, std::nullopt);
                }
                continue;
            }
            auto result = field_->findDetailedPath(search.query);
            if (search.callback) {
                search.callback(search.id, result);
            }
        }
    }

    void NavSearchService::clear() {
        clearState();
    }

    void NavSearchService::failAllPending() {
        std::deque<PendingSearch> batch;
        batch.swap(pending_);
        for (auto& search : batch) {
            // Same reentrancy discipline as update(): erase from activeIds_ BEFORE invoking the
            // callback, so a callback that reentrantly calls cancel()/submit() on another
            // same-batch id (or even this one) behaves consistently and this loop never
            // double-invokes.
            if (!activeIds_.contains(search.id)) continue;
            activeIds_.erase(search.id);
            if (search.callback) {
                search.callback(search.id, std::nullopt);
            }
        }
        clearState();
    }

    void NavSearchService::clearState() {
        pending_.clear();
        activeIds_.clear();
    }
}
