#ifndef PETROLENGINE_DIESEL_WORLDSTATE_HPP
#define PETROLENGINE_DIESEL_WORLDSTATE_HPP

#include <cstdint>
#include <unordered_map>

#include "core/AutoCreatedSingleton.hpp"
#include "core/Idstring.hpp"

namespace core {
    class Scene;
}

namespace diesel {

// Per-Scene state that belongs to the Diesel runtime, not to the engine scene:
// the loaded-scene flag and the animation-group clock map behind the Lua API
// World:loaded() / World:time() / World:set_time().
class DieselWorldState : public core::AutoCreatedSingleton<DieselWorldState> {
public:
    DieselWorldState() = default;

    void markSceneLoaded(const core::Scene& world);
    [[nodiscard]] bool sceneLoaded(const core::Scene& world) const;
    [[nodiscard]] double animationTime(const core::Scene& world, const core::Idstring& id) const;
    void setAnimationTime(const core::Scene& world, const core::Idstring& id, double time);

private:
    struct State {
        bool sceneLoaded = false;
        std::unordered_map<uint64_t, double> animationTimes;
    };

    State& stateFor(const core::Scene& world) const;

    mutable std::unordered_map<const core::Scene*, State> m_states;
};

} // namespace diesel

#endif
