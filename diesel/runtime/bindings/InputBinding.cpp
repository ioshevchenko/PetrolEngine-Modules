#include "InputBinding.hpp"

#include "scripting/ScriptCallback.hpp"
#include "scripting/ScriptCallbackLua.hpp"

#include "core/Idstring.hpp"
#include "core/Math/Hash64.hpp"
#include "core/Math/Vector3.hpp"
#include "input/InputSystem.hpp"
#include "input/Controller.hpp"
#include "input/MouseController.hpp"
#include "input/VirtualController.hpp"

#include <algorithm>
#include <cstdio>
#include <unordered_map>
#include <vector>

namespace scripting::bindings {
    struct Trigger {
        int id;
        uint64_t buttonHash;
        // Registry-owned handle, not a raw sol::protected_function: dropping it (or the
        // registry's invalidateAll() during teardown) never touches a dead lua_State.
        scripting::ScriptCallback<void()> callback;
        bool onRelease = false;
    };

    // Triggers live on the same object the menu adds them to — virtual controllers AND
    // real controllers (keyboard/mouse), mirroring Diesel's unified controller API.
    static std::unordered_map<input::VirtualController*, std::vector<Trigger>> s_triggers;
    static std::unordered_map<input::Controller*, std::vector<Trigger>> s_ctrlTriggers;
    static int s_nextTriggerId = 0;

    // Axis triggers (get_input_axis_clbk): fired each frame with the current axis value when it is
    // non-zero, driving the fps camera look (and any other axis-callback consumer).
    using AxisScriptCallback =
        scripting::ScriptCallback<void(core::Idstring, const std::string &, const core::math::Vector3 &)>;

    struct AxisTrigger {
        int id;
        uint64_t axisHash;
        AxisScriptCallback callback;
    };
    static std::unordered_map<input::VirtualController*, std::vector<AxisTrigger>> s_axisTriggers;

    // Wrap a Lua trigger function into a registry-owned handle. The sol type stays inside this
    // binding; the trigger maps only ever see the handle.
    //
    // A state created outside ScriptEngine (a bare sol::state in a test/probe) has no registry
    // installed; there the handle is invalid and the callback is a safe no-op rather than a raw
    // sol reference. The engine always installs one in ScriptEngine::initLua().
    static scripting::ScriptCallbackRegistry *callbackRegistryOrWarn(sol::this_state ts) {
        auto *registry = scripting::callbackRegistry(ts.L);
        if (!registry) {
            static bool warned = false;
            if (!warned) {
                warned = true;
                std::fprintf(stderr,
                             "[scripting] no ScriptCallbackRegistry on this lua_State; input "
                             "callbacks are inert (create the state through ScriptEngine)\n");
            }
        }
        return registry;
    }

    static scripting::ScriptCallback<void()> ownTriggerCallback(sol::this_state ts,
                                                                sol::protected_function fn) {
        auto *registry = callbackRegistryOrWarn(ts);
        if (!registry) return {};
        return registry->own<void()>([fn = std::move(fn)] { fn(); });
    }

    static AxisScriptCallback ownAxisTriggerCallback(sol::this_state ts, sol::protected_function fn) {
        auto *registry = callbackRegistryOrWarn(ts);
        if (!registry) return {};
        return registry->own<void(core::Idstring, const std::string &, const core::math::Vector3 &)>(
            [fn = std::move(fn)](core::Idstring id, const std::string &name, const core::math::Vector3 &axis) {
                fn(id, name, axis);
            });
    }

    // MouseController lives outside the scripting module and must not see sol types. Its
    // std::function captures a registry-owned handle instead, so after the state dies the
    // callback is a no-op — no unref against a closed lua_State.
    using MouseMoveScriptCallback = scripting::ScriptCallback<void(float, float)>;
    using MouseButtonScriptCallback = scripting::ScriptCallback<void(int, float, float)>;

    static MouseMoveScriptCallback ownMouseMoveCallback(sol::this_state ts, input::MouseController &mc,
                                                        sol::protected_function fn) {
        auto *registry = scripting::callbackRegistry(ts.L);
        if (!registry) return {};
        return registry->own<void(float, float)>(
            [fn = std::move(fn), &mc](float x, float y) { fn(&mc, x, y); });
    }

    // Mouse callbacks pass the layout-supplied button Idstring (numeric button name, or the
    // configured wheel names), matching the Lua menu code that compares the button argument
    // against Idstring(...).
    static core::Idstring mouseButtonIdstring(const input::MouseController& mc, int button) {
        return core::Idstring(mc.callbackName(button));
    }

    static MouseButtonScriptCallback ownMouseButtonCallback(sol::this_state ts, input::MouseController &mc,
                                                            sol::protected_function fn) {
        auto *registry = scripting::callbackRegistry(ts.L);
        if (!registry) return {};
        return registry->own<void(int, float, float)>(
            [fn = std::move(fn), &mc](int btn, float x, float y) {
                fn(&mc, mouseButtonIdstring(mc, btn), x, y);
            });
    }

    // Release all sol::protected_function callbacks held in the trigger maps while the lua_State is
    // still alive (called from ScriptEngine teardown/resetForExec). Leaving these to the statics'
    // atexit destructors unrefs a dead lua_State -> access-violation crash (InputBinding.cpp:30).
    //
    // MouseController's event callbacks capture sol::protected_function too, and the controller
    // outlives the Lua state on shutdown (Engine destroys InputSystem after ScriptEngine), so their
    // std::functions would unref a closed state for the same reason. They are per-controller, not in
    // the maps above, hence the explicit reset here.
    void clearInputTriggers() {
        s_triggers.clear();
        s_ctrlTriggers.clear();
        s_axisTriggers.clear();

        if (auto* inputSystem = input::InputSystem::instance()) {
            if (auto* mouse = inputSystem->mouse()) {
                mouse->setMouseMoveCallback(nullptr);
                mouse->setMousePressCallback(nullptr);
                mouse->setMouseReleaseCallback(nullptr);
                mouse->setMouseClickCallback(nullptr);
                mouse->setMouseDoubleClickCallback(nullptr);
            }
        }
    }

    // Build a Lua array of button-name Idstrings from raw hashes (for *_list).
    static sol::table hashesToTable(sol::this_state ts, const std::vector<uint64_t>& hashes) {
        sol::state_view l(ts);
        sol::table t = l.create_table();
        int i = 1;
        for (uint64_t h : hashes) t[i++] = core::Idstring(h);
        return t;
    }

    static sol::table makeZeroVec(sol::this_state ts) {
        sol::state_view l(ts);
        sol::table v = l.create_table();
        v["x"] = 0.f;
        v["y"] = 0.f;
        v["z"] = 0.f;
        return v;
    }

    static sol::table emptyTable(sol::this_state ts) {
        return sol::state_view(ts).create_table();
    }

    // An input identifier can arrive as an Idstring (named buttons/axes), a number (a
    // gamepad button INDEX — Diesel's gamepad wrappers call has_button(2) etc.), or a
    // raw string. Numbers hash their decimal text so index N matches the button "N".
    static uint64_t idHash(const sol::object &obj) {
        if (obj.is<core::Idstring>()) return obj.as<core::Idstring>().raw_hash();
        if (obj.get_type() == sol::type::number)
            return core::math::Hash64::hashString(std::to_string(static_cast<int>(obj.as<double>())), 0);
        if (obj.get_type() == sol::type::string)
            return core::math::Hash64::hashString(obj.as<std::string>(), 0);
        return 0;
    }

    void updateInputTriggers() {
        // Snapshot so a callback that adds/removes triggers can't invalidate iteration. Reuse the
        // snapshot storage across frames instead of copying the whole trigger maps each frame.
        struct VirtualTriggerSnapshot {
            input::VirtualController* controller;
            Trigger trigger;
        };
        struct ControllerTriggerSnapshot {
            input::Controller* controller;
            Trigger trigger;
        };
        struct AxisTriggerSnapshot {
            input::VirtualController* controller;
            AxisTrigger trigger;
        };
        static std::vector<VirtualTriggerSnapshot> vcSnapshot;
        static std::vector<ControllerTriggerSnapshot> ctrlSnapshot;
        static std::vector<AxisTriggerSnapshot> axisSnapshot;

        vcSnapshot.clear();
        for (auto& [vc, triggers] : s_triggers)
            for (auto& t : triggers)
                vcSnapshot.push_back({vc, t});
        for (auto& snapshot : vcSnapshot) {
            auto* vc = snapshot.controller;
            if (!vc->enabled()) continue;
            auto& t = snapshot.trigger;
            if (t.onRelease ? vc->released(t.buttonHash) : vc->pressed(t.buttonHash))
                t.callback();
        }

        ctrlSnapshot.clear();
        for (auto& [c, triggers] : s_ctrlTriggers)
            for (auto& t : triggers)
                ctrlSnapshot.push_back({c, t});
        for (auto& snapshot : ctrlSnapshot) {
            auto* c = snapshot.controller;
            auto& t = snapshot.trigger;
            if (t.onRelease ? c->released(t.buttonHash) : c->pressed(t.buttonHash))
                t.callback();
        }

        // Axis callbacks: fire with the live axis vector while it is non-zero. The registered Lua
        // closure expects (axis_id, controller_name, axis); it only reads the axis (3rd) argument.
        static const uint64_t s_lookHash = core::math::Hash64::hashString("look", 0);
        bool hasLook = false;
        axisSnapshot.clear();
        for (auto& [vc, triggers] : s_axisTriggers)
            for (auto& t : triggers)
                axisSnapshot.push_back({vc, t});
        for (auto& snapshot : axisSnapshot) {
            auto* vc = snapshot.controller;
            if (!vc->enabled()) continue;
            auto& t = snapshot.trigger;
            if (t.axisHash == s_lookHash) hasLook = true;
            const core::math::Vector3 v = vc->axis(t.axisHash);
            if (v.x == 0.f && v.y == 0.f && v.z == 0.f) continue;
            t.callback(core::Idstring(t.axisHash), vc->name(), v);
        }
        // Do not retain callback handles in a static snapshot across frames/script teardown.
        vcSnapshot.clear();
        ctrlSnapshot.clear();
        axisSnapshot.clear();
        // Capture the mouse only while the fps camera is consuming look input (i.e. in first-person
        // play), so the cursor stays free for menus.
        input::InputSystem::instance()->setWantMouseCapture(hasLook);
    }

    void registerInput(sol::state_view &lua) {
        lua.new_usertype<input::Controller>(
            "Controller",
            sol::no_constructor,
            "type", &input::Controller::type,
            "connected", &input::Controller::connected,
            "num_buttons", &input::Controller::numButtons,
            "num_axes", &input::Controller::numAxes,
            "button_name", &input::Controller::buttonName,
            "axis_name", &input::Controller::axisName,
            "device_id", &input::Controller::deviceId,
            "down", [](const input::Controller &c, const sol::object &id) { return c.down(idHash(id)); },
            "pressed", [](const input::Controller &c, const sol::object &id) { return c.pressed(idHash(id)); },
            "released", [](const input::Controller &c, const sol::object &id) { return c.released(idHash(id)); },
            "button", [](const input::Controller &c, const sol::object &id) { return c.button(idHash(id)); },
            "axis", [](input::Controller &c, const sol::object &id) { return c.axis(idHash(id)); },
            "down_list", [](input::Controller &c, sol::this_state ts) { return hashesToTable(ts, c.downHashes()); },
            "pressed_list", [](input::Controller &c, sol::this_state ts) { return hashesToTable(ts, c.pressedHashes()); },
            "released_list", [](input::Controller &c, sol::this_state ts) { return hashesToTable(ts, c.releasedHashes()); },
            "any_pressed", &input::Controller::anyPressed,
            "any_released", &input::Controller::anyReleased,
            "any_down", &input::Controller::anyDown,
            "has_button", [](const input::Controller &c, const sol::object &id) { return c.hasButton(idHash(id)); },
            "has_axis", [](const input::Controller &c, const sol::object &id) { return c.hasAxis(idHash(id)); },
            "alive", &input::Controller::alive,
            "mouse_pos", [](input::Controller &c, const sol::this_state ts) { return c.mousePos(); },
            "button_name_str", [](const input::Controller &c, const core::Idstring &id) -> std::string {
                auto name = c.buttonNameStr(id.raw_hash());
                if (!name.empty()) return name;
                return id.s();
            },
            "button_index", [](const input::Controller &c, const core::Idstring &id) {
                return c.buttonIndex(id.raw_hash());
            },
            "add_trigger", [](input::Controller &c, sol::object buttonObj, sol::protected_function cb,
                              sol::this_state ts) -> int {
                int id = ++s_nextTriggerId;
                s_ctrlTriggers[&c].push_back({id, idHash(buttonObj), ownTriggerCallback(ts, std::move(cb)), false});
                return id;
            },
            "add_release_trigger", [](input::Controller &c, sol::object buttonObj, sol::protected_function cb,
                                      sol::this_state ts) -> int {
                int id = ++s_nextTriggerId;
                s_ctrlTriggers[&c].push_back({id, idHash(buttonObj), ownTriggerCallback(ts, std::move(cb)), true});
                return id;
            },
            "remove_trigger", [](input::Controller &c, sol::object idObj) {
                auto it = s_ctrlTriggers.find(&c);
                if (it == s_ctrlTriggers.end()) return;
                int id = idObj.is<int>() ? idObj.as<int>() : 0;
                auto &vec = it->second;
                vec.erase(std::remove_if(vec.begin(), vec.end(),
                    [id](const Trigger &t) { return t.id == id; }), vec.end());
            },
            "clear_triggers", [](input::Controller &c) { s_ctrlTriggers.erase(&c); }
        );

        lua.new_usertype<input::MouseController>(
            "MouseController",
            sol::no_constructor,
            sol::base_classes, sol::bases<input::Controller>(),
            "mouse_move", [](input::MouseController& mc, sol::object cb, sol::this_state ts) {
                if (cb.is<sol::protected_function>()) {
                    auto handle = ownMouseMoveCallback(ts, mc, cb.as<sol::protected_function>());
                    mc.setMouseMoveCallback([handle](float x, float y) { handle(x, y); });
                } else {
                    mc.setMouseMoveCallback(nullptr);
                }
            },
            "mouse_press", [](input::MouseController& mc, sol::object cb, sol::this_state ts) {
                if (cb.is<sol::protected_function>()) {
                    auto handle = ownMouseButtonCallback(ts, mc, cb.as<sol::protected_function>());
                    mc.setMousePressCallback([handle](int btn, float x, float y) { handle(btn, x, y); });
                } else {
                    mc.setMousePressCallback(nullptr);
                }
            },
            "mouse_release", [](input::MouseController& mc, sol::object cb, sol::this_state ts) {
                if (cb.is<sol::protected_function>()) {
                    auto handle = ownMouseButtonCallback(ts, mc, cb.as<sol::protected_function>());
                    mc.setMouseReleaseCallback([handle](int btn, float x, float y) { handle(btn, x, y); });
                } else {
                    mc.setMouseReleaseCallback(nullptr);
                }
            },
            "mouse_click", [](input::MouseController& mc, sol::object cb, sol::this_state ts) {
                if (cb.is<sol::protected_function>()) {
                    auto handle = ownMouseButtonCallback(ts, mc, cb.as<sol::protected_function>());
                    mc.setMouseClickCallback([handle](int btn, float x, float y) { handle(btn, x, y); });
                } else {
                    mc.setMouseClickCallback(nullptr);
                }
            },
            "mouse_double_click", [](input::MouseController& mc, sol::object cb, sol::this_state ts) {
                if (cb.is<sol::protected_function>()) {
                    auto handle = ownMouseButtonCallback(ts, mc, cb.as<sol::protected_function>());
                    mc.setMouseDoubleClickCallback([handle](int btn, float x, float y) { handle(btn, x, y); });
                } else {
                    mc.setMouseDoubleClickCallback(nullptr);
                }
            }
        );

        lua.new_usertype<input::VirtualController>(
            "VirtualController",
            sol::no_constructor,
            "clear_connections", &input::VirtualController::clearConnections,
            "connect", [](input::VirtualController &vc, sol::variadic_args va) {
                if (va.size() < 3) return;

                sol::object src_obj = va[0];
                bool src_is_vc = src_obj.is<input::VirtualController *>();
                bool src_is_ctrl = src_obj.is<input::Controller *>();
                if (!src_is_vc && !src_is_ctrl) return;

                const uint64_t H_AXIS = core::math::Hash64::hashString("axis", 0);
                const uint64_t H_BUTTON = core::math::Hash64::hashString("button", 0);
                const uint64_t H_RANGE = core::math::Hash64::hashString("range", 0);

                auto num = [&](size_t i) -> float {
                    return (i < va.size() && va[i].get_type() == sol::type::number)
                               ? static_cast<float>(va[i].as<double>()) : 0.f;
                };
                auto setSrc = [&](input::VirtualController::AxisMapping &m) {
                    if (src_is_ctrl) m.m_src = src_obj.as<input::Controller *>();
                    else m.m_src = src_obj.as<input::VirtualController *>();
                };
                auto doButton = [&](uint64_t from, uint64_t to) {
                    if (!from || !to) return;
                    if (src_is_ctrl) vc.connectButton(src_obj.as<input::Controller *>(), from, to);
                    else vc.connectButton(src_obj.as<input::VirtualController *>(), from, to);
                };

                if (va.size() == 3) { doButton(idHash(va[1]), idHash(va[2])); return; }

                const uint64_t src_type = idHash(va[1]);
                const uint64_t src_input = idHash(va[2]);

                // Button source: either button→axis (WASD → "move"/"look") or button→button.
                if (src_type == H_BUTTON) {
                    const uint64_t d3 = idHash(va[3]);
                    if (d3 == H_AXIS) {
                        // src,"button",name,"axis",conn,component,"range",destMin,destMax
                        input::VirtualController::AxisMapping m;
                        setSrc(m); m.m_srcInput = src_input; m.m_srcIsButton = true;
                        m.m_destAxis = idHash(va[4]);
                        m.m_destComponent = static_cast<int>(num(5));
                        m.m_destMin = num(7); m.m_destMax = num(8);
                        vc.connectAxis(m);
                    } else if (va.size() >= 8 && idHash(va[6]) == H_BUTTON) {
                        // src,"button",name,"range",0,1,"button",dest,"range",0,1
                        doButton(src_input, idHash(va[7]));
                    }
                    return;
                }

                // Axis source: mouse → "look" (full), or an axis component mapping.
                if (src_type == H_AXIS) {
                    if (idHash(va[3]) == H_RANGE && va.size() >= 11) {
                        // src,"axis",name,"range",srcMin,srcMax,"axis",conn,"range",destMin,destMax
                        input::VirtualController::AxisMapping m;
                        setSrc(m); m.m_srcInput = src_input; m.m_srcComponent = -1;
                        m.m_srcMin = num(4); m.m_srcMax = num(5);
                        m.m_destAxis = idHash(va[7]); m.m_destComponent = -1;
                        m.m_destMin = num(9); m.m_destMax = num(10);
                        vc.connectAxis(m);
                    } else if (va[3].get_type() == sol::type::number && va.size() >= 13) {
                        // src,"axis",name,dir,"range",r1,r2,"axis",conn,comp,"range",destMin,destMax
                        input::VirtualController::AxisMapping m;
                        setSrc(m); m.m_srcInput = src_input;
                        m.m_srcComponent = static_cast<int>(num(3));
                        m.m_srcMin = num(5); m.m_srcMax = num(6);
                        m.m_destAxis = idHash(va[8]);
                        m.m_destComponent = static_cast<int>(num(9));
                        m.m_destMin = num(11); m.m_destMax = num(12);
                        vc.connectAxis(m);
                    }
                }
            },
            "connected", &input::VirtualController::connected,
            "alive", &input::VirtualController::alive,
            "type", &input::VirtualController::type,
            "num_buttons", &input::VirtualController::numButtons,
            "num_axes", &input::VirtualController::numAxes,
            "add_axis", [](input::VirtualController &v, sol::object o) {
                v.addDeclaredAxis(idHash(o));
            },
            "has_axis", [](const input::VirtualController &v, const sol::object &o) { return v.hasAxis(idHash(o)); },
            "has_button",
            [](const input::VirtualController &v, const sol::object &o) { return v.hasButton(idHash(o)); },
            "set_enabled", &input::VirtualController::setEnabled,
            "enabled", &input::VirtualController::enabled,
            "clear_triggers", [](input::VirtualController &v) {
                s_triggers.erase(&v);
            },
            "clear_axis_triggers", [](input::VirtualController &v) {
                s_axisTriggers.erase(&v);
            },
            "add_trigger", [](input::VirtualController &v, sol::object buttonObj, sol::protected_function cb,
                              sol::this_state ts) -> int {
                int id = ++s_nextTriggerId;
                s_triggers[&v].push_back({id, idHash(buttonObj), ownTriggerCallback(ts, std::move(cb))});
                return id;
            },
            "add_release_trigger", [](input::VirtualController &v, sol::object buttonObj, sol::protected_function cb,
                                      sol::this_state ts) -> int {
                int id = ++s_nextTriggerId;
                s_triggers[&v].push_back({id, idHash(buttonObj), ownTriggerCallback(ts, std::move(cb)), true});
                return id;
            },
            "add_axis_trigger",
            [](input::VirtualController &v, sol::object axisId, sol::protected_function cb,
               sol::this_state ts) -> int {
                // The fps camera re-registers its "look" callback every frame; the wrapper clears
                // axis triggers each frame too, but keep one-per-axis defensively so a missed clear
                // can't accumulate duplicate look triggers (which would multiply mouse sensitivity).
                const uint64_t h = idHash(axisId);
                auto &vec = s_axisTriggers[&v];
                vec.erase(std::remove_if(vec.begin(), vec.end(),
                    [h](const AxisTrigger &t) { return t.axisHash == h; }), vec.end());
                int id = ++s_nextTriggerId;
                vec.push_back({id, h, ownAxisTriggerCallback(ts, std::move(cb))});
                return id;
            },
            "remove_trigger", [](input::VirtualController &v, sol::object idObj) {
                auto it = s_triggers.find(&v);
                if (it == s_triggers.end()) return;
                int id = idObj.is<int>() ? idObj.as<int>() : 0;
                auto &vec = it->second;
                vec.erase(std::remove_if(vec.begin(), vec.end(),
                    [id](const Trigger &t) { return t.id == id; }), vec.end());
            },
            "down", [](const input::VirtualController &v, const sol::object &o) { return v.down(idHash(o)); },
            "pressed", [](const input::VirtualController &v, const sol::object &o) { return v.pressed(idHash(o)); },
            "released", [](const input::VirtualController &v, const sol::object &o) { return v.released(idHash(o)); },
            "touch", [](const input::VirtualController &v, sol::object) { return v.touch(); },
            "touch_pressed", [](const input::VirtualController &v, sol::object) { return v.touchPressed(); },
            "touch_released", [](const input::VirtualController &v, sol::object) { return v.touchReleased(); },
            "button", [](const input::VirtualController &v, const sol::object &o) { return v.button(idHash(o)); },
            "axis", [](input::VirtualController &v, sol::object o) {
                return v.axis(idHash(o));
            },
            "down_list", [](input::VirtualController &v, sol::this_state ts) { return hashesToTable(ts, v.downHashes()); },
            "pressed_list", [](input::VirtualController &v, sol::this_state ts) { return hashesToTable(ts, v.pressedHashes()); },
            "released_list", [](input::VirtualController &v, sol::this_state ts) { return hashesToTable(ts, v.releasedHashes()); }
        );

        lua.new_usertype<input::InputSystem>(
            "InputSystem",
            sol::no_constructor,
            "keyboard", &input::InputSystem::keyboard,
            "mouse", &input::InputSystem::mouse,
            "num_controllers", &input::InputSystem::numControllers,
            "num_real_controllers", &input::InputSystem::numRealControllers,
            "controller", &input::InputSystem::controller,
            "create_virtual_controller", &input::InputSystem::createVirtualController,
            "destroy_virtual_controller", &input::InputSystem::destroyVirtualController
        );

        lua["Input"] = input::InputSystem::instance();
    }
}
