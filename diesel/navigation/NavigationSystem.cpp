#include "diesel/navigation/NavigationSystem.hpp"

#include <vector>

namespace world::navigation {
    NavTrackerHandle NavigationSystem::createTracker(const core::math::Vector3& p) {
        // Резолв комнаты с фильтрацией move(): строгий point-in-room
        // (isPositionOffMesh включает проверку enabled-сегмента, передавая
        // «allow disabled» как 0), и только на промахе — снап,
        // помечающий трекер lost.
        world::nav::NavTrackerState::Resolution res;
        if (!field_.isPositionOffMesh(p)) {
            res = {field_.findRoomId(p), false, p};
        } else {
            const auto snap = field_.snapToNearestRoom(p);
            res = {snap.room, true, snap.position};
        }

        const NavTrackerHandle h = ++nextTrackerHandle_;
        auto state = std::make_shared<world::nav::NavTrackerState>();
        state->seed(p, res, gridSize_);
        trackers_.emplace(h, std::move(state));
        return h;
    }

    void NavigationSystem::destroyTracker(NavTrackerHandle h) {
        trackers_.erase(h);
    }

    world::nav::NavTrackerState* NavigationSystem::tracker(NavTrackerHandle h) {
        const auto it = trackers_.find(h);
        return it == trackers_.end() ? nullptr : it->second.get();
    }

    void NavigationSystem::syncLinksToField() {
        std::vector<NavField::NavLinkEdge> edges;
        edges.reserve(links_.size());
        for (const auto& [id, rec] : links_)
            edges.push_back({rec.startPos, rec.endPos, 0, 0, id, rec.access, rec.chance});
        field_.setNavLinks(std::move(edges));
    }

    void NavigationSystem::upsertLink(std::int64_t id, const LinkRecord& rec) {
        links_[id] = rec;
        syncLinksToField();
    }

    void NavigationSystem::removeLink(std::int64_t id) {
        if (links_.erase(id) != 0) syncLinksToField();
    }

    void NavigationSystem::clearLinks() {
        links_.clear();
        syncLinksToField();
    }

    NavigationSystem::LinkRecord* NavigationSystem::link(std::int64_t id) {
        const auto it = links_.find(id);
        return it == links_.end() ? nullptr : &it->second;
    }

    void NavigationSystem::refreshCovers() {
        if (!coverProvider_) return;
        // Уже перестроено в этом кадре — читаем готовое поле. Флаг поднимают update()
        // (граница кадра) и reset() (смена уровня); см. объявление в заголовке.
        if (!coversDirty_) return;
        covers_.clear();
        for (const auto& slot : coverProvider_())
            covers_.registerCover(slot);
        coversDirty_ = false;
    }
}
