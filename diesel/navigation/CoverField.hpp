#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <unordered_map>
#include <vector>

#include "core/Math/Vector3.hpp"
#include "diesel/navigation/NavField.hpp"

// CoverField: counterpart of the three QuadField cover-query methods (find_cover /
// find_cover_in_cone / find_cover_in_set):
//
//   - There is NO distinct cover-registration method in the original engine. Cover geometry is
//     entirely Lua-side data (NavigationManager:register_cover_units writes
//     {position, forward, tracker} tuples into a `covers` per-location script-data array via
//     existing create_nav_tracker/get_script_data methods). The three query methods are consumers
//     of that array, not producers of a separate registry. registerCover/removeCover here play
//     the role that Lua-side script-data array plays for this engine.
//   - The candidate SOURCE for find_cover/find_cover_in_cone is QuadField's general sector-grid
//     spatial index, and per-candidate room-state acceptance goes through the SAME predicate
//     test_walkability uses ("destination segment enabled byte and dynamic blocked-room
//     membership"). This engine has no separate spatial grid for covers, so CoverField reuses
//     NavField's isSegmentEnabled/isSegmentBlocked directly on each registered cover's stored
//     segment id, matching the OBSERVABLE filtering outcome of that shared predicate without
//     porting QuadField's own grid-walk bookkeeping (the same "reproduce the outcome, not the
//     exact original algorithm" discipline NavField::testWalkability already documents for
//     itself).
//   - Result shape for all three methods is the positional {position, forward, tracker} 3-tuple
//     (confirmed by exhaustive Lua-consumer grep -- no COVER_POSITION-style named constants exist
//     anywhere in the shipped corpus).
//
// Some pieces of the find_cover / find_cover_in_cone / find_cover_in_set pipeline are
// documented approximations rather than exact reproductions. Each approximation is called out
// at its point of use below with an "INFERENCE" comment.
namespace world::navigation {
    // One registered cover position: a place a unit can crouch/stand behind, with the direction
    // it protects against ({nav_tracker:field_position(), fwd, nav_tracker}). `segment` is the
    // owning nav segment id (this engine's stand-in for "which location's script-data array this
    // cover lives in" -- see the file header comment), used to run the shared room-state
    // acceptance check and to answer findCoverInSet's nav_seg filter.
    struct CoverSlot {
        std::uint64_t id;
        core::math::Vector3 position;
        core::math::Vector3 direction;
        std::uint64_t segment;
        // Identity of whatever the cover was derived FROM, stable across rebuilds. `id` is not:
        // refreshCovers() clears the field and re-registers every candidate each frame, and
        // clear() resets the counter, so a cover's `id` silently shifts the moment a unit is added
        // or removed. The original engine has no such problem — a cover is a Lua table created
        // once by register_cover_units and kept in the quad field's script_data — and the Lua AI
        // relies on that identity: reserve_cover writes cover[COVER_RESERVED] straight onto the
        // table it was handed. Anything that has to survive a rebuild must key off this, not off
        // `id`.
        std::uint64_t sourceKey = 0;
        // COVER_RESERVED (slot 4 of the Lua cover table), mirrored in before a query. Both search
        // functions skip a cover whose slot 4 is truthy — a lua_rawgeti(cover, 4) /
        // lua_toboolean / skip on the Lua cover table. The flag is owned by Lua
        // (NavigationManager:reserve_cover writes it); the engine only reads it.
        bool reserved = false;
    };

    // Request shape for findCover, matching find_cover's `search_params` table fields that this
    // engine actually needs:
    // near_pos -> position, current facing -> forward (kept for interface symmetry with
    // CoverSlot/findCoverInCone; not itself consulted by the filter pipeline),
    // threat_pos -> threat, rsrv_filter/segment-blocked-mask -> accessFilter. max_distance/
    // min_threat_distance/optimal_threat_dis/in_nav_seg/forbid_fwd/threat_dir/search_start_pos
    // were not load-bearing enough to justify adding unverified knobs beyond what's below;
    // threat's presence/absence already gates the "INFERENCE" forbid_fwd-style
    // rejection test (see CoverField.cpp findCover).
    struct CoverQuery {
        core::math::Vector3 position;
        core::math::Vector3 forward;
        // Optional threat position. When present, a candidate whose stored `direction` points too
        // directly at the threat is rejected -- see CoverField.cpp's "INFERENCE"
        // comment for exactly which test and why.
        std::optional<core::math::Vector3> threat;
        std::uint64_t accessFilter = 0;
        // find_cover's forbid_fwd: a per-call
        // opt-in gate, live and reachable (several shipped call sites set it), distinct from the
        // always-on facesThreat test above. Ignored when `threat` is absent -- the original gate
        // reads the same threat-derived direction facesThreat uses, so there is nothing to test
        // against without one.
        bool forbidFwd = false;

        // Restored fields from the pre-CoverField implementation that a refactor had silently
        // dropped (rows `max_distance`/`min_threat_distance`/`optimal_threat_dis`):
        //   - maxDistance: hard-reject candidates farther than this from `position` (near_pos).
        //   - minThreatDistance: hard-reject candidates closer than this to `threat`.
        //   - optimalThreatDistance: PRIMARY scoring rule when present (with `threat`) -- minimize
        //     |dist(candidate, threat) - optimalThreatDistance| instead of distance-to-near_pos.
        std::optional<float> maxDistance;
        std::optional<float> minThreatDistance;
        std::optional<float> optimalThreatDistance;
        // find_cover's `variation_z`, which the port ignored entirely. The original engine reads
        // it and builds a Z band around near_pos out of it — `lo.z = near.z - v`,
        // `hi.z = near.z + v` — so it is a hard bound on how far above or below the searcher a
        // cover may sit. NavigationManager:find_cover_near_pos_1 passes 250. Without it a cop can
        // be sent to cover a whole storey away whenever max_distance is generous.
        std::optional<float> variationZ;

        // find_cover's in_nav_seg. Раньше отсекался на этапе сбора кандидатов внутри
        // WorldBinding's rebuildCoverField; с переходом на общий CoverCandidateProvider
        // (который про конкретный запрос не знает) фильтр живёт здесь. Пустой = без
        // ограничения, как и allowedSegments у NavPathQuery.
        std::vector<std::uint64_t> allowedSegments;
    };

    // {position, forward, tracker} -- `coverId` stands in for
    // the live NavTracker slot 3 (this engine tracks covers by integer id, not tracker handle).
    struct CoverResult {
        core::math::Vector3 position;
        core::math::Vector3 forward;
        std::uint64_t coverId;
        std::uint64_t sourceKey = 0;   // see CoverSlot::sourceKey
    };

    class CoverField {
    public:
        explicit CoverField(const NavField& field) : field_(&field) {}

        void clear();

        // Assigns and returns a fresh id (slot.id is ignored, same discipline as NavField's own
        // auto-id assignment in setRooms -- callers get the real id back, they don't have to
        // guess one up front).
        std::uint64_t registerCover(const CoverSlot& slot);
        void removeCover(std::uint64_t id);

        // How many candidates the field currently holds. Exists so a test can tell a REPLACE of
        // the candidate set apart from an APPEND to it — findCover only ever reports the single
        // best candidate, so it answers the same either way and cannot catch an accumulation bug.
        [[nodiscard]] std::size_t coverCount() const { return covers_.size(); }

        // Backs find_cover. See CoverField.cpp for the exact
        // filter/scoring order and which pieces of it are documented inferences.
        [[nodiscard]] std::optional<CoverResult> findCover(const CoverQuery& query) const;

        // Backs find_cover_in_cone: near/threat/angle/far define
        // an annulus-plus-angle region around `threat` (candidates between `near` and `far`
        // distance from the threat, within `angleDegrees` of directly away from it -- see
        // CoverField.cpp's "INFERENCE" comment for exactly how these five
        // positional arguments were mapped, since the original engine's own a3/a5/a7 parameter
        // roles could not be disambiguated).
        [[nodiscard]] std::optional<CoverResult> findCoverInCone(
            const core::math::Vector3& near, const core::math::Vector3& threat,
            float angleDegrees, const core::math::Vector3& far,
            std::uint64_t accessFilter) const;

        // Backs find_cover_in_set: the same `covers`
        // source as findCover/findCoverInCone, filtered to the given nav segment, with no
        // direction/cone test ("iterate covers whose segment == the argument, apply the same base
        // filtering, no direction/cone test").
        [[nodiscard]] std::optional<CoverResult> findCoverInSet(std::uint64_t navSegment) const;

        // Refresh every slot's `reserved` flag from whoever owns it (on this side, the binding's
        // Lua cover-table cache). The original engine re-reads slot 4 of the cover table inside
        // the candidate loop, on every query, so this has to run per query too — doing it when the candidate set
        // is rebuilt instead would delay a reservation until the next frame boundary.
        void updateReservations(const std::function<bool(std::uint64_t sourceKey)>& isReserved);

    private:
        const NavField* field_;
        std::unordered_map<std::uint64_t, CoverSlot> covers_;
        std::uint64_t nextId_ = 1;

        // Shared room-state acceptance check every find* method applies before its own
        // direction/cone test: segment must be enabled and not blocked for accessFilter. Mirrors
        // findDetailedPath's own use of isSegmentEnabled/isSegmentBlocked ("the exact same
        // room-state predicate test_walkability's code already uses"). `reservationRadius` is
        // per-search, because the original engine's two searches differ: find_cover passes 40.0
        // and find_cover_in_cone passes 40.75.
        [[nodiscard]] bool passesAccessFilter(const CoverSlot& slot, std::uint64_t accessFilter,
                                              float reservationRadius) const;
    };
}
