#pragma once

#include <cstdint>
#include <span>
#include <memory>
#include <string>
#include <vector>

#include "core/Math/Vector3.hpp"
#include "core/Math/Quaternion.hpp"

class GameObject;

namespace diesel::physics_effect {

struct Resource;

struct PrimaryTarget {
    enum class Kind { Unit, Body, Point };
    Kind kind = Kind::Point;
    std::weak_ptr<GameObject> unit;
    uint32_t bodyId = 0xFFFFFFFFu;
    core::math::Vector3 position;
};

struct ParamValue {
    enum class Kind { Scalar, Vector, Body, Unit };
    Kind kind = Kind::Scalar;
    core::math::Vector3 vector;
    uint32_t bodyId = 0xFFFFFFFFu;
    std::weak_ptr<GameObject> unitRef;

    static ParamValue scalar(float v) {
        ParamValue p; p.kind = Kind::Scalar; p.vector = {v, v, v}; return p;
    }
    static ParamValue vec(const core::math::Vector3& v) {
        ParamValue p; p.kind = Kind::Vector; p.vector = v; return p;
    }
    static ParamValue body(uint32_t id) {
        ParamValue p; p.kind = Kind::Body; p.bodyId = id; return p;
    }
    static ParamValue unit(std::weak_ptr<GameObject> u) {
        ParamValue p; p.kind = Kind::Unit; p.unitRef = std::move(u); return p;
    }
};

// Loads/caches a parsed physic_effect resource from mounted packages. Returns null when absent.
std::shared_ptr<const Resource> findResource(uint64_t nameHash);

uint64_t play(uint64_t effectNameHash,
              const PrimaryTarget& primary,
              const std::vector<ParamValue>& params,
              std::weak_ptr<GameObject> forcedUnit = {});
void stopById(uint64_t id);
void stopByName(uint64_t effectNameHash);
void stopAll();
void clearAll(); // stop effects and drop parsed resource cache (Lua state teardown / unload)
bool isPlaying(uint64_t id);
bool isPlayingByName(uint64_t effectNameHash);
uint64_t activeIdByName(uint64_t effectNameHash);
bool inPhysicEffect(uint64_t nameOrIdHash, const core::math::Vector3& point);
void setParameter(uint64_t id, int oneBasedIndex, const ParamValue& value);
void update(float timeSeconds, float dt);

} // namespace diesel::physics_effect
