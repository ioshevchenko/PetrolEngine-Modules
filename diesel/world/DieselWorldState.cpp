#include "DieselWorldState.hpp"

namespace diesel {
    DieselWorldState::State& DieselWorldState::stateFor(const core::Scene& world) const {
        return m_states[&world];
    }

    void DieselWorldState::markSceneLoaded(const core::Scene& world) {
        stateFor(world).sceneLoaded = true;
    }

    bool DieselWorldState::sceneLoaded(const core::Scene& world) const {
        const auto it = m_states.find(&world);
        return it != m_states.end() && it->second.sceneLoaded;
    }

    double DieselWorldState::animationTime(const core::Scene& world, const core::Idstring& id) const {
        const auto it = m_states.find(&world);
        if (it == m_states.end()) return 0.0;
        const auto timeIt = it->second.animationTimes.find(id.raw_hash());
        return timeIt != it->second.animationTimes.end() ? timeIt->second : 0.0;
    }

    void DieselWorldState::setAnimationTime(const core::Scene& world, const core::Idstring& id,
                                            double time) {
        stateFor(world).animationTimes[id.raw_hash()] = time;
    }
}
