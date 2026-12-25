#pragma once

#include <cmath>
#include <cstdint>

#include "core/Math/Vector3.hpp"

namespace world::nav {

// NavTracker's stored-room state machine, ported from the original engine's contract:
//
//   nav_segment():
//       A pure READ of the room pointer the tracker already holds, dereferenced to
//       its owning segment id. It never re-runs a position lookup and never snaps.
//   lost():
//       A LATCHED flag: the tracker holds a snap-position box that move() allocates exactly when a
//       resolve had to fall back to the nearest room, and clears when one resolves strictly.
//   move(pos) -- two branches:
//       not lost: test the position against the room ALREADY STORED — the
//           room's XY rectangle plus |z - bilinear floor height| < 100 (note: 100 here, while the
//           room LOOKUP uses 150). Inside -> keep everything, only the stored position moves.
//           That is the hysteresis which keeps a segment id stable while a unit walks around one
//           room. Outside -> re-resolve.
//       lost: re-resolve only once the grid cell (ceil(pos / grid_size) per
//           axis) changes, so a stuck-off-mesh tracker doesn't re-scan every frame.
//       Either way the resolve stores whatever room came back, and "lost" ends up true exactly
//           when that resolve produced a snap.
//
// Why it matters: the port used to recompute nav_segment() from the raw position on EVERY call,
// through a lookup whose nearest-room fallback can never fail. A unit standing slightly off the
// mesh therefore reported a snapped — possibly distant — segment as if it were a real one, with
// no hysteresis and no "lost" signal, and every consumer (coarse pathing, objective nav_seg
// comparisons, area bookkeeping) took that at face value.
//
// This type holds only the decision logic so it can be tested without a NavField: the caller
// supplies the room-containment and resolve answers.
class NavTrackerState {
public:
    // What a room lookup came back with. `room` is the room to store (the original engine stores
    // the lookup's result in both the strict and the snapped case); `snapped` is true when the
    // strict test found nothing and the nearest-room fallback supplied it.
    struct Resolution {
        uint64_t room = 0;
        bool snapped = false;
        // Where the snap landed (XY clamped into the room, z on its floor). The original engine
        // keeps exactly this in the tracker's snap box and hands it to detailed_search as the
        // endpoint's entry point; meaningless unless `snapped`.
        core::math::Vector3 snapPosition;
    };

    NavTrackerState() = default;

    // Seed the tracker at construction, the way the original engine's ctor resolves once up front.
    void seed(const core::math::Vector3& pos, const Resolution& r, float gridSize) {
        m_pos = pos;
        apply(r);
        m_cell = cellOf(pos, gridSize);
    }

    // Does move(pos) need to run a room lookup at all? Mirrors move()'s two branches.
    // `stillInStoredRoom` is the caller's `isPositionInRoom(room(), pos, 100.f)`.
    [[nodiscard]] bool needsResolve(const core::math::Vector3& pos, bool stillInStoredRoom,
                                    float gridSize) const {
        if (m_lost) return cellOf(pos, gridSize) != m_cell;
        return !stillInStoredRoom;
    }

    // Commit a lookup performed because needsResolve() said so.
    void applyResolve(const core::math::Vector3& pos, const Resolution& r, float gridSize) {
        apply(r);
        m_cell = cellOf(pos, gridSize);
    }

    // The stored position always follows the caller, resolve or not (the original engine writes
    // the stored position unconditionally at the end of move()).
    void setPosition(const core::math::Vector3& pos) { m_pos = pos; }

    [[nodiscard]] const core::math::Vector3& position() const { return m_pos; }
    [[nodiscard]] uint64_t room() const { return m_room; }
    [[nodiscard]] bool lost() const { return m_lost; }
    // Valid only while lost(): the tracker's snap-point box.
    [[nodiscard]] const core::math::Vector3& snapPosition() const { return m_snap; }

private:
    struct Cell {
        int x = 0, y = 0, z = 0;
        bool operator==(const Cell& o) const { return x == o.x && y == o.y && z == o.z; }
        bool operator!=(const Cell& o) const { return !(*this == o); }
    };

    static Cell cellOf(const core::math::Vector3& p, float gridSize) {
        const float inv = gridSize != 0.f ? 1.f / gridSize : 1.f;
        return {static_cast<int>(std::ceil(p.x * inv)),
                static_cast<int>(std::ceil(p.y * inv)),
                static_cast<int>(std::ceil(p.z * inv))};
    }

    void apply(const Resolution& r) {
        m_room = r.room;
        m_lost = r.snapped;
        if (r.snapped) m_snap = r.snapPosition;
    }

    core::math::Vector3 m_pos;
    core::math::Vector3 m_snap;
    uint64_t m_room = 0;
    bool m_lost = false;
    Cell m_cell;
};

} // namespace world::nav
