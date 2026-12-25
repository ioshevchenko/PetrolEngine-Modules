#include "SteamBinding.hpp"
#include "SteamLuaApi.hpp"
#include "Steam.hpp"
#include "SteamLobby.hpp"
#include "LobbyBrowser.hpp"
#include "SAHandler.hpp"
#include "LBHandler.hpp"
#include "VoipHandler.hpp"
#include "InventoryHandler.hpp"
#include "network/CurlRequestHandler.hpp"
#include "diesel/network/RpcManager.hpp"
#include "NetworkBinding.hpp"
#include "ScriptCallbackBinding.hpp"
#include <span>
#include "render/IRenderer.hpp"
#include "core/Manager/PackageManager.hpp"
#include <cmath>
#include <cstdio>
#include <ctime>
#include <functional>
#include <optional>
#include <utility>
#include <vector>

namespace scripting::bindings {

    using network::steam::SAHandler;
    using network::steam::LBHandler;
    using network::steam::VoipHandler;

    static network::Steam* s_steamInstance = nullptr;


    // The real Steam inventory API completes asynchronously and invokes its Lua
    // callback on a later frame. Our inventory bindings are stubs, so without
    // firing those callbacks the Lua-side flags (_inventory_is_loading,
    // _inventory_outfit_refresh_in_progress) never clear and
    // NetworkAccountSTEAM:is_ready_to_close() stays false forever — which blocks
    // Setup:block_exec() and hangs heist start on the black loading screen.
    // We queue the callback here and fire it from drainSteamDeferredCallbacks()
    // (pumped once per frame), so it never runs synchronously during init when
    // the managers it touches may not be constructed yet.
    static std::vector<std::function<void()>> s_deferredCallbacks;

    static void deferCallback(std::function<void()> fn) {
        s_deferredCallbacks.emplace_back(std::move(fn));
    }

    // Picks the trailing Lua argument if it is a function (the inventory APIs all
    // take their completion callback as the last parameter). The caller owns it through
    // ownScriptCallback; nothing here keeps a sol reference alive by itself.
    static std::optional<sol::protected_function> trailingCallback(sol::variadic_args& va) {
        if (va.size() == 0) return std::nullopt;
        sol::object last = va[va.size() - 1];
        if (last.get_type() != sol::type::function) return std::nullopt;
        return last.as<sol::protected_function>();
    }

    void drainSteamDeferredCallbacks() {
        // Native SA per-frame update: flushes a pending store_data once.
        network::steam::saHandler().update();
        if (s_deferredCallbacks.empty()) return;
        // Swap out so callbacks that queue further work run next frame, not now.
        std::vector<std::function<void()>> batch;
        batch.swap(s_deferredCallbacks);
        for (auto& fn : batch) fn();
    }

    // Lua passes account ids as SteamID64 strings.
    static uint64 toSteamId(const sol::object& o) {
        if (o.is<std::string>()) { try { return std::stoull(o.as<std::string>()); } catch (...) {} }
        if (o.is<double>())      return static_cast<uint64>(o.as<double>());
        return 0;
    }

    static AppId_t toAppId(const sol::object& appObj) {
        if (appObj.is<int>())    return static_cast<AppId_t>(appObj.as<int>());
        if (appObj.is<double>()) return static_cast<AppId_t>(appObj.as<double>());
        if (appObj.is<std::string>()) {
            try { return static_cast<AppId_t>(std::stoul(appObj.as<std::string>())); } catch (...) {}
        }
        return 0;
    }

    // Diesel-faithful (the original engine returns `!v8 || v8 == 2`): the peer is considered to
    // OWN the app unless Steam definitively reports DoesNotHaveLicense. From a P2P client a remote
    // peer's license is normally NoAuth (a client can't authoritatively verify someone else's
    // licenses), which the original treats as owned. Matching this stops false
    // invalid_character/invalid_job cheater flags for peers on a DLC-unlocker. Backs both
    // Steam:is_user_in_source and Steam:is_user_product_owned (same ISteamUser::UserHasLicenseForApp
    // call under two Lua names).
    static bool userOwnsApp(network::Steam& s, const sol::object& idObj, const sol::object& appObj) {
        CSteamID id(toSteamId(idObj));
        return s.isUserInSource(id, toAppId(appObj)) != k_EUserHasLicenseResultDoesNotHaveLicense;
    }

    void clearSteamStubCallbacks() {
        network::request::CurlRequestHandler::clearAllCallbacks();
        // Drop any pending sol references before the Lua state is torn down.
        s_deferredCallbacks.clear();
        network::steam::saHandler().releaseCallbacks();
        network::steam::inventoryHandler().clear();
        // Close the voice playback device while the module is still loaded. VoipHandler is a
        // process-wide static whose destructor runs inside DllMain(DLL_PROCESS_DETACH) during
        // FreeLibrary: SDL_CloseAudioDevice waits for the audio thread there, which deadlocks
        // against the Windows loader lock. Closing it here (Lua teardown / setup swap) joins the
        // audio thread on the normal main-thread path; the later static destructor becomes a no-op.
        network::steam::voipHandler().close();
        if (s_steamInstance) {
            s_steamInstance->setOverlayListener(nullptr);
            s_steamInstance->setJoinRequestListener(nullptr, nullptr);
            s_steamInstance->lobby()->clearCallbacks();
            s_steamInstance->clearAuthCallbacks();
            s_steamInstance->clearAvatarCallbacks();
            s_steamInstance = nullptr;
        }
    }

    static void saSetInitCb(SAHandler& h, sol::object cb, sol::this_state ts) {
        if (cb.get_type() == sol::type::function) {
            auto handle = ownScriptCallback<void(const std::string&)>(ts, cb);
            h.initializedCallback([handle](const std::string& msg) { handle(msg); });
        } else {
            h.initializedCallback(nullptr);
        }
    }

    static void saSetStoreCb(SAHandler& h, sol::object cb, sol::this_state ts) {
        if (cb.get_type() == sol::type::function) {
            auto handle = ownScriptCallback<void(const std::string&)>(ts, cb);
            h.statsStoreCallback([handle](const std::string& status) { handle(status); });
        } else {
            h.statsStoreCallback(nullptr);
        }
    }

    static void registerSubHandlers(sol::state_view& lua) {
        // Voice transport: 0x19 is an ordered sub-packet on the peer's RPC connection (the
        // engine fans the same packet to every receiver's connection).
        VoipHandler& voip = network::steam::voipHandler();
        voip.setSendFunction([](uint64_t peer, std::span<const uint8_t> packet) {
            auto& rpc = network::rpc::RpcManager::instance();
            if (!rpc.hasConnection(peer)) return false;
            // Ordered delivery would otherwise queue unboundedly behind a stalled peer.
            const auto status = rpc.sendStatus(peer);
            if (const auto it = status.find("ordered"); it != status.end() && it->second > 64) return false;
            return rpc.sendSubpacket(peer, std::vector<uint8_t>(packet.begin(), packet.end()));
        });
        network::rpc::RpcManager::instance().setVoiceHandler(
            [](uint64_t sender, const uint8_t* data, size_t size) {
                network::steam::voipHandler().receiveVoice(sender, std::span<const uint8_t>(data, size));
            });

        // Lua ids: receiver id = peer:id() (integer); rpc = RpcConnection handle carrying the
        // peer SteamID64. Methods keyed by receiver id, mirroring the native registrar.
        const auto toMuted = [](const sol::object& o) { return o.is<bool>() && o.as<bool>(); };
        lua.new_usertype<VoipHandler>(
            "VoipHandler",
            sol::no_constructor,
            "set_out_volume", &VoipHandler::setOutVolume,
            "set_global_volume", &VoipHandler::setOutVolume,
            "global_volume", &VoipHandler::outVolume,
            "open", &VoipHandler::open,
            "close", &VoipHandler::close,
            "start_recording", &VoipHandler::startRecording,
            "stop_recording", &VoipHandler::stopRecording,
            "update", &VoipHandler::update,
            "voice_receivers_playing", [](VoipHandler& h, sol::this_state ts) {
                sol::table t = sol::state_view(ts).create_table();
                for (const auto& [id, playing] : h.voiceReceiversPlaying()) t[id] = playing;
                return t;
            },
            "get_voice_receivers_playing", [](VoipHandler& h, sol::this_state ts) {
                sol::table t = sol::state_view(ts).create_table();
                for (const auto& [id, playing] : h.voiceReceiversPlaying()) t[id] = playing;
                return t;
            },
            "add_receiver", [toMuted](VoipHandler& h, int id, sol::object rpc, sol::object mute) -> bool {
                uint64_t peer = 0;
                if (rpc.is<RpcConnection>()) peer = rpc.as<RpcConnection&>().remoteId;
                else if (rpc.is<std::string>()) { try { peer = std::stoull(rpc.as<std::string>()); } catch (...) {} }
                return h.addReceiver(id, peer, toMuted(mute));
            },
            "remove_receiver", &VoipHandler::removeReceiver,
            "set_voice_receiver_muted", &VoipHandler::muteVoiceReceiver,
            "mute_voice_receiver", &VoipHandler::muteVoiceReceiver,
            "voice_receiver_muted", &VoipHandler::isVoiceReceiverMuted,
            "is_voice_receiver_muted", &VoipHandler::isVoiceReceiverMuted,
            "set_voice_receiver_volume", &VoipHandler::setVoiceReceiverVolume,
            "voice_receiver_volume", &VoipHandler::voiceReceiverVolume
        );

        lua.new_usertype<LBHandler>(
            "LBHandler",
            sol::no_constructor,
            "register_storage_done_callback", [](LBHandler&, sol::object) {},
            "register_mappings_done_callback", [](LBHandler&, sol::object) {},
            "request_storage", &LBHandler::requestStorage,
            "request_upload", [](LBHandler&, sol::variadic_args) {}
        );
    }

    // Lua stores everything in lobby metadata as strings; integers come over as
    // doubles, so print whole numbers without a trailing ".0".
    static std::string lobbyValueToString(const sol::object& v) {
        if (v.is<std::string>()) return v.as<std::string>();
        if (v.is<bool>())        return v.as<bool>() ? "true" : "false";
        if (v.is<double>()) {
            double d = v.as<double>();
            if (std::floor(d) == d && std::abs(d) < 1e15)
                return std::to_string(static_cast<long long>(d));
            return std::to_string(d);
        }
        return "";
    }

    static void registerSteamLobby(sol::state_view& lua) {
        lua.new_usertype<network::SteamLobby>(
            "SteamLobby",
            sol::no_constructor,
            "id", &network::SteamLobby::id,
            "owned", &network::SteamLobby::owned,
            "owner_id", &network::SteamLobby::ownerId,
            // lobby_hash() -> the lobby's 6-char join-code, computed from the lobby id (see
            // SteamLobby::lobbyHash). This same code is published as lobby/EOS search metadata so
            // peers can look the lobby up by code.
            "lobby_hash", [](network::SteamLobby& lobby) { return lobby.lobbyHash(); },
            // get_lobby_data(key) -> value string; get_lobby_data() -> full table.
            "get_lobby_data", [](network::SteamLobby& lobby, sol::this_state ts, sol::object key) -> sol::object {
                sol::state_view lua(ts);
                if (key.is<std::string>())
                    return sol::make_object(lua, lobby.getLobbyData(key.as<std::string>()));
                sol::table t = lua.create_table();
                for (auto& [k, v] : lobby.allLobbyData()) t[k] = v;
                return t;
            },
            "key_value", [](network::SteamLobby& lobby, const std::string& key) {
                return lobby.keyValue(key);
            },
            // Pre-join metadata query for a foreign lobby (Steam join-game): request_data()
            // asks Steam for the lobby's metadata; setup_callback(fn) fires fn once it arrives.
            "request_data", [](network::SteamLobby& lobby) { lobby.requestData(); },
            "setup_callback", [](network::SteamLobby& lobby, sol::object cb, sol::this_state ts) {
                if (cb.get_type() == sol::type::function) {
                    auto handle = ownScriptCallback<void()>(ts, cb);
                    lobby.setupDataCallback([handle]() { handle(); });
                } else {
                    lobby.setupDataCallback(nullptr);
                }
            },
            // set_lobby_data(table) iterates pairs; set_lobby_data(key, value) sets one.
            "set_lobby_data", [](network::SteamLobby& lobby, sol::object a, sol::object b) -> bool {
                if (a.is<sol::table>()) {
                    for (auto& [k, v] : a.as<sol::table>()) {
                        if (!k.is<std::string>()) continue;
                        lobby.setLobbyData(k.as<std::string>(), lobbyValueToString(v));
                    }
                    return true;
                }
                if (a.is<std::string>())
                    return lobby.setLobbyData(a.as<std::string>(), lobbyValueToString(b));
                return false;
            },
            "delete_lobby_data", &network::SteamLobby::deleteLobbyData,
            "set_member_data", &network::SteamLobby::setMemberData,
            "get_member_data", &network::SteamLobby::getMemberData,
            // set_lobby_type takes a permission name ("public"/"friend"/"private"/"invisible").
            "set_lobby_type", [](network::SteamLobby& lobby, sol::object type) -> bool {
                if (type.is<std::string>()) return lobby.setLobbyTypeByName(type.as<std::string>());
                if (type.is<int>())         return lobby.setLobbyType(type.as<int>());
                return false;
            },
            "lobby_type", [](network::SteamLobby& lobby) { return lobby.lobbyTypeName(); },
            "set_joinable", &network::SteamLobby::setJoinable,
            "set_member_limit", &network::SteamLobby::setMemberLimit,
            "member_limit", &network::SteamLobby::memberLimit,
            "lobby_members", [](network::SteamLobby& lobby, sol::this_state ts) {
                sol::state_view lua(ts);
                auto members = lobby.lobbyMembers();
                sol::table t = lua.create_table();
                for (auto& [id, name] : members)
                    t[id] = name;
                return t;
            },
            "send_message", &network::SteamLobby::sendMessage,
            "leave_lobby", [](network::SteamLobby& lobby) {
                lobby.leaveLobby();
                // NOTE: the original binary does ONLY LeaveLobby here — no RPC
                // teardown, no P2P reset. The set_peer_left RPC queued by Lua before this call
                // must still be delivered over the live P2P connection. P2P cleanup happens later
                // in prepare_stop_network / stop_network (mirrors the original Diesel flow).
            },
            "publish", [](network::SteamLobby& lobby) {
                lobby.publish();
            },
            // Host advertises its SteamID into lobby data; only the lobby owner may call this.
            // get_server_details returns (host_id_str, host_id_obj, owner) where host_id_obj
            // responds to :tostring()/:ip_at_index() with the SteamID so the matchmaking Lua
            // can Network:handshake(host_id:tostring(), nil, "STEAM").
            "publish_server_details", [](network::SteamLobby& lobby, sol::variadic_args) {
                if (auto* s = network::Steam::instance())
                    lobby.publish_server_details(std::to_string(s->userId().ConvertToUint64()));
            },
            "get_server_details", [](network::SteamLobby& lobby, sol::this_state ts) {
                sol::state_view lua(ts);
                // GetLobbyGameServer (set by publish_server_details), then host_id data, then owner.
                std::string host = lobby.serverHostId();
                sol::table hostId = lua.create_table();
                hostId.set_function("tostring", [host](sol::variadic_args) { return host; });
                hostId.set_function("ip_at_index", [host](sol::variadic_args) { return host; });
                return std::make_tuple(sol::make_object(lua, host),
                                       sol::make_object(lua, hostId),
                                       sol::make_object(lua, host));
            },
            "setup_callbacks", [](network::SteamLobby& lobby, sol::object memberCb, sol::object dataCb, sol::object chatCb, sol::this_state ts) {
                network::LobbyMemberStatusCallback mCb;
                network::LobbyDataUpdateCallback dCb;
                network::LobbyChatMessageCallback cCb;
                if (memberCb.get_type() == sol::type::function) {
                    auto handle = ownScriptCallback<void(const std::string&)>(ts, memberCb);
                    mCb = [handle](const std::string& status) { handle(status); };
                }
                if (dataCb.get_type() == sol::type::function) {
                    // Lua receives the lobby id as a decimal string.
                    auto handle = ownScriptCallback<void(uint64)>(ts,
                        [fn = dataCb.as<sol::protected_function>()](uint64 lobbyId) { fn(std::to_string(lobbyId)); });
                    dCb = [handle](uint64 lobbyId) { handle(lobbyId); };
                }
                if (chatCb.get_type() == sol::type::function) {
                    auto handle = ownScriptCallback<void(uint64, const std::string&)>(ts,
                        [fn = chatCb.as<sol::protected_function>()](uint64 userId, const std::string& msg) {
                            fn(std::to_string(userId), msg);
                        });
                    cCb = [handle](uint64 userId, const std::string& msg) { handle(userId, msg); };
                }
                lobby.setupCallbacks(std::move(mCb), std::move(dCb), std::move(cCb));
            }
        );
    }

    // Lightweight read-only handle to a lobby found by LobbyBrowser (CrimeNet game list).
    // Type now lives in SteamLuaApi.hpp (shared with steamapi::makeUser's friend:lobby() method).
    using steamapi::BrowserLobby;

    // Lua comparison string -> DIESEL comparison code (0..5). LobbyBrowser maps it to Steam's
    // ELobbyComparison at refresh time.
    static int lobbyCmp(const sol::object& o) {
        if (!o.is<std::string>()) return 0; // equal
        const std::string c = o.as<std::string>();
        if (c == "equal")                     return 0;
        if (c == "not_equal")                 return 1;
        if (c == "less_than")                 return 2;
        if (c == "greater_than")              return 3;
        if (c == "equalto_less_than")         return 4;
        if (c == "equalto_or_greater_than")   return 5;
        return 0;
    }

    static void registerLobbyBrowser(sol::state_view& lua) {
        lua.new_usertype<BrowserLobby>(
            "BrowserLobby",
            sol::no_constructor,
            "id", [](BrowserLobby& b) { return std::to_string(b.id); },
            "key_value", [](BrowserLobby& b, const std::string& key) -> std::string {
                if (!SteamMatchmaking()) return "value_pending";
                const char* v = SteamMatchmaking()->GetLobbyData(CSteamID(static_cast<uint64>(b.id)), key.c_str());
                return (v && *v) ? std::string(v) : std::string("value_missing");
            },
            "get_lobby_data", [](BrowserLobby& b, const std::string& key) -> std::string {
                if (!SteamMatchmaking()) return "";
                const char* v = SteamMatchmaking()->GetLobbyData(CSteamID(static_cast<uint64>(b.id)), key.c_str());
                return v ? v : "";
            }
        );

        // LobbyBrowser(refresh_cb, error_cb) — CrimeNet server browser.
        lua.new_usertype<network::LobbyBrowser>(
            "LobbyBrowser",
            sol::call_constructor,
            sol::factories([](sol::object refreshFn, sol::object /*errFn*/, sol::this_state ts) {
                auto b = std::make_shared<network::LobbyBrowser>();
                if (refreshFn.get_type() == sol::type::function) {
                    auto handle = ownScriptCallback<void()>(ts,
                        [fn = refreshFn.as<sol::protected_function>()]() {
                            auto r = fn();
                            if (!r.valid()) { sol::error e = r; std::printf("[LobbyBrowser] refresh cb error: %s\n", e.what()); }
                        });
                    b->setRefreshCallback([handle]() { handle(); });
                }
                return b;
            }),
            "set_interest_keys", [](network::LobbyBrowser&, sol::variadic_args) {},
            "set_friends_only", [](network::LobbyBrowser& b, bool f) { b.setFriendsOnly(f); },
            // Number or string geo mode; Steam's DistanceFilter is never used.
            "set_distance_filter", [](network::LobbyBrowser& b, sol::object d) {
                if (d.is<std::string>())      b.setDistanceFilter(d.as<std::string>());
                else if (d.is<double>())      b.setDistanceFilter(static_cast<int>(d.as<double>()));
                else                          b.setDistanceFilter(std::string());
            },
            "clear_lobby_filters", [](network::LobbyBrowser& b) { b.clearFilters(); },
            "set_max_lobby_return_count", [](network::LobbyBrowser& b, int n) { b.setMaxReturnCount(n); },
            "set_lobby_filter", [](network::LobbyBrowser& b, sol::object key, sol::object val, sol::object cmp) {
                if (!key.is<std::string>() || !val.valid() || val == sol::lua_nil) return; // (key)-only → skip
                const int c = lobbyCmp(cmp);
                if (val.is<std::string>())      b.addStringFilter(key.as<std::string>(), val.as<std::string>(), c);
                else if (val.is<double>())      b.addNumberFilter(key.as<std::string>(), static_cast<int>(val.as<double>()), c);
            },
            "refresh", [](network::LobbyBrowser& b) { return b.refresh(); },
            "refresh_lan", [](network::LobbyBrowser& b) { b.refreshLan(); },
            "lobbies", [](network::LobbyBrowser& b, sol::this_state ts) -> sol::table {
                sol::state_view l(ts);
                sol::table t = l.create_table();
                int i = 1;
                for (uint64 id : b.lobbies()) { BrowserLobby bl; bl.id = id; t[i++] = bl; }
                return t;
            }
        );
    }

    // Pull the RGBA pixels for a loaded Steam avatar image handle, push them into the renderer as
    // a named dynamic texture, and return that name (the GUI's fit_bitmap{texture=...} accepts it).
    // Returns nil if the image isn't readable or there is no active renderer.
    static sol::object buildAvatarTexture(sol::state_view lua, uint64 friendId, int handle) {
        if (!SteamUtils() || handle <= 0) return sol::lua_nil;
        uint32 w = 0, h = 0;
        if (!SteamUtils()->GetImageSize(handle, &w, &h) || w == 0 || h == 0) return sol::lua_nil;

        std::vector<uint8_t> pixels(static_cast<size_t>(w) * h * 4);
        if (!SteamUtils()->GetImageRGBA(handle, pixels.data(), static_cast<int>(pixels.size())))
            return sol::lua_nil;

        // updateDynamicTexture expects BGRA8; Steam hands back RGBA8 — swap R/B in place.
        for (size_t i = 0; i + 3 < pixels.size(); i += 4)
            std::swap(pixels[i], pixels[i + 2]);

        auto* r = render::IRenderer::active();
        if (!r) return sol::lua_nil;
        std::string name = "steam_avatar_" + std::to_string(friendId) + "_" + std::to_string(w);
        r->updateDynamicTexture(name, static_cast<int>(w), static_cast<int>(h), pixels.data());
        return sol::make_object(lua, name);
    }

    // Build the 1-indexed Lua list the blackmarket Lua expects (see BlackMarketManager:
    // tradable_update / tradable_add_item). category/entry/quality/bonus are resolved C++-side from
    // the Steam item-definition properties (like the original the original engine), so the Lua's
    // inventory_repair_list has nothing left to fill.
    static sol::table inventoryItemsToLua(sol::state_view lua,
                                          const std::vector<network::steam::InventoryItem>& items) {
        sol::table list = lua.create_table();
        int idx = 1;
        for (const auto& it : items) {
            sol::table t = lua.create_table();
            t["instance_id"] = std::to_string(it.instanceId);
            t["def_id"]      = it.defId;
            t["amount"]      = it.amount;
            t["category"]    = it.category; // "item_slot"
            t["entry"]       = it.entry;    // "item_name"
            t["quality"]     = it.quality;
            t["bonus"]       = it.bonus;    // boolean
            list[idx++] = t;
        }
        return list;
    }

    void registerSteam(sol::state_view& lua) {
        registerSubHandlers(lua);
        registerSteamLobby(lua);
        registerLobbyBrowser(lua);

        lua.new_usertype<network::Steam>(
            "Steam",
            sol::no_constructor,
            "is_product_owned", &network::Steam::isProductOwned,
            "is_app_installed", [](network::Steam&) -> bool { return true; },
            "is_product_installed", [](network::Steam&) -> bool { return true; },
            "is_user_in_source", [](network::Steam &s, sol::object idObj, sol::object appObj) -> bool {
                return userOwnsApp(s, idObj, appObj);
            },
            // Steam:is_user_product_owned(account_id, app_id) -> does that peer own the DLC.
            // Used by NetworkPeer:_verify_content to flag cheaters wearing unowned content.
            // Same backend as is_user_in_source (ISteamUser::UserHasLicenseForApp).
            "is_user_product_owned", [](network::Steam &s, sol::object idObj, sol::object appObj) -> bool {
                return userOwnsApp(s, idObj, appObj);
            },
            "userid", [](network::Steam &s) -> std::string {
                std::string id = std::to_string(s.userId().ConvertToUint64());
                // SavefileManager refuses a profile whose stored user_id differs from this, and
                // the refusal is silent from our side (the mismatch is reported through a
                // cat_print category that is off). Print it once, with the length, so the two
                // sides can actually be compared — equal-looking strings differ by a stray byte
                // often enough that eyeballing the log is not evidence.
                static bool logged = false;
                if (!logged) {
                    logged = true;
                    std::printf("[steam] userid() -> '%s' (len=%zu)\n", id.c_str(), id.size());
                    std::fflush(stdout);
                }
                return id;
            },
            "ugc_handler", []() -> sol::object { return sol::lua_nil; },
            "sa_handler", [](network::Steam&) -> network::steam::SAHandler* {
                return &network::steam::saHandler();
            },
            "init", [](network::Steam&) {},
            // request_listener(join_request, server_request): wires the Steam
            // "Join Game" / rich-presence-connect events to the matchmaking Lua.
            "request_listener", [](network::Steam& steam, sol::object joinCb, sol::object serverCb, sol::this_state ts) {
                network::JoinRequestCallback jCb;
                network::ServerRequestCallback sCb;
                if (joinCb.get_type() == sol::type::function) {
                    auto handle = ownScriptCallback<void(const std::string&, const std::string&)>(ts, joinCb);
                    jCb = [handle](const std::string& lobbyId, const std::string& friendId) {
                        handle(lobbyId, friendId);
                    };
                }
                if (serverCb.get_type() == sol::type::function) {
                    auto handle = ownScriptCallback<void(const std::string&, const std::string&)>(ts, serverCb);
                    sCb = [handle](const std::string& ip, const std::string& pw) { handle(ip, pw); };
                }
                steam.setJoinRequestListener(std::move(jCb), std::move(sCb));
            },
            "error_listener", [](network::Steam&, sol::variadic_args) {},
            "overlay_listener", [](network::Steam& steam, sol::object cb, sol::this_state ts) {
                if (cb.get_type() == sol::type::function) {
                    auto handle = ownScriptCallback<void(bool)>(ts, cb);
                    steam.setOverlayListener([handle](bool active) { handle(active); });
                } else {
                    steam.setOverlayListener(nullptr);
                }
            },
            "overlay_open", [](sol::this_state ts, network::Steam& steam, const std::string& type,
                               sol::object data) -> bool {
                steamapi::logOverlayCaller(ts.lua_state(), "Steam:overlay_open", type);
                if (type == "url" && data.is<std::string>()) {
                    steam.activateOverlayToWebPage(data.as<std::string>());
                    return true;
                }
                if (type == "store" && data.is<double>()) {
                    steam.activateOverlayToStore(static_cast<AppId_t>(data.as<double>()), k_EOverlayToStoreFlag_None);
                    return true;
                }
                return steam.activateOverlay(type);
            },
            "overlay_enabled", [](network::Steam& steam) -> bool {
                return steam.isOverlayEnabled();
            },
            "overlay_activate", [](sol::this_state ts, network::Steam& steam, const std::string& type,
                                   sol::object data) {
                steamapi::logOverlayCaller(ts.lua_state(), "Steam:overlay_activate", type);
                if (type == "url" && data.is<std::string>()) {
                    steam.activateOverlayToWebPage(data.as<std::string>());
                } else if (type == "store" && data.is<double>()) {
                    steam.activateOverlayToStore(static_cast<AppId_t>(data.as<double>()), k_EOverlayToStoreFlag_None);
                } else {
                    steam.activateOverlay(type);
                }
            },
            // set_connect_string(s): the original stores s and pushes it into the "connect"
            // rich-presence key, which is what makes Steam's "Join Game" work for our friends.
            "set_connect_string", [](network::Steam&, sol::object s) {
                if (!SteamFriends()) return;
                const std::string v = s.is<std::string>() ? s.as<std::string>() : std::string();
                SteamFriends()->SetRichPresence("connect", v.empty() ? nullptr : v.c_str());
            },
            // set_playing(bool): the original only flips an internal flag and makes
            // no Steamworks call — the in-game status presence is driven elsewhere. Kept faithful.
            "set_playing", [](network::Steam&, sol::object) {},
            "set_rich_presence", [](network::Steam&, const std::string& key, sol::object val) -> bool {
                if (!SteamFriends()) return false;
                const std::string v = val.is<std::string>() ? val.as<std::string>() : std::string();
                return SteamFriends()->SetRichPresence(key.c_str(), v.empty() ? nullptr : v.c_str());
            },
            "server_time", [](network::Steam&) -> int64_t {
                return static_cast<int64_t>(std::time(nullptr));
            },
            "clear_rich_presence", [](network::Steam&, sol::variadic_args) {
                if (SteamFriends()) SteamFriends()->ClearRichPresence();
            },
            // set_played_with(account_id): original parses the id with "%lld" and
            // calls ISteamFriends::SetPlayedWith so the peer shows up in "Players you've met".
            "set_played_with", [](network::Steam&, sol::object acc) {
                if (SteamFriends()) SteamFriends()->SetPlayedWith(CSteamID(toSteamId(acc)));
            },
            "logged_on", [](network::Steam& s) -> bool {
                return s.isInitialized();
            },
            "username", [](network::Steam&, sol::variadic_args args) -> std::string {
                if (args.size() > 0 && args[0].is<std::string>()) {
                    if (!SteamFriends()) return "";
                    uint64 id = std::stoull(args[0].as<std::string>());
                    const char* name = SteamFriends()->GetFriendPersonaName(CSteamID(id));
                    return name ? name : "";
                }
                if (!SteamUser() || !SteamFriends()) return "Player";
                const char* name = SteamFriends()->GetPersonaName();
                return name ? name : "Player";
            },
            // Steam:friends() -> 1-indexed array of friend handles (see steamapi::makeUser).
            // Iterates the immediate (regular) friends list, like the original engine.
            "friends", [](network::Steam&, sol::this_state ts) -> sol::table {
                sol::state_view lua(ts);
                sol::table t = lua.create_table();
                if (!SteamFriends()) return t;
                const int n = SteamFriends()->GetFriendCount(k_EFriendFlagImmediate);
                int idx = 1;
                for (int i = 0; i < n; ++i) {
                    CSteamID fid = SteamFriends()->GetFriendByIndex(i, k_EFriendFlagImmediate);
                    if (fid.IsValid()) t[idx++] = steamapi::makeUser(lua, fid.ConvertToUint64());
                }
                return t;
            },
            // Steam:coplay_friends() -> recently-played-with users (FriendsBoxGUI "recent" tab).
            "coplay_friends", [](network::Steam&, sol::this_state ts) -> sol::table {
                sol::state_view lua(ts);
                sol::table t = lua.create_table();
                if (!SteamFriends()) return t;
                const int n = SteamFriends()->GetCoplayFriendCount();
                int idx = 1;
                for (int i = 0; i < n; ++i) {
                    CSteamID fid = SteamFriends()->GetCoplayFriend(i);
                    if (fid.IsValid()) t[idx++] = steamapi::makeUser(lua, fid.ConvertToUint64());
                }
                return t;
            },
            // friend_avatar(size, account_id, callback): fetch the friend's Steam avatar, upload it
            // into the renderer as a dynamic texture, and call callback(texture_name). If the image
            // isn't cached yet, Steam loads it asynchronously and the callback fires once it arrives
            // (AvatarImageLoaded_t). Constants below match the original Steam.SMALL/MEDIUM/LARGE_AVATAR.
            "friend_avatar", [](network::Steam& steam, sol::this_state ts, sol::variadic_args va) {
                if (va.size() < 3) return;
                int size = va[0].is<int>() ? va[0].as<int>()
                         : (va[0].is<double>() ? static_cast<int>(va[0].as<double>()) : 0);
                const uint64 friendId = toSteamId(va[1]);
                if (va[2].get_type() != sol::type::function) return;
                auto scriptCb = ownScriptCallback<void(sol::object)>(ts,
                    [fn = va[2].as<sol::protected_function>()](sol::object tex) {
                        auto r = fn(tex);
                        if (!r.valid()) { sol::error e = r; std::printf("[Steam] friend_avatar cb error: %s\n", e.what()); }
                    });
                sol::state_view lua(ts);

                auto fire = [scriptCb](sol::object tex) {
                    if (tex == sol::lua_nil) return;
                    scriptCb(tex);
                };

                network::Steam* sp = &steam;
                int handle = steam.avatarHandle(friendId, size, [sp, friendId, size, lua, fire]() {
                    fire(buildAvatarTexture(lua, friendId, sp->avatarHandle(friendId, size, nullptr)));
                });
                if (handle > 0) fire(buildAvatarTexture(lua, friendId, handle));
            },
            "SMALL_AVATAR",  sol::var(0),
            "MEDIUM_AVATAR", sol::var(1),
            "LARGE_AVATAR",  sol::var(2),
            // Steam:user(id) -> a lightweight handle for that SteamID with the rich-presence /
            // overlay methods the network + menu code calls (e.g. set_ip_verified queries
            // rich_presence("is_modded")). id is a SteamID64 string (peer:ip() for Steam peers).
            "user", [](network::Steam&, sol::object idObj, sol::this_state ts) -> sol::object {
                return steamapi::makeUser(sol::state_view(ts), toSteamId(idObj));
            },
            // Steam auth-session tickets (peer join authentication).
            // Steam:create_ticket(peer_account_id, own_account_id): the ticket is bound to the peer
            // (the first arg), who verifies it; the second arg is not needed for that.
            "create_ticket", [](network::Steam& s, sol::object acc, sol::object /*own id*/) -> std::string {
                return s.createTicket(toSteamId(acc));
            },
            "begin_ticket_session", [](network::Steam& s, sol::object acc, sol::object ticketObj,
                                       sol::object cbObj, sol::this_state ts) -> bool {
                const std::string ticket = ticketObj.is<std::string>() ? ticketObj.as<std::string>() : std::string();
                network::TicketVerifyCallback cb;
                if (cbObj.get_type() == sol::type::function) {
                    auto handle = ownScriptCallback<void(bool, const std::string&)>(ts, cbObj);
                    cb = [handle](bool ok, const std::string& reason) { handle(ok, reason); };
                }
                return s.beginTicketSession(toSteamId(acc), ticket, std::move(cb));
            },
            "end_ticket_session", [](network::Steam& s, sol::object acc) { s.endTicketSession(toSteamId(acc)); },
            "destroy_ticket", [](network::Steam& s, sol::object acc) { s.destroyTicket(toSteamId(acc)); },
            "change_ticket_callback", [](network::Steam& s, sol::object acc, sol::object cbObj, sol::this_state ts) {
                network::TicketVerifyCallback cb;
                if (cbObj.get_type() == sol::type::function) {
                    auto handle = ownScriptCallback<void(bool, const std::string&)>(ts, cbObj);
                    cb = [handle](bool ok, const std::string& reason) { handle(ok, reason); };
                }
                s.changeTicketCallback(toSteamId(acc), std::move(cb));
            },
            // Steam:create_lobby(callback, open_slots, type_string). The matchmaking
            // Lua expects callback(result_string, lobby_handler): "success" + the
            // lobby object on success, so it can publish_server_details / set data.
            "create_lobby", [](network::Steam& s, sol::object cb, sol::optional<int> maxMembers, sol::object lobbyTypeObj, sol::this_state ts) {
                std::printf("[Steam] create_lobby requested (slots=%d)\n", maxMembers.value_or(4));
                int lobbyType = k_ELobbyTypeFriendsOnly;
                if (lobbyTypeObj.is<std::string>()) {
                    const std::string t = lobbyTypeObj.as<std::string>();
                    if (t == "public")         lobbyType = k_ELobbyTypePublic;
                    else if (t == "friend")    lobbyType = k_ELobbyTypeFriendsOnly;
                    else if (t == "private")   lobbyType = k_ELobbyTypePrivate;
                    else if (t == "invisible") lobbyType = k_ELobbyTypeInvisible;
                } else if (lobbyTypeObj.is<int>()) {
                    lobbyType = lobbyTypeObj.as<int>();
                }

                network::LobbyCallback callback;
                if (cb.get_type() == sol::type::function) {
                    auto handle = ownScriptCallback<void(bool, const std::string&)>(ts,
                        [fn = cb.as<sol::protected_function>(), sp = &s](bool success, const std::string& id) {
                            std::printf("[Steam] create_lobby callback: success=%d id=%s\n",
                                        success ? 1 : 0, id.c_str());
                            if (success) fn(std::string("success"), sp->lobby());
                            else         fn(std::string("failed"), sol::lua_nil);
                        });
                    callback = [handle](bool success, const std::string& id) { handle(success, id); };
                }
                s.createLobby(std::move(callback), maxMembers.value_or(4), lobbyType);
            },
            "join_lobby", [](network::Steam& s, const std::string& lobbyId, sol::object cb, sol::this_state ts) {
                network::LobbyCallback callback;
                if (cb.get_type() == sol::type::function) {
                    auto handle = ownScriptCallback<void(bool, const std::string&)>(ts,
                        [fn = cb.as<sol::protected_function>(), sp = &s](bool success, const std::string&) {
                            if (success) fn(std::string("success"), sp->lobby());
                            else         fn(std::string("failed"), sol::lua_nil);
                        });
                    callback = [handle](bool success, const std::string& id) { handle(success, id); };
                }
                s.joinLobby(lobbyId, std::move(callback));
            },
            // Steam:lobby() returns the current lobby; Steam:lobby(room_id) points it at a
            // foreign lobby so its metadata can be queried before joining (Steam join-game).
            "lobby", [](network::Steam& s, sol::variadic_args va) -> network::SteamLobby* {
                if (va.size() > 0) {
                    uint64 id = 0;
                    sol::object a = va[0];
                    if (a.is<std::string>()) { try { id = std::stoull(a.as<std::string>()); } catch (...) {} }
                    else if (a.is<double>()) id = static_cast<uint64>(a.as<double>());
                    if (id) s.lobby()->setLobbyId(CSteamID(id));
                }
                return s.lobby();
            },
            "lb_handler", [](network::Steam&) { return &network::steam::lbHandler(); },
            "voip_handler", [](network::Steam&) { return &network::steam::voipHandler(); },
            // _clbk_inventory_load(error, list): pull the full tradable inventory via
            // ISteamInventory::GetAllItems. error is nil on success; category/entry/quality/bonus are
            // already resolved C++-side from item-definition properties, so the list is ready to use.
            "inventory_load", [](network::Steam&, sol::this_state ts, sol::variadic_args va) {
                sol::state_view lua(ts);
                network::steam::InventoryLoadCb cb;
                if (auto f = trailingCallback(va)) {
                    auto handle = ownScriptCallback<void(const std::string&, const std::vector<network::steam::InventoryItem>&)>(ts,
                        [fn = std::move(*f), lua](const std::string& error, const std::vector<network::steam::InventoryItem>& items) {
                            sol::object err = error.empty() ? sol::object(sol::lua_nil) : sol::make_object(lua, error);
                            auto r = fn(err, inventoryItemsToLua(lua, items));
                            if (!r.valid()) { sol::error e = r; std::printf("[Steam] inventory_load cb error: %s\n", e.what()); }
                        });
                    cb = [handle](const std::string& error, const std::vector<network::steam::InventoryItem>& items) {
                        handle(error, items);
                    };
                }
                network::steam::inventoryHandler().loadAll(std::move(cb));
            },
            // inventory_reward(reward_callback, item): drop a reward set. reward_callback is the
            // FIRST arg, item (def id) the second. cb(error, tradable_list).
            "inventory_reward", [](network::Steam&, sol::this_state ts, sol::variadic_args va) {
                sol::state_view lua(ts);
                network::steam::InventoryLoadCb cb;
                if (va.size() > 0 && va[0].get_type() == sol::type::function) {
                    auto handle = ownScriptCallback<void(const std::string&, const std::vector<network::steam::InventoryItem>&)>(ts,
                        [fn = va[0].as<sol::protected_function>(), lua](const std::string& error, const std::vector<network::steam::InventoryItem>& items) {
                            sol::object err = error.empty() ? sol::object(sol::lua_nil) : sol::make_object(lua, error);
                            auto r = fn(err, inventoryItemsToLua(lua, items));
                            if (!r.valid()) { sol::error e = r; std::printf("[Steam] inventory_reward cb error: %s\n", e.what()); }
                        });
                    cb = [handle](const std::string& error, const std::vector<network::steam::InventoryItem>& items) {
                        handle(error, items);
                    };
                }
                int def = 0;
                if (va.size() > 1) {
                    if (va[1].is<int>())         def = va[1].as<int>();
                    else if (va[1].is<double>()) def = static_cast<int>(va[1].as<double>());
                }
                std::vector<int> defs;
                if (def > 1) defs.push_back(def);
                network::steam::inventoryHandler().generateItems(defs, std::move(cb));
            },
            // inventory_reward_unlock(safe_instance_id, drill_instance_id, content_def_id, cb):
            // consume the safe + drill, generate the content item. cb(error, items_new, items_removed).
            "inventory_reward_unlock", [](network::Steam&, sol::this_state ts, sol::variadic_args va) {
                sol::state_view lua(ts);
                auto f = trailingCallback(va);
                std::vector<uint64> consume;
                if (va.size() > 0) consume.push_back(toSteamId(va[0]));
                if (va.size() > 1) consume.push_back(toSteamId(va[1]));
                int contentDef = 0;
                if (va.size() > 2) {
                    if (va[2].is<int>())         contentDef = va[2].as<int>();
                    else if (va[2].is<double>()) contentDef = static_cast<int>(va[2].as<double>());
                }
                std::vector<uint64> removedIds = consume;
                network::steam::InventoryLoadCb cb;
                if (f) {
                    auto handle = ownScriptCallback<void(const std::string&, const std::vector<network::steam::InventoryItem>&)>(ts,
                        [fn = std::move(*f), lua, removedIds](const std::string& error, const std::vector<network::steam::InventoryItem>& items) {
                            sol::state_view L(lua);
                            sol::object err = error.empty() ? sol::object(sol::lua_nil) : sol::make_object(lua, error);
                            sol::table removed = L.create_table();
                            int i = 1;
                            for (uint64 id : removedIds) { sol::table t = L.create_table(); t["instance_id"] = std::to_string(id); removed[i++] = t; }
                            auto r = fn(err, inventoryItemsToLua(lua, items), removed);
                            if (!r.valid()) { sol::error e = r; std::printf("[Steam] inventory_reward_unlock cb error: %s\n", e.what()); }
                        });
                    cb = [handle](const std::string& error, const std::vector<network::steam::InventoryItem>& items) {
                        handle(error, items);
                    };
                }
                network::steam::inventoryHandler().exchangeItems(consume, contentDef, std::move(cb));
            },
            // inventory_reward_open(safe_instance_id, content_def_id, cb): consume the safe,
            // generate the content item. cb(error, items_new, items_removed).
            "inventory_reward_open", [](network::Steam&, sol::this_state ts, sol::variadic_args va) {
                sol::state_view lua(ts);
                auto f = trailingCallback(va);
                std::vector<uint64> consume;
                if (va.size() > 0) consume.push_back(toSteamId(va[0]));
                int contentDef = 0;
                if (va.size() > 1) {
                    if (va[1].is<int>())         contentDef = va[1].as<int>();
                    else if (va[1].is<double>()) contentDef = static_cast<int>(va[1].as<double>());
                }
                std::vector<uint64> removedIds = consume;
                network::steam::InventoryLoadCb cb;
                if (f) {
                    auto handle = ownScriptCallback<void(const std::string&, const std::vector<network::steam::InventoryItem>&)>(ts,
                        [fn = std::move(*f), lua, removedIds](const std::string& error, const std::vector<network::steam::InventoryItem>& items) {
                            sol::state_view L(lua);
                            sol::object err = error.empty() ? sol::object(sol::lua_nil) : sol::make_object(lua, error);
                            sol::table removed = L.create_table();
                            int i = 1;
                            for (uint64 id : removedIds) { sol::table t = L.create_table(); t["instance_id"] = std::to_string(id); removed[i++] = t; }
                            auto r = fn(err, inventoryItemsToLua(lua, items), removed);
                            if (!r.valid()) { sol::error e = r; std::printf("[Steam] inventory_reward_open cb error: %s\n", e.what()); }
                        });
                    cb = [handle](const std::string& error, const std::vector<network::steam::InventoryItem>& items) {
                        handle(error, items);
                    };
                }
                network::steam::inventoryHandler().exchangeItems(consume, contentDef, std::move(cb));
            },
            // inventory_reward_promo(def_id, cb): grant a non-tradable promo item (DLC ownership).
            "inventory_reward_promo", [](network::Steam&, sol::this_state ts, sol::variadic_args va) {
                sol::state_view lua(ts);
                auto f = trailingCallback(va);
                int def = 0;
                if (va.size() > 0) {
                    if (va[0].is<int>())         def = va[0].as<int>();
                    else if (va[0].is<double>()) def = static_cast<int>(va[0].as<double>());
                }
                network::steam::InventoryLoadCb cb;
                if (f) {
                    auto handle = ownScriptCallback<void(const std::string&, const std::vector<network::steam::InventoryItem>&)>(ts,
                        [fn = std::move(*f), lua](const std::string& error, const std::vector<network::steam::InventoryItem>& items) {
                            // _clbk_tradable_dlcs(error, list): like the original, fire on both outcomes —
                            // it early-returns on error, and on success the items already carry category/entry.
                            sol::object err = error.empty() ? sol::object(sol::lua_nil) : sol::make_object(lua, error);
                            auto r = fn(err, inventoryItemsToLua(lua, items));
                            if (!r.valid()) { sol::error e = r; std::printf("[Steam] inventory_reward_promo cb error: %s\n", e.what()); }
                        });
                    cb = [handle](const std::string& error, const std::vector<network::steam::InventoryItem>& items) {
                        handle(error, items);
                    };
                }
                network::steam::inventoryHandler().addPromoItem(def, std::move(cb));
            },
            // _clbk_tradable_outfit_data(error, outfit_signature): serialize the equipped tradable
            // outfit (a list of item instance_ids) into a signed Steam blob the peers can verify.
            "inventory_signature_create", [](network::Steam&, sol::this_state ts, sol::object outfitObj, sol::object cbObj) {
                sol::state_view lua(ts);
                std::vector<uint64> ids;
                if (outfitObj.is<sol::table>())
                    for (auto& [k, v] : outfitObj.as<sol::table>()) { (void)k; ids.push_back(toSteamId(v)); }
                network::steam::SignatureCb cb;
                if (cbObj.get_type() == sol::type::function) {
                    auto handle = ownScriptCallback<void(const std::string&, const std::string&)>(ts,
                        [fn = cbObj.as<sol::protected_function>(), lua](const std::string& error, const std::string& sig) {
                            sol::object err = error.empty() ? sol::object(sol::lua_nil) : sol::make_object(lua, error);
                            auto r = fn(err, sig);
                            if (!r.valid()) { sol::error e = r; std::printf("[Steam] inventory_signature_create cb error: %s\n", e.what()); }
                        });
                    cb = [handle](const std::string& error, const std::string& sig) { handle(error, sig); };
                }
                network::steam::inventoryHandler().createSignature(ids, std::move(cb));
            },
            // outfit_callback(error, valid, outfit): deserialize+verify the peer's signed outfit blob
            // and hand back the contained items so the peer's tradable cosmetics can be applied.
            // steam id is a decimal string (%lld); errors call back with ONLY the
            // error string ("steamid_failed", "invalid_steamid", result errors). The success
            // argument list is (nil, true, items).
            "inventory_signature_verify", [](network::Steam&, sol::this_state ts, sol::object steamId, sol::object dataObj, sol::object cbObj) {
                sol::state_view lua(ts);
                std::string data = dataObj.is<std::string>() ? dataObj.as<std::string>() : std::string();
                std::string idText;
                if (steamId.is<std::string>()) idText = steamId.as<std::string>();
                else if (steamId.is<double>()) idText = std::to_string(static_cast<long long>(steamId.as<double>()));
                network::steam::VerifyCb cb;
                if (cbObj.get_type() == sol::type::function) {
                    auto handle = ownScriptCallback<void(const std::string&, const std::vector<network::steam::InventoryItem>&)>(ts,
                        [fn = cbObj.as<sol::protected_function>(), lua](const std::string& error, const std::vector<network::steam::InventoryItem>& items) {
                            auto r = error.empty()
                                ? fn(sol::lua_nil, true, inventoryItemsToLua(lua, items))
                                : fn(error);
                            if (!r.valid()) { sol::error e = r; std::printf("[Steam] inventory_signature_verify cb error: %s\n", e.what()); }
                        });
                    cb = [handle](const std::string& error, const std::vector<network::steam::InventoryItem>& items) {
                        handle(error, items);
                    };
                }
                network::steam::inventoryHandler().verifySignature(idText, data, std::move(cb));
            },
            "http_request", [](network::Steam&, const std::string &url, const sol::object &clbk, const sol::object &hdrs, sol::this_state ts) {
                static network::request::CurlRequestHandler s_http;
                network::request::HttpCallback cb;
                if (clbk.is<sol::function>()) {
                    auto handle = ownScriptCallback<void(bool, const std::string&)>(ts, clbk);
                    cb = [handle](bool ok, std::string_view body) { handle(ok, std::string(body)); };
                }
                std::unordered_map<std::string, std::string> headers;
                if (hdrs.is<sol::table>()) for (auto& [k,v] : hdrs.as<sol::table>()) if (k.is<std::string>() && v.is<std::string>()) headers[k.as<std::string>()] = v.as<std::string>();
                s_http.httpRequest(url, std::move(cb), headers);
            },
            "http_request_post", [](network::Steam&, const std::string &url, const sol::object &clbk, const std::string &contentType, const std::string &body, size_t bodySize, const sol::object &hdrs, sol::this_state ts) {
                static network::request::CurlRequestHandler s_http;
                network::request::HttpCallback cb;
                if (clbk.is<sol::function>()) {
                    auto handle = ownScriptCallback<void(bool, const std::string&)>(ts, clbk);
                    cb = [handle](bool ok, std::string_view body) { handle(ok, std::string(body)); };
                }
                std::unordered_map<std::string, std::string> headers;
                if (hdrs.is<sol::table>()) for (auto& [k,v] : hdrs.as<sol::table>()) if (k.is<std::string>() && v.is<std::string>()) headers[k.as<std::string>()] = v.as<std::string>();
                s_http.httpRequestPost(url, std::move(cb), contentType, body, bodySize, headers);
            },
            "http_request_put", [](network::Steam&, const std::string &url, const sol::object &clbk, const std::string &contentType, const std::string &body, size_t bodySize, const sol::object &hdrs, sol::this_state ts) {
                static network::request::CurlRequestHandler s_http;
                network::request::HttpCallback cb;
                if (clbk.is<sol::function>()) {
                    auto handle = ownScriptCallback<void(bool, const std::string&)>(ts, clbk);
                    cb = [handle](bool ok, std::string_view body) { handle(ok, std::string(body)); };
                }
                std::unordered_map<std::string, std::string> headers;
                if (hdrs.is<sol::table>()) for (auto& [k,v] : hdrs.as<sol::table>()) if (k.is<std::string>() && v.is<std::string>()) headers[k.as<std::string>()] = v.as<std::string>();
                s_http.httpRequestPut(url, std::move(cb), contentType, body, bodySize, headers);
            },
            "type_name", sol::var("Steam")
        );

        s_steamInstance = network::Steam::instance();
        // 2.x (bundle): expose the native Steam usertype instance directly.
        // 3.0 (crate): leave the `Steam` global UNSET so upstream distributionwrapper.lua can
        // build `Steam` as a plain Lua table that forwards to the native `Distribution`. A sol
        // usertype cannot be extended/overwritten from Lua (its bound method names bypass
        // new_index — sol2 #1424), and the wrapper both adds and overwrites Steam methods. The
        // Steam backend still lives in s_steamInstance, which the Distribution binding calls.
        auto* pm = core::manager::PackageManager::instance();
        if (pm && pm->format() == core::package::PackageFormat::Crate) {
            lua["Steam"] = sol::lua_nil;
        } else {
            lua["Steam"] = s_steamInstance;
        }

        // Register SAHandler as separate usertype BEFORE storing the instance
        lua.new_usertype<network::steam::SAHandler>(
            "SAHandler",
            sol::no_constructor,
            // init() is synchronous and returns the bool; completion of the stats
            // request arrives later through initialized_callback.
            "init", &network::steam::SAHandler::init,
            // initialized(): the plan's 3.0 mapping (distributionwrapper.lua's Steam:sa_handler)
            // hard-overrides this to always return true via a per-call metatable patch in the
            // original Lua. This is a single shared C++ usertype used by BOTH Steam:sa_handler and
            // Distribution:achievements(), so forcing it to `true` here would also change 2.x
            // Steam:sa_handler():initialized() semantics -- which the plan's global constraint
            // ("2.x Steam: unchanged") forbids. DEVIATION (documented, not a silent guess): kept
            // as the real self.initialized() value for both facades; in practice this is true
            // once achievement data has loaded, same as the wrapper's steady-state behavior.
            "initialized", &network::steam::SAHandler::initialized,
            "store_data", &network::steam::SAHandler::storeData,
            "clear_all_stats", &network::steam::SAHandler::clearAllStats,
            "stats_store_callback", [](network::steam::SAHandler& self, sol::protected_function cb, sol::this_state ts) {
                // Native passes "success:stats" / "failed(<EResult>):stats".
                auto handle = ownScriptCallback<void(const std::string&)>(ts, std::move(cb));
                self.statsStoreCallback([handle](const std::string& status) { handle(status); });
            },
            "has_stat", [](network::steam::SAHandler& self, const std::string& key) { return self.hasStat(key); },
            "has_stat_float", [](network::steam::SAHandler& self, const std::string& key) { return self.hasStatFloat(key); },
            "set_stat", [](network::steam::SAHandler& self, const std::string& key, int32_t val) { self.setStat(key, val); },
            "set_stat_float", [](network::steam::SAHandler& self, const std::string& key, float val) { self.setStatFloat(key, val); },
            "set_stat_avgrate", [](network::steam::SAHandler& self, const std::string& key, float count, double len) { self.setStatAvgrate(key, count, len); },
            "set_stats", [](network::steam::SAHandler& self, sol::table t) {
                std::vector<std::pair<std::string, int32_t>> stats;
                t.for_each([&](sol::object k, sol::object v) { stats.emplace_back(k.as<std::string>(), v.as<int32_t>()); });
                self.setStats(stats);
            },
            "get_stat", [](network::steam::SAHandler& self, const std::string& key) { return self.getStat(key); },
            "get_stat_float", [](network::steam::SAHandler& self, const std::string& key) { return self.getStatFloat(key); },
            "get_global_stat", [](network::steam::SAHandler& self, const std::string& key, sol::object) { return self.getGlobalStat(key); },
            "get_global_stat_float", [](network::steam::SAHandler& self, const std::string& key) { return self.getGlobalStatFloat(key); },
            "get_lifetime_stat", [](network::steam::SAHandler& self, const std::string& key) { return self.getLifetimeStat(key); },
            "refresh_global_stats", &network::steam::SAHandler::refreshGlobalStats,
            // Callback gets ONE bool (result==OK && !ioFailure), also on failure.
            "refresh_global_stats_cb", [](network::steam::SAHandler& self, sol::protected_function cb, sol::this_state ts) {
                auto handle = ownScriptCallback<void(bool)>(ts, std::move(cb));
                self.refreshGlobalStatsCb([handle](bool ok) { handle(ok); });
            },
            // refresh_global_stats_callback: 3.0-name alias for refresh_global_stats_cb.
            "refresh_global_stats_callback", [](network::steam::SAHandler& self, sol::protected_function cb, sol::this_state ts) {
                auto handle = ownScriptCallback<void(bool)>(ts, std::move(cb));
                self.refreshGlobalStatsCb([handle](bool ok) { handle(ok); });
            },
            "initialized_callback", [](network::steam::SAHandler& self, sol::protected_function cb, sol::this_state ts) {
                auto handle = ownScriptCallback<void(const std::string&)>(ts, std::move(cb));
                self.initializedCallback([handle](const std::string& msg) { handle(msg); }); // one-shot "success"
            },
            "achievement_store_callback", [](network::steam::SAHandler& self, sol::protected_function cb, sol::this_state ts) {
                auto handle = ownScriptCallback<void()>(ts, std::move(cb));
                self.achievementStoreCallback([handle]() { handle(); });
            },
            "set_achievement", [](network::steam::SAHandler& self, const std::string& key) { self.setAchievement(key); },
            // grant_achievement: 3.0-name alias for set_achievement (Distribution:achievements()
            // facade), same backend call. distributionwrapper.lua shadows the old Steam: name back
            // onto this one -- see Task 5 notes. Old name kept for Steam: (2.x unchanged).
            "grant_achievement", [](network::steam::SAHandler& self, const std::string& key) { self.setAchievement(key); },
            "achievement_attribute", [](network::steam::SAHandler& self, const std::string& key, const std::string& attr) { return self.achievementAttribute(key, attr); },
            "clear_achievement", [](network::steam::SAHandler& self, const std::string& key) { self.clearAchievement(key); },
            // remove_achievement: 3.0-name alias for clear_achievement, same backend call.
            "remove_achievement", [](network::steam::SAHandler& self, const std::string& key) { self.clearAchievement(key); },
            "has_achievement", [](network::steam::SAHandler& self, const std::string& key) { return self.hasAchievement(key); },
            "achievement_unlock_time", [](network::steam::SAHandler& self, const std::string& key) { return self.achievementUnlockTime(key); },
            "achievement_achieved_percent", [](network::steam::SAHandler& self, const std::string& key) { return self.achievementAchievedPercent(key); },
            "achievement_icon", [](network::steam::SAHandler& self, const std::string& key) { return self.achievementIcon(key); },
            "indicate_achievement_progress", [](network::steam::SAHandler& self, const std::string& key, uint32_t cur, uint32_t max) { self.indicateAchievementProgress(key, cur, max); },
            // friends_achievements_cache(cb): pre-load all friends' stats; cb(ok) once done.
            "friends_achievements_cache", [](network::steam::SAHandler& self, sol::object cbObj, sol::this_state ts) {
                std::function<void(bool)> cb;
                if (cbObj.get_type() == sol::type::function) {
                    auto handle = ownScriptCallback<void(bool)>(ts,
                        [fn = cbObj.as<sol::protected_function>()](bool ok) {
                            auto r = fn(ok);
                            if (!r.valid()) { sol::error e = r; std::printf("[Steam] friends_achievements_cache cb error: %s\n", e.what()); }
                        });
                    cb = [handle](bool ok) { handle(ok); };
                }
                self.friendsAchievementsCache(std::move(cb));
            },
            // start_using_friends_achievements_cache: 3.0-name alias for friends_achievements_cache.
            "start_using_friends_achievements_cache", [](network::steam::SAHandler& self, sol::object cbObj, sol::this_state ts) {
                std::function<void(bool)> cb;
                if (cbObj.get_type() == sol::type::function) {
                    auto handle = ownScriptCallback<void(bool)>(ts,
                        [fn = cbObj.as<sol::protected_function>()](bool ok) {
                            auto r = fn(ok);
                            if (!r.valid()) { sol::error e = r; std::printf("[Steam] start_using_friends_achievements_cache cb error: %s\n", e.what()); }
                        });
                    cb = [handle](bool ok) { handle(ok); };
                }
                self.friendsAchievementsCache(std::move(cb));
            },
            "friends_achievements_clear", &network::steam::SAHandler::friendsAchievementsClear,
            // stop_using_friends_achievements_cache: 3.0-name alias for friends_achievements_clear.
            "stop_using_friends_achievements_cache", &network::steam::SAHandler::friendsAchievementsClear,
            // friends_with_achievement(key, cb): cb(friend_handle) for each friend who has `key`.
            "friends_with_achievement", [](network::steam::SAHandler& self, sol::this_state ts, const std::string& key, sol::object cbObj) {
                if (cbObj.get_type() != sol::type::function) return;
                sol::state_view lua(ts);
                auto handle = ownScriptCallback<void(uint64)>(ts,
                    [fn = cbObj.as<sol::protected_function>(), lua](uint64 friendId) {
                        auto r = fn(steamapi::makeUser(lua, friendId));
                        if (!r.valid()) { sol::error e = r; std::printf("[Steam] friends_with_achievement cb error: %s\n", e.what()); }
                    });
                self.friendsWithAchievement(key, [handle](uint64 friendId) { handle(friendId); });
            },
            "concurrent_users_callback", [](network::steam::SAHandler& self, sol::protected_function cb, sol::this_state ts) {
                auto handle = ownScriptCallback<void(int)>(ts, std::move(cb));
                self.concurrentUsersCallback([handle](int users) { handle(users); });
            },
            "get_concurrent_users", &network::steam::SAHandler::getConcurrentUsers
        );
    }
}
