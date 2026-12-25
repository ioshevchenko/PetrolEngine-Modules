#include "SteamBinding.hpp"

#include "core/Idstring.hpp"
#include "core/Manager/PackageManager.hpp"
#include "network/CurlRequestHandler.hpp"

#include <cstdint>
#include <cstdio>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace scripting::bindings {
#ifndef PETROL_ENABLE_STEAM
    namespace {
        std::vector<std::function<void()>> s_deferredCallbacks;

        sol::table makeEmptyTable(sol::state_view lua) {
            return lua.create_table();
        }

        sol::table makeUser(sol::state_view lua, const std::string& id) {
            sol::table u = lua.create_table();
            u.set_function("id", [id](sol::object) { return id; });
            u.set_function("tostring", [id](sol::object) { return id; });
            u.set_function("account_id", [](sol::object) -> uint32_t { return 0; });
            u.set_function("name", [](sol::object) -> std::string { return "Player"; });
            u.set_function("username", [](sol::object) -> std::string { return "Player"; });
            u.set_function("state", [](sol::object) -> std::string { return "offline"; });
            u.set_function("rich_presence", [](sol::object, const std::string&) -> std::string { return {}; });
            u.set_function("playing_this", [](sol::object) { return false; });
            u.set_function("ingame", [](sol::object) { return false; });
            u.set_function("type", [](sol::object) -> core::Idstring { return core::Idstring("STEAM"); });
            u.set_function("playing_id", [](sol::object) -> std::string { return "0"; });
            u.set_function("lobby", [](sol::object) -> sol::object { return sol::lua_nil; });
            u.set_function("invite", [](sol::object, sol::object) {});
            u.set_function("open_overlay", [](sol::object, sol::object) {});
            return u;
        }

        sol::table makeSAHandler(sol::state_view lua) {
            sol::table a = lua.create_table();
            a.set_function("init", [] { return true; });
            a.set_function("initialized", [] { return true; });
            a.set_function("store_data", [] {});
            a.set_function("clear_all_stats", [] {});
            a.set_function("has_stat", [](sol::object, const std::string&) { return false; });
            a.set_function("has_stat_float", [](sol::object, const std::string&) { return false; });
            a.set_function("set_stat", [](sol::object, const std::string&, int32_t) {});
            a.set_function("set_stat_float", [](sol::object, const std::string&, float) {});
            a.set_function("set_stat_avgrate", [](sol::object, const std::string&, float, double) {});
            a.set_function("set_stats", [](sol::object, sol::table) {});
            a.set_function("get_stat", [](sol::object, const std::string&) -> int32_t { return 0; });
            a.set_function("get_stat_float", [](sol::object, const std::string&) -> double { return 0.0; });
            a.set_function("get_global_stat", [](sol::object, const std::string&, sol::object) -> int32_t { return 0; });
            a.set_function("get_global_stat_float", [](sol::object, const std::string&, sol::object) -> double { return 0.0; });
            a.set_function("get_lifetime_stat", [](sol::object, const std::string&) -> int32_t { return 0; });
            a.set_function("refresh_global_stats", [](sol::object) {});
            a.set_function("refresh_global_stats_cb", [](sol::object, sol::object) {});
            a.set_function("refresh_global_stats_callback", [](sol::object, sol::object) {});
            a.set_function("initialized_callback", [](sol::object, sol::object) {});
            a.set_function("achievement_store_callback", [](sol::object, sol::object) {});
            a.set_function("set_achievement", [](sol::object, const std::string&) {});
            a.set_function("grant_achievement", [](sol::object, const std::string&) {});
            a.set_function("achievement_attribute", [](sol::object, const std::string&, const std::string&) -> std::string { return {}; });
            a.set_function("clear_achievement", [](sol::object, const std::string&) {});
            a.set_function("remove_achievement", [](sol::object, const std::string&) {});
            a.set_function("has_achievement", [](sol::object, const std::string&) { return false; });
            a.set_function("achievement_unlock_time", [](sol::object, const std::string&) -> uint32_t { return 0; });
            a.set_function("achievement_achieved_percent", [](sol::object, const std::string&) -> double { return 0.0; });
            a.set_function("achievement_icon", [](sol::object, const std::string&) -> int { return 0; });
            a.set_function("indicate_achievement_progress", [](sol::object, const std::string&, uint32_t, uint32_t) {});
            a.set_function("friends_achievements_cache", [](sol::object, sol::object) {});
            a.set_function("start_using_friends_achievements_cache", [](sol::object, sol::object) {});
            a.set_function("friends_achievements_clear", [](sol::object) {});
            a.set_function("stop_using_friends_achievements_cache", [](sol::object) {});
            a.set_function("friends_with_achievement", [](sol::object, sol::variadic_args) {});
            a.set_function("concurrent_users_callback", [](sol::object, sol::object) {});
            a.set_function("get_concurrent_users", [](sol::object) -> int { return 0; });
            (void)lua;
            return a;
        }

        sol::table makeLBHandler(sol::state_view lua) {
            sol::table lb = lua.create_table();
            lb.set_function("register_storage_done_callback", [](sol::object, sol::object) {});
            lb.set_function("register_mappings_done_callback", [](sol::object, sol::object) {});
            lb.set_function("request_storage", [](sol::object, sol::variadic_args) {});
            lb.set_function("request_upload", [](sol::object, sol::variadic_args) {});
            return lb;
        }

        sol::table makeVoipHandler(sol::state_view lua) {
            sol::table v = lua.create_table();
            v.set_function("set_out_volume", [](sol::object, sol::variadic_args) {});
            v.set_function("set_global_volume", [](sol::object, sol::variadic_args) {});
            v.set_function("global_volume", [](sol::object) -> double { return 0.0; });
            v.set_function("open", [](sol::object, sol::variadic_args) {});
            v.set_function("close", [](sol::object, sol::variadic_args) {});
            v.set_function("start_recording", [](sol::object, sol::variadic_args) {});
            v.set_function("stop_recording", [](sol::object, sol::variadic_args) {});
            v.set_function("update", [](sol::object, sol::variadic_args) {});
            v.set_function("voice_receivers_playing", [lua](sol::object) mutable -> sol::table { return lua.create_table(); });
            v.set_function("get_voice_receivers_playing", [lua](sol::object) mutable -> sol::table { return lua.create_table(); });
            v.set_function("add_receiver", [](sol::object, sol::variadic_args) { return false; });
            v.set_function("remove_receiver", [](sol::object, sol::variadic_args) {});
            v.set_function("set_voice_receiver_muted", [](sol::object, sol::variadic_args) {});
            v.set_function("mute_voice_receiver", [](sol::object, sol::variadic_args) {});
            v.set_function("voice_receiver_muted", [](sol::object, sol::variadic_args) { return false; });
            v.set_function("is_voice_receiver_muted", [](sol::object, sol::variadic_args) { return false; });
            v.set_function("set_voice_receiver_volume", [](sol::object, sol::variadic_args) {});
            v.set_function("voice_receiver_volume", [](sol::object, sol::variadic_args) { return 0.0; });
            return v;
        }

        sol::table makeLobby(sol::state_view lua) {
            sol::table lobby = lua.create_table();
            lobby.set_function("id", [](sol::object) -> std::string { return {}; });
            lobby.set_function("owned", [](sol::object) { return false; });
            lobby.set_function("owner_id", [](sol::object) -> std::string { return {}; });
            lobby.set_function("lobby_hash", [](sol::object) -> int64_t { return 0; });
            lobby.set_function("get_lobby_data", [](sol::object, const std::string&) -> std::string { return {}; });
            lobby.set_function("key_value", [](sol::object, const std::string&, sol::object) -> std::string { return {}; });
            lobby.set_function("request_data", [](sol::object, sol::variadic_args) {});
            lobby.set_function("setup_callback", [](sol::object, sol::variadic_args) {});
            lobby.set_function("set_lobby_data", [](sol::object, sol::variadic_args) {});
            lobby.set_function("delete_lobby_data", [](sol::object, sol::variadic_args) {});
            lobby.set_function("set_member_data", [](sol::object, sol::variadic_args) {});
            lobby.set_function("get_member_data", [](sol::object, sol::variadic_args) -> std::string { return {}; });
            lobby.set_function("set_lobby_type", [](sol::object, sol::variadic_args) {});
            lobby.set_function("lobby_type", [](sol::object) -> int { return 0; });
            lobby.set_function("set_joinable", [](sol::object, sol::variadic_args) {});
            lobby.set_function("set_member_limit", [](sol::object, sol::variadic_args) {});
            lobby.set_function("member_limit", [](sol::object) -> int { return 0; });
            lobby.set_function("lobby_members", [lua](sol::object) mutable -> sol::table { return lua.create_table(); });
            lobby.set_function("send_message", [](sol::object, sol::variadic_args) {});
            lobby.set_function("leave_lobby", [](sol::object, sol::variadic_args) {});
            lobby.set_function("publish", [](sol::object, sol::variadic_args) {});
            lobby.set_function("publish_server_details", [](sol::object, sol::variadic_args) {});
            lobby.set_function("get_server_details", [](sol::object) -> sol::object { return sol::lua_nil; });
            lobby.set_function("setup_callbacks", [](sol::object, sol::variadic_args) {});
            return lobby;
        }

        template <typename... Args>
        void deferCallback(sol::object cbObj, Args... args) {
            if (cbObj.get_type() != sol::type::function) return;
            sol::protected_function fn = cbObj.as<sol::protected_function>();
            s_deferredCallbacks.emplace_back([fn = std::move(fn), args...]() mutable {
                auto r = fn(args...);
                if (!r.valid()) {
                    sol::error e = r;
                    std::printf("[Steam] stub callback error: %s\n", e.what());
                }
            });
        }

        void registerSteamTable(sol::state_view& lua) {
            sol::table s = lua.create_named_table("Steam");
            s["SMALL_AVATAR"]  = 0;
            s["MEDIUM_AVATAR"] = 1;
            s["LARGE_AVATAR"]  = 2;
            s["type_name"]     = "Steam";

            s.set_function("logged_on", [](sol::object) { return false; });
            s.set_function("init", [](sol::object) {});
            s.set_function("userid", [](sol::object) -> std::string { return "0"; });
            s.set_function("username", [](sol::object, sol::variadic_args) -> std::string { return "Player"; });
            s.set_function("is_product_owned", [](sol::object, sol::variadic_args) { return false; });
            s.set_function("is_app_installed", [](sol::object, sol::variadic_args) { return true; });
            s.set_function("is_product_installed", [](sol::object, sol::variadic_args) { return true; });
            s.set_function("is_user_in_source", [](sol::object, sol::variadic_args) { return true; });
            s.set_function("is_user_product_owned", [](sol::object, sol::variadic_args) { return true; });
            s.set_function("ugc_handler", [](sol::object) -> sol::object { return sol::lua_nil; });
            s.set_function("sa_handler", [lua](sol::object) mutable -> sol::table {
                return makeSAHandler(lua);
            });
            s.set_function("lb_handler", [lua](sol::object) mutable -> sol::table {
                return makeLBHandler(lua);
            });
            s.set_function("voip_handler", [lua](sol::object) mutable -> sol::table {
                return makeVoipHandler(lua);
            });
            s.set_function("request_listener", [](sol::object, sol::variadic_args) {});
            s.set_function("error_listener", [](sol::object, sol::variadic_args) {});
            s.set_function("overlay_listener", [](sol::object, sol::variadic_args) {});
            s.set_function("overlay_open", [](sol::object, sol::variadic_args) { return false; });
            s.set_function("overlay_enabled", [](sol::object) { return false; });
            s.set_function("overlay_activate", [](sol::object, sol::variadic_args) {});
            s.set_function("set_connect_string", [](sol::object, sol::variadic_args) {});
            s.set_function("set_playing", [](sol::object, sol::variadic_args) {});
            s.set_function("set_rich_presence", [](sol::object, sol::variadic_args) { return false; });
            s.set_function("server_time", [](sol::object) -> int64_t { return 0; });
            s.set_function("clear_rich_presence", [](sol::object, sol::variadic_args) {});
            s.set_function("set_played_with", [](sol::object, sol::variadic_args) {});
            s.set_function("friends", [lua](sol::object) mutable -> sol::table { return makeEmptyTable(lua); });
            s.set_function("coplay_friends", [lua](sol::object) mutable -> sol::table { return makeEmptyTable(lua); });
            s.set_function("friend_avatar", [](sol::object, sol::variadic_args) {});
            s.set_function("user", [lua](sol::object, sol::object idObj) mutable -> sol::table {
                std::string id;
                if (idObj.is<std::string>()) id = idObj.as<std::string>();
                else if (idObj.is<double>()) id = std::to_string(static_cast<long long>(idObj.as<double>()));
                return makeUser(lua, id);
            });
            s.set_function("create_ticket", [](sol::object, sol::variadic_args) -> std::string { return {}; });
            s.set_function("begin_ticket_session", [](sol::object, sol::variadic_args) { return false; });
            s.set_function("end_ticket_session", [](sol::object, sol::variadic_args) {});
            s.set_function("destroy_ticket", [](sol::object, sol::variadic_args) {});
            s.set_function("change_ticket_callback", [](sol::object, sol::variadic_args) {});
            s.set_function("create_lobby", [](sol::object, sol::object cb, sol::variadic_args) {
                deferCallback(cb, std::string("failed"), sol::object(sol::lua_nil));
            });
            s.set_function("join_lobby", [](sol::object, sol::object, sol::object cb, sol::variadic_args) {
                deferCallback(cb, std::string("failed"), sol::object(sol::lua_nil));
            });
            s.set_function("lobby", [lua](sol::object, sol::variadic_args) mutable -> sol::table {
                return makeLobby(lua);
            });
            s.set_function("inventory_load", [lua](sol::object, sol::variadic_args va) mutable {
                if (va.size() > 0 && va[va.size() - 1].get_type() == sol::type::function) {
                    deferCallback(sol::object(va[va.size() - 1]), sol::object(sol::lua_nil), lua.create_table());
                }
            });
            s.set_function("inventory_reward", [lua](sol::object, sol::variadic_args va) mutable {
                if (va.size() > 0 && va[0].get_type() == sol::type::function) {
                    deferCallback(sol::object(va[0]), sol::object(sol::lua_nil), lua.create_table());
                }
            });
            s.set_function("inventory_reward_unlock", [lua](sol::object, sol::variadic_args va) mutable {
                if (va.size() > 0 && va[va.size() - 1].get_type() == sol::type::function) {
                    deferCallback(sol::object(va[va.size() - 1]), sol::object(sol::lua_nil),
                                  lua.create_table(), lua.create_table());
                }
            });
            s.set_function("inventory_reward_open", [lua](sol::object, sol::variadic_args va) mutable {
                if (va.size() > 0 && va[va.size() - 1].get_type() == sol::type::function) {
                    deferCallback(sol::object(va[va.size() - 1]), sol::object(sol::lua_nil),
                                  lua.create_table(), lua.create_table());
                }
            });
            s.set_function("inventory_reward_promo", [lua](sol::object, sol::variadic_args va) mutable {
                if (va.size() > 0 && va[va.size() - 1].get_type() == sol::type::function) {
                    deferCallback(sol::object(va[va.size() - 1]), sol::object(sol::lua_nil), lua.create_table());
                }
            });
            s.set_function("inventory_signature_create", [](sol::object, sol::variadic_args va) {
                if (va.size() > 0 && va[va.size() - 1].get_type() == sol::type::function) {
                    deferCallback(sol::object(va[va.size() - 1]), sol::object(sol::lua_nil), std::string());
                }
            });
            s.set_function("inventory_signature_verify", [](sol::object, sol::variadic_args va) {
                if (va.size() > 0 && va[va.size() - 1].get_type() == sol::type::function) {
                    deferCallback(sol::object(va[va.size() - 1]), std::string("no_backend"));
                }
            });
            s.set_function("http_request", [](sol::object, sol::variadic_args) {});
            s.set_function("http_request_post", [](sol::object, sol::variadic_args) {});
            s.set_function("http_request_put", [](sol::object, sol::variadic_args) {});
        }
    }

    sol::table makeSteamStubUser(sol::state_view lua, const std::string& id) {
        return makeUser(lua, id);
    }

    void deferSteamCallback(std::function<void()> fn) {
        s_deferredCallbacks.emplace_back(std::move(fn));
    }

    void drainSteamDeferredCallbacks() {
        if (s_deferredCallbacks.empty()) return;
        std::vector<std::function<void()>> batch;
        batch.swap(s_deferredCallbacks);
        for (auto& fn : batch) fn();
    }

    void clearSteamStubCallbacks() {
        network::request::CurlRequestHandler::clearAllCallbacks();
        s_deferredCallbacks.clear();
    }

    void registerSteam(sol::state_view& lua) {
        auto* pm = core::manager::PackageManager::instance();
        if (pm && pm->format() == core::package::PackageFormat::Crate) {
            // 3.0 crates: distributionwrapper.lua builds the `Steam` facade from `Distribution`.
            lua["Steam"] = sol::lua_nil;
        } else {
            registerSteamTable(lua);
        }
    }
#endif
}
