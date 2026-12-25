#include "diesel/navigation/CoverField.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

using core::math::Vector3;

namespace world::navigation {
    namespace {
        constexpr float kPi = 3.14159265358979323846f;

        float toRadians(float degrees) { return degrees * kPi / 180.f; }

        // Confirmed: this is not an inference or a findCoverInCone-only rule. find_cover runs the
        // exact same test, unconditionally whenever a threat is given (not gated by forbid_fwd):
        // reject when `dot(cover.direction, normalize(threat - cover.position)) < 0.7`. The 0.7
        // threshold is the literal double 0.7, read and compared right before find_cover's
        // forbid_fwd gate. This is the SAME constant findCoverInCone already uses (`kFacingDot`
        // below) -- the two functions were previously documented as using different thresholds
        // (0.0 here, 0.7 there); that was wrong, both use 0.7. kFacingDot is now shared so the
        // two can't drift apart again.
        constexpr float kFacingDot = 0.7f;

        bool facesThreat(const CoverSlot& slot, const Vector3& threat) {
            const Vector3 toThreat = (threat - slot.position);
            const float toThreatLen = toThreat.length();
            if (toThreatLen < 1e-4f) {
                return true; // Degenerate (cover sits on the threat position); don't reject.
            }
            const float dirLen = slot.direction.length();
            if (dirLen < 1e-4f) {
                return true; // No meaningful direction stored; nothing to test against.
            }
            const float dot = slot.direction.normalize().dot(toThreat / toThreatLen);
            return dot >= kFacingDot;
        }

        // Confirmed: find_cover's
        // forbid_fwd gate, guarded by the byte flag `lua_toboolean(forbid_fwd)` sets -- live and
        // reachable (several shipped call sites pass forbid_fwd), unlike the dead cone_angle gate.
        // Formula:
        // `P = near_pos` (query.position, NOT the candidate), `D = normalize(threat - cover)` --
        // the exact same direction vector facesThreat above computes -- reject when
        // `dot(P - cover.position, D) < 0`. Geometrically: from the cover, near_pos must not lie
        // on the opposite side from the threat -- i.e. reaching this cover must not require
        // moving away from where the unit is headed relative to the threat.
        bool passesForbidFwd(const CoverSlot& slot, const Vector3& nearPos, const Vector3& threat) {
            const Vector3 toThreat = threat - slot.position;
            const float toThreatLen = toThreat.length();
            if (toThreatLen < 1e-4f) {
                return true; // Degenerate, same guard as facesThreat.
            }
            const Vector3 dHat = toThreat / toThreatLen;
            return (nearPos - slot.position).dot(dHat) >= 0.f;
        }
    }

    void CoverField::clear() {
        covers_.clear();
        nextId_ = 1;
    }

    std::uint64_t CoverField::registerCover(const CoverSlot& slot) {
        const std::uint64_t id = nextId_++;
        CoverSlot stored = slot;
        stored.id = id;
        covers_.emplace(id, stored);
        return id;
    }

    void CoverField::updateReservations(const std::function<bool(std::uint64_t)>& isReserved) {
        if (!isReserved) return;
        for (auto& [id, slot] : covers_) slot.reserved = isReserved(slot.sourceKey);
    }

    void CoverField::removeCover(std::uint64_t id) {
        covers_.erase(id);
    }

    namespace {
        // find_cover passes 40.0; find_cover_in_cone passes 40.75. find_cover_in_set also calls it;
        // its own radius was not read, so it reuses find_cover's.
        constexpr float kFindCoverReservationRadius = 40.f;
        constexpr float kConeReservationRadius = 40.75f;
    }

    bool CoverField::passesAccessFilter(const CoverSlot& slot, std::uint64_t accessFilter,
                                        float reservationRadius) const {
        // Shared room-state predicate: segment enabled + not blocked for the query's access
        // filter, the same pair findDetailedPath uses.
        if (!field_->isSegmentEnabled(slot.segment)) {
            return false;
        }
        if (field_->isSegmentBlocked(slot.segment, accessFilter)) {
            return false;
        }

        // The reservation test, now recovered rather than inferred. It used to carry an INFERENCE
        // block saying that whether rsrv_filter reaches reservation filtering was unconfirmed, and
        // that is_position_unreserved was "confirmed ABSENT from find_cover's own callee list".
        // Both halves were wrong. is_position_unreserved is called from find_cover,
        // find_cover_in_cone and find_cover_in_set alike, with rsrv_filter as a6, expireT = 0 as
        // a5, startT = 0 as a4, and radius as a3: 40.0 in find_cover / 40.75 in the cone.
        //
        // Its behaviour is this port's isPositionUnreserved exactly, including both time gates
        // (`a4 < 0 || res.expireT < 0 || a4 <= res.expireT` and the mirror on res.startT) and the
        // ignore-your-own rule (`res.flag && filter == res.id` -> skip).
        //
        // So `rsrv_filter` is NOT an access filter at all: it is the id by which a unit does not
        // see its own reservation. Two constants were guesses and are now facts — the radius was
        // 60 and is per-search, and the time bounds were -1/-1 and are 0/0. That last one is a
        // behaviour change, not a tidy-up: with -1 any overlapping reservation blocks, while with
        // 0 a reservation that only STARTS in the future (startT > 0) does not.
        if (!field_->isPositionUnreserved(slot.position, reservationRadius, 0.f, 0.f,
                                           static_cast<int>(accessFilter), accessFilter != 0)) {
            return false;
        }
        return true;
    }

    std::optional<CoverResult> CoverField::findCover(const CoverQuery& query) const {
        const CoverSlot* best = nullptr;
        // Score ladder: primary key is
        // |dist(candidate, threat) - optimalThreatDistance| when both optimalThreatDistance and
        // threat are present (optimal_threat_dis is the PRIMARY
        // scoring rule at both its confirmed call sites); otherwise fall back to closest-to-near_pos.
        //
        // RESOLVED, deliberate divergence: when
        // optimal_threat_dis is absent, the original engine runs NO distance comparison at all --
        // it keeps whichever gate-passing candidate its internal spatial-grid walk visits LAST,
        // unconditionally overwriting any earlier winner (`v310`, a luaL_ref box: `sentinel=-2` ==
        // LUA_NOREF). That is an artifact of an untouched spatial index, not an authored rule
        // -- there is no gameplay-legible policy to port. Keeping closest-to-near_pos here is a
        // conscious choice for a reproducible, useful result instead. Where optimal_threat_dis IS
        // present, the original engine's comparison is `<=` (a tie replaces the running winner) but this
        // converges to the same global minimum as this port's strict `<` regardless of visit order,
        // since a candidate that fails a later gate never tightens the running best.
        float bestScore = std::numeric_limits<float>::max();

        const bool useOptimalThreatScore =
            query.optimalThreatDistance.has_value() && query.threat.has_value();

        for (const auto& [id, slot] : covers_) {
            // A reserved cover is invisible to the search: the original engine reads slot 4 of the
            // cover table and skips on truthy, before any geometry runs.
            if (slot.reserved) {
                continue;
            }
            if (!passesAccessFilter(slot, query.accessFilter, kFindCoverReservationRadius)) {
                continue;
            }
            if (!query.allowedSegments.empty() &&
                std::find(query.allowedSegments.begin(), query.allowedSegments.end(),
                          slot.segment) == query.allowedSegments.end()) {
                continue;
            }
            if (query.threat.has_value() && !facesThreat(slot, *query.threat)) {
                continue;
            }
            if (query.forbidFwd && query.threat.has_value() &&
                !passesForbidFwd(slot, query.position, *query.threat)) {
                continue;
            }

            // variation_z: a hard Z band around near_pos, independent of max_distance (the
            // original engine keeps the two apart — max_distance is only read into a local and
            // compared as a distance, while variation_z is what builds the search box's z extent).
            if (query.variationZ.has_value()
                && std::fabs(slot.position.z - query.position.z) > *query.variationZ) {
                continue;
            }
            // max_distance hard-rejects candidates farther than
            // this from near_pos (query.position).
            const float distToNearSq = (slot.position - query.position).dot(slot.position - query.position);
            if (query.maxDistance.has_value() &&
                distToNearSq > (*query.maxDistance) * (*query.maxDistance)) {
                continue;
            }

            float distToThreat = 0.f;
            if (query.threat.has_value()) {
                distToThreat = (slot.position - *query.threat).length();
                // min_threat_distance hard-rejects candidates too close to the threat.
                if (query.minThreatDistance.has_value() && distToThreat < *query.minThreatDistance) {
                    continue;
                }
            }

            const float score = useOptimalThreatScore
                ? std::fabs(distToThreat - *query.optimalThreatDistance)
                : distToNearSq;
            // Strictly-better wins; an exact tie is broken by the lowest registered id, the same
            // rule findCoverInSet uses. Without it the winner among equally-scoring candidates
            // came from unordered_map iteration order, so two runs of the same situation could
            // send a cop to different cover.
            if (score < bestScore || (score == bestScore && best && slot.id < best->id)) {
                bestScore = score;
                best = &slot;
            }
        }

        if (!best) {
            return std::nullopt;
        }
        return CoverResult{best->position, best->direction, best->id, best->sourceKey};
    }

    std::optional<CoverResult> CoverField::findCoverInCone(
        const Vector3& near, const Vector3& threat, float angleDegrees, const Vector3& far,
        std::uint64_t accessFilter) const {
        // Cone search contract, argument by argument
        // (`find_cover_in_cone(near_pos, threat_pos, angle, furthest_pos, rsrv_filter)`):
        //
        //   - `angle` is the FULL cone angle in DEGREES: angle * (1/180) * pi, then * 0.5, then
        //     cos -> every test runs against cos(angle/2).
        //   - the cone's axis is `furthest_pos - threat_pos`, not near - threat: the two
        //     search-box corners are that vector rotated by +/- half the angle about Z (rotation
        //     with axis (0,0,1)) and re-anchored at threat.
        //   - the box's z extent is `near_pos.z +/- 250`, a hard band.
        //   - per candidate: reject when dot(cover.direction, normalize(threat - cover))
        //     < 0.7 (`kFacingDot`, shared with findCover -- see facesThreat above; the two
        //     were previously thought to use different thresholds, they don't).
        //     Then reject when cos(angle/2) > dot(normalize(cover - threat), axis).
        //   - the score is |cover - near_pos|^2, smallest wins, which is what this already did.
        //
        // NOT reproduced: the original engine also runs a position-reservation test with a 40.75
        // radius, where this port applies its own access-filter rule instead. And the depth bound
        // here is a radius of |far - threat| rather than the original engine's actual AABB over
        // {threat, arm1, arm2}; the radius is the conservative stand-in, not a recovered fact.
        const Vector3 axisVec = far - threat;
        const float axisLen = axisVec.length();
        if (axisLen < 1e-4f) {
            return std::nullopt;   // Degenerate cone: furthest_pos coincides with the threat.
        }
        const Vector3 axis = axisVec / axisLen;
        const float outerRadius = axisLen;
        const float cosHalfAngle = std::cos(toRadians(angleDegrees) * 0.5f);
        constexpr float kConeZBand = 250.f;      // hard Z band around near_pos

        const CoverSlot* best = nullptr;
        float bestDistSq = std::numeric_limits<float>::max();

        for (const auto& [id, slot] : covers_) {
            // Same reserved skip as findCover.
            if (slot.reserved) {
                continue;
            }
            if (!passesAccessFilter(slot, accessFilter, kConeReservationRadius)) {
                continue;
            }
            if (std::fabs(slot.position.z - near.z) > kConeZBand) {
                continue;
            }

            const Vector3 fromThreat = slot.position - threat;
            const float dist = fromThreat.length();
            if (dist > outerRadius || dist < 1e-4f) {
                continue;
            }
            const Vector3 threatToCover = fromThreat / dist;

            const float dirLen = slot.direction.length();
            if (dirLen < 1e-4f) {
                continue;   // no stored facing: it cannot pass a facing test the original engine always applies
            }
            if (slot.direction.normalize().dot(-threatToCover) < kFacingDot) {
                continue;
            }
            if (threatToCover.dot(axis) < cosHalfAngle) {
                continue;
            }

            // Same closest-to-anchor rule as findCover's fallback (a deliberate divergence from
            // the original engine's order-dependent no-optimal_threat_dis behaviour, not an open
            // question), anchored on `near` here since that is this method's own search-anchor
            // argument.
            const float distSq = (slot.position - near).dot(slot.position - near);
            if (distSq < bestDistSq || (distSq == bestDistSq && best && slot.id < best->id)) {
                bestDistSq = distSq;
                best = &slot;
            }
        }

        if (!best) {
            return std::nullopt;
        }
        return CoverResult{best->position, best->direction, best->id, best->sourceKey};
    }

    std::optional<CoverResult> CoverField::findCoverInSet(std::uint64_t navSegment) const {
        // find_cover_in_set reads the same `covers` source as the
        // other two methods, scoped to a nav segment, with no direction/cone test of its own
        // ("iterate covers whose segment == the argument, apply the same base filtering, no
        // direction/cone test" -- the evidence-consistent reading, since the method's own
        // filtering/scoring internals were not known). It takes
        // no accessFilter argument, so the base filter is applied with accessFilter=0 -- but per
        // the reservation-check fix in passesAccessFilter,
        // accessFilter==0 is now the STRICTEST possible reservation rejection (hasFilter=false: ANY
        // overlapping reservation within 60 units blocks the candidate), not "no reservation
        // rejection" as an earlier version of this comment claimed. The segment-blocked-mask check
        // (isSegmentBlocked) is still effectively a no-op at accessFilter=0 since nothing is
        // typically blocked against filter 0, but the reservation check is very much live here.
        const CoverSlot* best = nullptr;

        for (const auto& [id, slot] : covers_) {
            if (slot.segment != navSegment) {
                continue;
            }
            // Same reserved skip as findCover/findCoverInCone -- missing here let find_cover_in_set
            // hand out a cover another unit currently holds, regressing the exact bug those two
            // methods already fixed.
            if (slot.reserved) {
                continue;
            }
            if (!passesAccessFilter(slot, 0, kFindCoverReservationRadius)) {
                continue;
            }
            // INFERENCE: no position/threat argument exists to score
            // candidates by, so the only way to keep this deterministic is an id-based tie-break
            // (lowest registered id wins) rather than e.g. unordered_map iteration order.
            if (!best || slot.id < best->id) {
                best = &slot;
            }
        }

        if (!best) {
            return std::nullopt;
        }
        return CoverResult{best->position, best->direction, best->id, best->sourceKey};
    }
}
