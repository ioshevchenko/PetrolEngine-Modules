#ifndef PETROLENGINE_WORLDBINDING_HPP
#define PETROLENGINE_WORLDBINDING_HPP
#include <sol/sol.hpp>
#include <cstdint>
#include <unordered_map>

class GameObject;

namespace scripting::bindings {
    // Diesel's slot mask is its own object, not a number, and that distinction carries meaning:
    // the engine tells a MASK from a SLOT INDEX by TYPE. World:make_slot_mask(1, 14) ORs bit 1 and
    // bit 14; passing an existing mask ORs it in wholesale.
    // Every consumer takes either form, so `find_units_quick("all", 14)` means slot 14 while
    // `find_units_quick("all", managers.slot:get_mask("enemies"))` means that whole mask. Returning
    // a plain number here made the two indistinguishable — 14 could be "slot 14" or "slots 1,2,3".
    //
    // In this header rather than in WorldBinding.cpp because the savefile serializer has to
    // recognise it too: a SlotMask is one of the six ObjRef payload types the format can carry.
    struct SlotMask {
        uint64_t bits = 0;
    };

    void registerWorld(sol::state_view &lua);
    void clearWorldStubs();
    void updateViewports(sol::state_view lua);
    // Engine loop: calls update() on every non-disabled unit extension each frame.
    void updateUnitExtensions(double t, float dt);
    // Engine loop: records this frame's delta so unit:set_position -> collideMove resolves with the
    // current frame dt even when it runs before stepMovers().
    void beginMoverFrame(float dt);
    // Engine loop: advances each active character mover and writes its position back to the unit.
    void stepMovers(float dt);
    void dispatchBodyActivityCallbacks();
    void forgetBodyActivityCallbacks(GameObject* unit);
    // Engine loop: tick World:play_physic_effect actions before the scene physics step.
    void tickPhysicsEffects(double timeSeconds, float dt);
    // Run a dying unit's Lua extension teardown (pre_destroy pass, then destroy pass, matching the
    // engine's own unit destructor) and drop its extension table. Every path that deletes a unit
    // must go through this — pre_destroy is where units unregister from the managers holding them,
    // and a skipped one leaves a dead unit in e.g. all_AI_criminals(). See the definition.
    void destroyUnitExtensions(GameObject* unit);

    // Per-unit mission_element_data tables (Unit:unit_data("mission", ...) style bag), keyed by
    // GameObject*. Exposed so the worldsync tail hooks (registerNetwork) can read/write it without
    // duplicating the static map.
    std::unordered_map<GameObject*, sol::table>& missionElementData();
}

#endif
