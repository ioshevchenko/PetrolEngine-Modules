#pragma once

#include <cstdint>
#include <unordered_map>
#include <vector>

#include "core/Math/Vector3.hpp"
#include "diesel/navigation/NavField.hpp"

class SceneNode;

// ObstacleField: id-lifecycle bookkeeping for QuadField's add_obstacle/remove_obstacle pair,
// sitting entirely on top of NavField::applyObstacle/removeObstacleEffect. The actual topology
// mutation is covered by NavField.hpp's applyObstacle/removeObstacleEffect doc comments -- this
// class adds nothing to that behavioural story. Its only job is what the original engine's
// add_obstacle/remove_obstacle do themselves ("pure identity-set bookkeeping with zero geometry/
// segment access"): hand back a stable id for an obstacle, and remember which segment ids
// applyObstacle affected so the exact same list can be replayed to removeObstacleEffect on removal
// -- removeObstacleEffect requires exactly the ids applyObstacle returned, so ObstacleField's map is
// not a convenience, it's the only way a caller holding just an id can remove correctly.
namespace world::navigation {
    class ObstacleField {
    public:
        explicit ObstacleField(NavField& field) : field_(&field) {}

        // Applies the obstacle's AABB via NavField::applyObstacle and stores the affected segment
        // ids under a freshly assigned stable id for later removal (same freshly-assigned-id
        // discipline as CoverField::registerCover / NavField::setRooms' auto-id assignment).
        std::uint64_t addObstacle(const core::math::Vector3& minCorner,
                                   const core::math::Vector3& maxCorner);

        // Reverses exactly the segment ids addObstacle recorded for `id`, via
        // NavField::removeObstacleEffect, then forgets `id`. Unknown ids (never returned by
        // addObstacle, or already removed) are silently ignored -- matches NavField's
        // permissive-no-op-on-unknown-id discipline used throughout the rest of this codebase.
        void removeObstacle(std::uint64_t id);

        // Removes every obstacle this ObstacleField currently knows about, restoring each one's
        // segments via removeObstacleEffect (so overlapping-obstacle refcounting still resolves
        // correctly) rather than reaching into NavField::clearAll, which would also wipe rooms/
        // doors/segments/reservations -- out of scope for an obstacle-only clear. Also drops the
        // object-identity mappings below (addObstacleForObject/removeObstacleForObject).
        void clear();

        // Object-identity layer on top of the id-lifecycle bookkeeping above, for callers (Lua's
        // add_obstacle/remove_obstacle) that need the SAME SceneNode* passed again, or the id
        // add_obstacle returned, to resolve to the identical obstacle -- the confirmed
        // "object-or-number resolves to the same key space" contract. Pure identity bookkeeping
        // (no sol2), so it lives here rather than in the
        // scripting binding that is its only caller today.

        // Find-or-insert: if `obj` is already registered, returns its existing id without
        // re-applying the obstacle (matching addObstacle's own once-only-apply discipline).
        // Otherwise applies a new obstacle via addObstacle() and remembers obj -> id.
        std::uint64_t addObstacleForObject(const SceneNode* obj, const core::math::Vector3& minCorner,
                                            const core::math::Vector3& maxCorner);

        // Removes the obstacle registered for `obj` and forgets the identity mapping. A no-op if
        // `obj` was never registered, or was already removed.
        void removeObstacleForObject(const SceneNode* obj);

        // Removes the obstacle with this id -- whether it came from add_obstacle's return value or
        // was looked up via addObstacleForObject -- and forgets any identity mapping pointing at
        // it. Always attempts the removal even if no identity mapping matches (an id obtained
        // directly, never through an object, is legitimate).
        void removeObstacleForId(std::uint64_t id);

    private:
        NavField* field_;
        std::unordered_map<std::uint64_t, std::vector<std::uint64_t>> obstacles_;
        std::uint64_t nextId_ = 1;
        std::unordered_map<const SceneNode*, std::uint64_t> objectIds_;
    };
}
