#include "EffectManagerBinding.hpp"

#include "render/Manager/EffectManager.hpp"

namespace scripting::bindings {
    void registerEffectManager(sol::state_view &lua) {
        lua.new_usertype<render::manager::EffectManager>(
            "EffectManager",
            sol::no_constructor,
            "set_update_enabled", &render::manager::EffectManager::setUpdateEnabled,
            "set_rendering_enabled", &render::manager::EffectManager::setRenderingEnabled,
            "set_spawns_enabled", &render::manager::EffectManager::setSpawnsEnabled,
            "set_all_frozen", &render::manager::EffectManager::setAllFrozen,
            "set_all_hidden", &render::manager::EffectManager::setAllHidden,
            "set_quality", &render::manager::EffectManager::setQuality,
            "spawn", &render::manager::EffectManager::spawn,
            "kill", &render::manager::EffectManager::kill,
            "fade_kill", &render::manager::EffectManager::fadeKill,
            "alive", &render::manager::EffectManager::alive,
            "move", [](sol::variadic_args) {
            },
            "rotate", [](sol::variadic_args) {
            },
            "move_rotate", [](sol::variadic_args) {
            },
            "set_frozen", [](sol::variadic_args) {
            },
            "set_hidden", [](sol::variadic_args) {
            },
            "set_remaining_lifetime", [](sol::variadic_args) {
            },
            "set_timer", [](sol::variadic_args) {
            },
            "get_timer", [](sol::variadic_args) { return 0; },
            "push_freeze_scope", [](sol::variadic_args) {
            },
            "pop_freeze_scope", [](sol::variadic_args) {
            },
            "register_listener", [](sol::variadic_args) {
            },
            "add_camera", [](sol::variadic_args) {
            },
            "set_simulator_var_int", [](sol::variadic_args) {
            },
            "set_simulator_var_float", [](sol::variadic_args) {
            },
            "set_simulator_var_vector2", [](sol::variadic_args) {
            },
            "set_simulator_var_vector3", [](sol::variadic_args) {
            },
            "set_simulator_var_all_int", [](sol::variadic_args) {
            },
            "set_simulator_var_all_float", [](sol::variadic_args) {
            },
            "set_simulator_var_all_vector2", [](sol::variadic_args) {
            },
            "set_simulator_var_all_vector3", [](sol::variadic_args) {
            }
        );
    }
}
