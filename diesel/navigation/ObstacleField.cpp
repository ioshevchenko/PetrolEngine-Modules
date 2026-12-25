#include "diesel/navigation/ObstacleField.hpp"

namespace world::navigation {
    std::uint64_t ObstacleField::addObstacle(const core::math::Vector3& minCorner,
                                              const core::math::Vector3& maxCorner) {
        const auto affected = field_->applyObstacle(minCorner, maxCorner);
        const auto id = nextId_++;
        obstacles_.emplace(id, affected);
        return id;
    }

    void ObstacleField::removeObstacle(std::uint64_t id) {
        const auto it = obstacles_.find(id);
        if (it == obstacles_.end()) {
            return;  // unknown/already-removed id -- permissive no-op, same as NavField throughout
        }
        field_->removeObstacleEffect(it->second);
        obstacles_.erase(it);
    }

    void ObstacleField::clear() {
        for (const auto& [id, affected] : obstacles_) {
            (void)id;
            field_->removeObstacleEffect(affected);
        }
        obstacles_.clear();
        objectIds_.clear();
    }

    std::uint64_t ObstacleField::addObstacleForObject(const SceneNode* obj,
                                                        const core::math::Vector3& minCorner,
                                                        const core::math::Vector3& maxCorner) {
        if (const auto it = objectIds_.find(obj); it != objectIds_.end()) return it->second;
        const std::uint64_t id = addObstacle(minCorner, maxCorner);
        objectIds_[obj] = id;
        return id;
    }

    void ObstacleField::removeObstacleForObject(const SceneNode* obj) {
        const auto it = objectIds_.find(obj);
        if (it == objectIds_.end()) return;
        const std::uint64_t id = it->second;
        objectIds_.erase(it);
        removeObstacle(id);
    }

    void ObstacleField::removeObstacleForId(std::uint64_t id) {
        for (auto it = objectIds_.begin(); it != objectIds_.end(); ++it) {
            if (it->second == id) { objectIds_.erase(it); break; }
        }
        removeObstacle(id);
    }
}
