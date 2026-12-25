#pragma once

#include <cstdint>
#include <deque>
#include <functional>
#include <optional>
#include <unordered_set>
#include <vector>

#include "core/Math/Vector3.hpp"
#include "diesel/navigation/NavField.hpp"

namespace world::navigation {
    // Deterministic wrapper around NavField::findDetailedPath giving the search-id-based
    // submit/cancel/update/clear lifecycle that the Lua quad_field:detailed_search /
    // abort_detailed_search binding needs.
    //
    // Completion timing: the original
    // quad_field:detailed_search invokes the result callback SYNCHRONOUSLY, before the call
    // returns, exactly when the request's start and end resolve to the same room (raw
    // room-identity equality, "no non-null guard" -- see NavField::isSameRoom); every other
    // request is genuinely queued and drained later by QuadField's own update(),
    // which is the only point abort_detailed_search (scanning the not-yet-active
    // queue, then the active ring) can still intercept it. Fidelity to this timing matters
    // because this service is wired directly into the shipped, unmodified Lua AI code's
    // quad_field:detailed_search binding -- a caller that reads a result variable immediately
    // after a same-room call (a pattern the real engine's synchronous fast path supports) would
    // silently misbehave if this service deferred that case by a tick. So submit() mirrors the
    // original split exactly: it resolves and invokes the callback SYNCHRONOUSLY, within submit()
    // itself, when NavField::isSameRoom(query.from, query.to) holds; every other request is
    // queued and only resolved inside update(), in FIFO order, so cancel() always has a real
    // pending entry to intercept for the non-trivial case (there is no original-engine "long search" to
    // reimplement here -- NavField::findDetailedPath is a plain, non-time-sliced BFS regardless of
    // which branch runs, so this only reproduces the OBSERVABLE timing split, not an actual
    // multi-frame worker).
    using NavSearchId = std::uint64_t;
    using NavSearchCallback = std::function<void(
        NavSearchId, const std::optional<std::vector<NavPathPoint>>&)>;

    class NavSearchService {
    public:
        explicit NavSearchService(const NavField& field);

        // Rejects (returns false, does not store or invoke anything) when `id` is already pending
        // (not yet drained by update()/cancel()/clear()) — this service's own duplicate-id
        // contract, deliberately stricter than the original engine's (where
        // "Duplicate ids coexist... submission does not replace or reject an existing search")
        // since nothing in the shipped Lua corpus depends on being able to have two simultaneously
        // in-flight searches under the same id, and rejecting makes the lifecycle unambiguous.
        //
        // Otherwise: when `query.from`/`query.to` resolve to the same room
        // (NavField::isSameRoom), resolves immediately and invokes `callback` SYNCHRONOUSLY before
        // this call returns — the id is never added to the pending/active set, since there is
        // nothing left to track once the callback has already fired; a later submit() with the
        // same id is free to succeed. Otherwise the request is queued for update() to resolve in
        // FIFO order, and the id is tracked as active/cancellable until then.
        bool submit(NavSearchId id, NavPathQuery query, NavSearchCallback callback);

        // Removes a pending id — including one already handed to update() as part of the current
        // in-flight batch, e.g. cancelled by an earlier callback within the same update() call —
        // so its callback is never invoked. Returns false for an unknown id, or one that already
        // completed (synchronously in submit(), or already drained by update()): both are
        // no-ops, matching the original "unknown id is a no-op" contract and "completion drains an
        // aborted request without invoking its callback".
        bool cancel(NavSearchId id);

        // Drains every request queued as of the start of this call, in FIFO submission order,
        // calling NavField::findDetailedPath for each and invoking its callback with the result
        // (std::nullopt on no-route, matching NavField's own optional-path contract) — unless
        // cancel() removed it (either before update() started, or reentrantly from an earlier
        // callback within this same batch). Requests submitted DURING this call (from within a
        // callback) are left queued for the next update(), not resolved in the same pass.
        //
        // For each entry, NavField::topologyVersion() is re-checked against the
        // value captured at submit() time BEFORE findDetailedPath runs. A caller reasoned about
        // the room/door/segment layout as it stood at submission time; if setRooms/setDoors/
        // setSegmentEnabled/setSegmentBlockedMask/applyObstacle/removeObstacleEffect/clearAll ran
        // on the field in the meantime, that layout may no longer be what findDetailedPath would
        // actually search against. Rather than silently completing the search anyway (as if
        // nothing changed) or transparently re-running it against the new topology (which the
        // caller never asked for and could mask further churn), a version mismatch resolves the
        // search as std::nullopt — the same explicit "no route" signal callers already handle,
        // just for a different reason. This intentionally does not apply to submit()'s
        // synchronous same-room branch: that branch resolves immediately against whatever
        // topology is current at the moment of the call, by construction, so there is no "later"
        // for it to go stale before.
        void update();

        // Drops every pending request's callback without invoking any of them. Correct only when
        // no Lua state will ever read the dropped callbacks again (e.g. clearWorldStubs() tearing
        // down the whole Lua state) -- for any LIVE-state reset (e.g. the Lua-callable clear_all()),
        // use failAllPending() instead, or a pending search's caller waits forever for a callback
        // that will never arrive.
        void clear();

        // Invokes every pending search's callback with
        // std::nullopt (this codebase's standard failure representation, matching update()'s own
        // topology-mismatch branch) BEFORE clearing pending/active state -- so a LIVE-state reset
        // (clear_all()) fails every in-flight search explicitly instead of stranding its caller
        // waiting forever for a pathing_results callback that will never come. Contrast with
        // clear(), which stays silent for the Lua-state-teardown case where no callback could
        // safely be invoked into a dead state.
        void failAllPending();

    private:
        // Shared state-clearing step both clear() and failAllPending() use.
        void clearState();


        struct PendingSearch {
            NavSearchId id;
            NavPathQuery query;
            NavSearchCallback callback;
            // NavField::topologyVersion() captured at submission time. update()
            // compares this against the CURRENT version before running findDetailedPath for
            // this entry -- see update()'s doc comment below for why.
            std::uint64_t roomGenerationAtSubmit;
        };

        const NavField* field_;
        std::deque<PendingSearch> pending_;
        std::unordered_set<NavSearchId> activeIds_;
    };
}
