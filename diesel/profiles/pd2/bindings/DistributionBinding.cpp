#include "DistributionBinding.hpp"
#include "diesel/runtime/bindings/ScriptCallbackBinding.hpp"
#include "diesel/runtime/bindings/SteamBinding.hpp"
#include "diesel/formats/Distribution.hpp"
#include "diesel/formats/DistributionCredentials.hpp"
#include "diesel/runtime/SystemInfo.hpp"
#ifdef PETROL_ENABLE_STEAM
#include "diesel/runtime/bindings/SteamLuaApi.hpp"
#include "Steam.hpp"
#include "SAHandler.hpp"
#include "LBHandler.hpp"
#include "InventoryHandler.hpp"
#include "LobbyBrowser.hpp"
#include "VoipHandler.hpp"
#endif
#include "network/CurlRequestHandler.hpp"
#include "render/IRenderer.hpp"
#include <cctype>
#include <cstdio>
#include <ctime>
#include <memory>
#include <unordered_map>
#include <vector>

namespace scripting::bindings {

#ifdef PETROL_ENABLE_STEAM
    // Lua passes account ids as SteamID64 strings. Local copy of SteamBinding.cpp's toSteamId
    // (kept file-local; see Task 1 notes on why makeUser also carries its own copy).
    static uint64 toSteamId(const sol::object& o) {
        if (o.is<std::string>()) { try { return std::stoull(o.as<std::string>()); } catch (...) {} }
        if (o.is<double>())      return static_cast<uint64>(o.as<double>());
        return 0;
    }

    // Local copy of SteamBinding.cpp's buildAvatarTexture (file-local static there, so it cannot
    // be shared without becoming public API -- kept as a file-local mirror here, same as toSteamId
    // above). Pulls the RGBA pixels for a loaded Steam avatar image handle, pushes them into the
    // renderer as a named dynamic texture, and returns that name, or nil if unavailable.
    static sol::object buildAvatarTexture(sol::state_view lua, uint64 friendId, int handle) {
        if (!SteamUtils() || handle <= 0) return sol::lua_nil;
        uint32 w = 0, h = 0;
        if (!SteamUtils()->GetImageSize(handle, &w, &h) || w == 0 || h == 0) return sol::lua_nil;

        std::vector<uint8_t> pixels(static_cast<size_t>(w) * h * 4);
        if (!SteamUtils()->GetImageRGBA(handle, pixels.data(), static_cast<int>(pixels.size())))
            return sol::lua_nil;

        // updateDynamicTexture expects BGRA8; Steam hands back RGBA8 -- swap R/B in place.
        for (size_t i = 0; i + 3 < pixels.size(); i += 4)
            std::swap(pixels[i], pixels[i + 2]);

        auto* r = render::IRenderer::active();
        if (!r) return sol::lua_nil;
        std::string name = "steam_avatar_" + std::to_string(friendId) + "_" + std::to_string(w);
        r->updateDynamicTexture(name, static_cast<int>(w), static_cast<int>(h), pixels.data());
        return sol::make_object(lua, name);
    }

    // Local copy of SteamBinding.cpp's inventoryItemsToLua (file-local static there; see the
    // toSteamId/buildAvatarTexture comments above for why this is mirrored rather than shared).
    // Builds the 1-indexed Lua list of tradable-item tables the inventory() sub-object hands back.
    static sol::table inventoryItemsToLua(sol::state_view lua,
                                          const std::vector<network::steam::InventoryItem>& items) {
        sol::table list = lua.create_table();
        int idx = 1;
        for (const auto& it : items) {
            sol::table t = lua.create_table();
            t["instance_id"] = std::to_string(it.instanceId);
            t["def_id"]      = it.defId;
            t["amount"]      = it.amount;
            t["category"]    = it.category;
            t["entry"]       = it.entry;
            t["quality"]     = it.quality;
            t["bonus"]       = it.bonus;
            list[idx++] = t;
        }
        return list;
    }

#endif

#ifndef PETROL_ENABLE_STEAM
    namespace {
        template <typename... Args>
        void deferLuaCall(sol::object cbObj, Args... args) {
            if (cbObj.get_type() != sol::type::function) return;
            sol::protected_function fn = cbObj.as<sol::protected_function>();
            deferSteamCallback([fn = std::move(fn), args...]() mutable {
                auto r = fn(args...);
                if (!r.valid()) {
                    sol::error e = r;
                    std::printf("[Distribution] deferred stub callback error: %s\n", e.what());
                }
            });
        }
    }
#endif

    void registerDistribution(sol::state_view& lua) {
        sol::table dist = lua.create_named_table("Distribution");
        dist.set_function("type", []() { return core::Distribution::instance().type(); });

#ifdef PETROL_ENABLE_STEAM
        // Mirrors Steam:logged_on (network::Steam::isInitialized). Distribution has no bound
        // instance to dispatch on, so guard network::Steam::instance() being null instead.
        dist.set_function("logged_on", []() -> bool {
            auto* s = network::Steam::instance();
            return s && s->isInitialized();
        });

        // Mirrors Steam:userid (std::to_string(userId().ConvertToUint64())).
        dist.set_function("local_user_id", []() -> std::string {
            auto* s = network::Steam::instance();
            return s ? std::to_string(s->userId().ConvertToUint64()) : std::string();
        });

        // On Steam the account id IS the SteamID64. NetworkAccountSTEAM:player_id() returns this and
        // ClientNetworkSession sends it as `peer_account_id` in request_join_steam; the host then calls
        // BeginAuthSession(ticket, that id). A vanilla host reports its own account id as the full
        // SteamID64 (add_peer ... 7656119... STEAM 7656119...). The 32-bit GetAccountID() form used
        // before did not match the ticket's owner, so the host's BeginAuthSession failed and it
        // answered join_request_reply 8 (AUTH_FAILED).
        dist.set_function("local_account_id", []() -> std::string {
            auto* s = network::Steam::instance();
            return s ? std::to_string(s->userId().ConvertToUint64()) : std::string();
        });

        // Mirrors Steam:user(Steam:userid()) i.e. makeUser(lua, local id).
        dist.set_function("local_user", [lua](sol::object) -> sol::object {
            auto* s = network::Steam::instance();
            if (!s) return sol::lua_nil;
            return steamapi::makeUser(lua, s->userId().ConvertToUint64());
        });

        // Mirrors Steam:user(id) -> makeUser(lua, toSteamId(id)).
        dist.set_function("user_from_id", [lua](sol::object, sol::object id) -> sol::object {
            return steamapi::makeUser(lua, toSteamId(id));
        });

        // Mirrors Steam:friends() body: 1-indexed array of immediate friends via makeUser.
        dist.set_function("friends", [lua](sol::object) mutable -> sol::table {
            sol::table t = lua.create_table();
            if (!SteamFriends()) return t;
            const int n = SteamFriends()->GetFriendCount(k_EFriendFlagImmediate);
            int idx = 1;
            for (int i = 0; i < n; ++i) {
                CSteamID fid = SteamFriends()->GetFriendByIndex(i, k_EFriendFlagImmediate);
                if (fid.IsValid()) t[idx++] = steamapi::makeUser(lua, fid.ConvertToUint64());
            }
            return t;
        });

        // Mirrors Steam:coplay_friends() body: recently-played-with users via makeUser.
        dist.set_function("recently_played_with_friends", [lua](sol::object) mutable -> sol::table {
            sol::table t = lua.create_table();
            if (!SteamFriends()) return t;
            const int n = SteamFriends()->GetCoplayFriendCount();
            int idx = 1;
            for (int i = 0; i < n; ++i) {
                CSteamID fid = SteamFriends()->GetCoplayFriend(i);
                if (fid.IsValid()) t[idx++] = steamapi::makeUser(lua, fid.ConvertToUint64());
            }
            return t;
        });

        // No direct Steam: method. Derived from ISteamFriends::GetFriendRelationship, which is
        // exactly Steamworks' friends-list membership check (k_EFriendRelationshipFriend),
        // equivalent to scanning friends() for id without walking the whole list.
        dist.set_function("is_friend", [](sol::object, sol::object id) -> bool {
            if (!SteamFriends()) return false;
            const uint64 target = toSteamId(id);
            if (!target) return false;
            return SteamFriends()->GetFriendRelationship(CSteamID(target)) == k_EFriendRelationshipFriend;
        });

        // Mirrors Steam:set_played_with body.
        dist.set_function("set_played_with", [](sol::object, sol::object acc) {
            if (SteamFriends()) SteamFriends()->SetPlayedWith(CSteamID(toSteamId(acc)));
        });

        // --- Task 3: products, language, presence, misc + stubs -------------------------------

        // Mirrors Steam:is_product_owned (network::Steam::isProductOwned -> ISteamApps::
        // BIsDlcInstalled). Defaults app_id to the credentials-configured Steam app id when the
        // caller omits it (per plan constraint), guarding a null credentials/backend instance.
        dist.set_function("is_product_owned", [](sol::object, sol::optional<std::string> appId) -> bool {
            std::string id = appId.value_or(
                core::DistributionCredentials::instance() ? core::DistributionCredentials::instance()->steamAppId() : std::string());
            auto* s = network::Steam::instance();
            if (!s || id.empty()) return false;
            AppId_t app = 0;
            try { app = static_cast<AppId_t>(std::stoul(id)); } catch (...) { return false; }
            return s->isProductOwned(app);
        });

        // Mirrors Steam:is_product_installed body: hard-coded true (no installed-check backend
        // exists in network::Steam), same as SteamBinding.cpp's lambda. appId is accepted (and
        // defaulted like is_product_owned) for signature parity but unused, matching Steam:.
        dist.set_function("is_product_installed", [](sol::object, sol::optional<std::string> appId) -> bool {
            (void)appId;
            return true;
        });

        // Mirrors Steam:is_app_installed body: hard-coded true, same reasoning as above.
        dist.set_function("is_app_installed", [](sol::object, sol::optional<std::string> appId) -> bool {
            (void)appId;
            return true;
        });

        // No Steam:current_language exists in SteamBinding.cpp (grepped; absent), so per the plan's
        // documented fallback this uses core::SystemInfo::instance()->language() (an Idstring)
        // stringified via tostring().
        dist.set_function("language", []() -> std::string {
            auto* si = core::SystemInfo::instance();
            return si ? si->language().tostring() : std::string();
        });

        // No Steam:available_languages exists in SteamBinding.cpp either. Derived directly from
        // ISteamApps::GetAvailableGameLanguages (the same Steamworks SDK the Steam: bindings
        // already use), split on ',' into a 1-indexed table of language codes. Documented fallback
        // (not invented backend behavior -- this is the real Steamworks API for this query).
        dist.set_function("available_languages", [lua](sol::object) mutable -> sol::table {
            sol::table t = lua.create_table();
            if (!SteamApps()) return t;
            std::string langs = SteamApps()->GetAvailableGameLanguages();
            int idx = 1;
            size_t start = 0;
            while (start <= langs.size()) {
                size_t comma = langs.find(',', start);
                std::string tok = (comma == std::string::npos) ? langs.substr(start) : langs.substr(start, comma - start);
                if (!tok.empty()) t[idx++] = tok;
                if (comma == std::string::npos) break;
                start = comma + 1;
            }
            return t;
        });

        // Mirrors Steam:set_rich_presence body.
        dist.set_function("set_rich_presence", [](sol::object, const std::string& key, sol::object val) -> bool {
            if (!SteamFriends()) return false;
            const std::string v = val.is<std::string>() ? val.as<std::string>() : std::string();
            return SteamFriends()->SetRichPresence(key.c_str(), v.empty() ? nullptr : v.c_str());
        });

        // Mirrors Steam:clear_rich_presence body.
        dist.set_function("clear_rich_presence", [](sol::object) {
            if (SteamFriends()) SteamFriends()->ClearRichPresence();
        });

        // Mirrors Steam:set_connect_string body.
        dist.set_function("set_connect_string", [](sol::object, sol::object s) {
            if (!SteamFriends()) return;
            const std::string v = s.is<std::string>() ? s.as<std::string>() : std::string();
            SteamFriends()->SetRichPresence("connect", v.empty() ? nullptr : v.c_str());
        });

        // No Steam:get_connect_string exists in SteamBinding.cpp. Derived as the read-back
        // counterpart of set_connect_string above: reads the local user's "connect" rich-presence
        // key via the same ISteamFriends API SteamLuaApi's User::rich_presence(key) uses.
        dist.set_function("connect_string", []() -> std::string {
            if (!SteamFriends() || !SteamUser()) return std::string();
            const char* v = SteamFriends()->GetFriendRichPresence(SteamUser()->GetSteamID(), "connect");
            return v ? std::string(v) : std::string();
        });

#else
        // Base tree without the Steam backend: keep the full Distribution Lua surface present as
        // safe no-backend stubs. PD2's distributionwrapper.lua builds its Steam facade by forwarding
        // to these names, so a missing method here is a boot-time Lua error even in offline mode.
        dist.set_function("logged_on", [] { return false; });
        const std::string localUserId = "0";
        sol::table localUser = makeSteamStubUser(lua, localUserId);
        dist.set_function("local_user_id", [localUserId] { return localUserId; });
        dist.set_function("local_account_id", [localUserId] { return localUserId; });
        dist.set_function("local_user", [localUser](sol::object) -> sol::table { return localUser; });
        dist.set_function("user_from_id", [lua, localUser](sol::object, sol::object idObj) mutable -> sol::table {
            std::string id;
            if (idObj.is<std::string>()) id = idObj.as<std::string>();
            else if (idObj.is<double>()) id = std::to_string(static_cast<long long>(idObj.as<double>()));
            if (id.empty() || id == "0") return localUser;
            return makeSteamStubUser(lua, id);
        });
        dist.set_function("friends", [lua](sol::object) mutable -> sol::table {
            return lua.create_table();
        });
        dist.set_function("recently_played_with_friends", [lua](sol::object) mutable -> sol::table {
            return lua.create_table();
        });
        dist.set_function("is_friend", [](sol::object, sol::object) -> bool { return false; });
        dist.set_function("set_played_with", [](sol::object, sol::object) {});
        dist.set_function("is_product_owned", [](sol::object, sol::optional<std::string>) -> bool { return false; });
        dist.set_function("is_product_installed", [](sol::object, sol::optional<std::string>) -> bool { return true; });
        dist.set_function("is_app_installed", [](sol::object, sol::optional<std::string>) -> bool { return true; });
        dist.set_function("language", [] { return std::string("english"); });
        dist.set_function("available_languages", [lua](sol::object) mutable -> sol::table {
            sol::table t = lua.create_table();
            t[1] = "english";
            return t;
        });
        dist.set_function("set_rich_presence", [](sol::object, const std::string&, sol::object) -> bool { return false; });
        dist.set_function("clear_rich_presence", [](sol::object) {});
        dist.set_function("set_connect_string", [](sol::object, sol::object) {});
        dist.set_function("connect_string", [](sol::object) -> std::string { return std::string(); });
#endif

        dist.set_function("server_time", []() -> int64_t {
            return static_cast<int64_t>(std::time(nullptr));
        });

        // Routes to the same CurlRequestHandler backend Steam:http_request/http_request_post/
        // http_request_put use (SteamBinding.cpp), dispatching on `method` instead of having three
        // separate entry points. The upstream Distribution:http_request GET wrapper installs
        // new_callback(error_code, status_code, response_body) and checks
        // "status_code >= 200 and status_code <= 206", so the callback here must fire with THREE
        // args in that shape. The asynchronous backend preserves the actual HTTP status and body,
        // including HTTP errors; error_code reports transport failure separately.
        // Invoked as a sol::protected_function so a Lua-side error inside the callback is caught and
        // logged instead of escaping as a sol panic (matches the protected-call pattern used
        // elsewhere in this file, e.g. inventory()'s callbacks).
        dist.set_function("make_http_request", [](sol::object, const std::string& method, const std::string& url,
                                                     sol::object clbk, sol::object hdrs,
                                                     sol::optional<std::string> contentType,
                                                     sol::optional<std::string> body,
                                                     sol::optional<size_t> bodySize,
                                                     sol::this_state ts) {
            static network::request::CurlRequestHandler s_http;
            network::request::CurlRequestHandler::ResponseCallback cb;
            if (clbk.is<sol::function>()) {
                auto handle = ownScriptCallback<void(const network::request::HttpResponse&)>(ts,
                    [fn = clbk.as<sol::protected_function>()](const network::request::HttpResponse& response) {
                        auto r = fn(response.success ? 0 : 1, response.statusCode, response.body);
                        if (!r.valid()) { sol::error e = r; std::printf("[Distribution] make_http_request cb error: %s\n", e.what()); }
                    });
                cb = [handle](const network::request::HttpResponse& response) { handle(response); };
            }
            std::unordered_map<std::string, std::string> headers;
            if (hdrs.is<sol::table>())
                for (auto& [k, v] : hdrs.as<sol::table>())
                    if (k.is<std::string>() && v.is<std::string>()) headers[k.as<std::string>()] = v.as<std::string>();
            std::string m = method;
            for (auto& c : m) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            const std::string b = body.value_or(std::string());
            s_http.request(m, url, std::move(cb), contentType.value_or(std::string()),
                           b, bodySize.value_or(b.size()), headers);
        });

        // --- Stubs (no backend; documented safe defaults per the plan) ------------------------
        dist.set_function("sandbox_identifier", [](sol::object) -> std::string { return std::string(); }); // STUB -> ""
        dist.set_function("is_from_free_weekend", [](sol::object) -> bool { return false; }); // STUB -> false
        dist.set_function("is_running_on_handheld", [](sol::object) -> bool { return false; }); // STUB -> false
        dist.set_function("save_storage_file_exists", [](sol::object, sol::variadic_args) -> bool { return false; }); // STUB -> false
        dist.set_function("save_storage_copy_file", [](sol::object, sol::variadic_args) {}); // STUB -> no-op

        // STUB: no persistent login-hook exists on network::Steam yet. If already logged in,
        // invoke the callback immediately (matches the plan's "invoke now" branch); otherwise the
        // callback is not stored and will not fire later (documented limitation, no-op branch).
#ifdef PETROL_ENABLE_STEAM
        dist.set_function("add_login_callback", [](sol::object, sol::object cb) {
            if (cb.get_type() != sol::type::function) return;
            auto* s = network::Steam::instance();
            if (s && s->isInitialized()) {
                sol::protected_function f = cb.as<sol::function>();
                sol::protected_function_result r = f();
                if (!r.valid()) {
                    sol::error e = r;
                    std::printf("[Distribution] add_login_callback callback error: %s\n", e.what());
                }
            }
        });

        // --- Task 4: overlay, callbacks, avatars & textures -----------------------------------

        // Mirrors Steam:overlay_enabled body.
        dist.set_function("overlay_available", [](sol::object) -> bool {
            auto* s = network::Steam::instance();
            return s && s->isOverlayEnabled();
        });

        // Mirrors Steam:overlay_open body (url/store special-cases, else raw dialog activation).
        dist.set_function("overlay_open", [](sol::this_state ts, sol::object, const std::string& type,
                                             sol::object data) -> bool {
            steamapi::logOverlayCaller(ts.lua_state(), "Distribution:overlay_open", type);
            auto* s = network::Steam::instance();
            if (!s) return false;
            if (type == "url" && data.is<std::string>()) {
                s->activateOverlayToWebPage(data.as<std::string>());
                return true;
            }
            if (type == "store" && data.is<double>()) {
                s->activateOverlayToStore(static_cast<AppId_t>(data.as<double>()), k_EOverlayToStoreFlag_None);
                return true;
            }
            return s->activateOverlay(type);
        });

        // Mirrors Steam:overlay_activate body. `flags` is accepted for the 3.0 signature but
        // unused, matching the backend (which computes k_EOverlayToStoreFlag_None itself); the
        // wrapper's "invite" -> game/LobbyInvite dialog-name remap happens Lua-side, so `type`/
        // `dest` are passed through raw here.
        dist.set_function("open_overlay", [](sol::this_state ts, sol::object, const std::string& type,
                                             sol::object dest, sol::object flags) {
            (void)flags;
            steamapi::logOverlayCaller(ts.lua_state(), "Distribution:open_overlay", type);
            auto* s = network::Steam::instance();
            if (!s) return;
            if (type == "url" && dest.is<std::string>()) {
                s->activateOverlayToWebPage(dest.as<std::string>());
            } else if (type == "store" && dest.is<double>()) {
                s->activateOverlayToStore(static_cast<AppId_t>(dest.as<double>()), k_EOverlayToStoreFlag_None);
            } else {
                s->activateOverlay(type);
            }
        });

        // Mirrors Steam:overlay_listener, which stores a SINGLE callback fired with (bool active).
        // The 3.0 surface splits this into open/close callbacks, so we dispatch on the active flag.
        dist.set_function("set_overlay_callbacks", [](sol::object, sol::object openCb, sol::object closeCb, sol::this_state ts) {
            auto* s = network::Steam::instance();
            if (!s) return;
            if (openCb.get_type() != sol::type::function && closeCb.get_type() != sol::type::function) {
                s->setOverlayListener(nullptr);
                return;
            }
            auto open  = openCb.get_type()  == sol::type::function ? ownScriptCallback<void()>(ts, openCb)  : scripting::ScriptCallback<void()>{};
            auto close = closeCb.get_type() == sol::type::function ? ownScriptCallback<void()>(ts, closeCb) : scripting::ScriptCallback<void()>{};
            s->setOverlayListener([open, close](bool active) {
                if (active) { if (open.valid()) open(); }
                else        { if (close.valid()) close(); }
            });
        });

        // Mirrors Steam:request_listener body directly (same (join_request, server_request) shape).
        dist.set_function("set_join_callbacks", [](sol::object, sol::object joinCb, sol::object serverCb, sol::this_state ts) {
            auto* s = network::Steam::instance();
            if (!s) return;
            network::JoinRequestCallback jCb;
            network::ServerRequestCallback sCb;
            if (joinCb.get_type() == sol::type::function) {
                auto handle = ownScriptCallback<void(const std::string&, const std::string&)>(ts, joinCb);
                jCb = [handle](const std::string& lobbyId, const std::string& friendId) { handle(lobbyId, friendId); };
            }
            if (serverCb.get_type() == sol::type::function) {
                auto handle = ownScriptCallback<void(const std::string&, const std::string&)>(ts, serverCb);
                sCb = [handle](const std::string& ip, const std::string& pw) { handle(ip, pw); };
            }
            s->setJoinRequestListener(std::move(jCb), std::move(sCb));
        });

        // Mirrors Steam:error_listener body: SteamBinding's error_listener is itself a documented
        // no-op stub (no backend wires a "disconnected" event through network::Steam), so this is
        // a STUB too -- the disconnected callback is accepted (signature parity) but not invoked.
        dist.set_function("set_error_callbacks", [](sol::object, sol::object disconnectedCb) {
            (void)disconnectedCb;
        }); // STUB (mirrors Steam:error_listener's no-op body)

        // Steamworks avatar size constants (0=small,1=medium,2=large), matching Steam:SMALL_AVATAR/
        // MEDIUM_AVATAR/LARGE_AVATAR. The plan expected these under a `ProfilePictureSize_*` name
        // already registered on `dist` from an earlier increment, but no such constants exist yet
        // anywhere in the codebase (grepped) -- registering them here so request_user_profile_picture
        // has a documented size contract.
        dist["ProfilePictureSize_Small"]  = 0;
        dist["ProfilePictureSize_Medium"] = 1;
        dist["ProfilePictureSize_Large"]  = 2;

        // Mirrors Steam:friend_avatar body (size, account_id, callback), using the local
        // buildAvatarTexture mirror above instead of SteamBinding's file-local static.
        dist.set_function("request_user_profile_picture", [lua](sol::object, sol::object sizeObj, sol::object userIdObj, sol::object cbObj, sol::this_state ts) {
            auto* s = network::Steam::instance();
            if (!s) return;
            int size = sizeObj.is<int>() ? sizeObj.as<int>()
                     : (sizeObj.is<double>() ? static_cast<int>(sizeObj.as<double>()) : 0);
            const uint64 friendId = toSteamId(userIdObj);
            if (cbObj.get_type() != sol::type::function) return;
            auto scriptCb = ownScriptCallback<void(sol::object)>(ts,
                [fn = cbObj.as<sol::protected_function>()](sol::object tex) {
                    auto r = fn(tex);
                    if (!r.valid()) { sol::error e = r; std::printf("[Distribution] request_user_profile_picture cb error: %s\n", e.what()); }
                });

            auto fire = [scriptCb](sol::object tex) {
                if (tex == sol::lua_nil) return;
                scriptCb(tex);
            };

            network::Steam* sp = s;
            int handle = s->avatarHandle(friendId, size, [sp, friendId, size, lua, fire]() {
                fire(buildAvatarTexture(lua, friendId, sp->avatarHandle(friendId, size, nullptr)));
            });
            if (handle > 0) fire(buildAvatarTexture(lua, friendId, handle));
        });

        // No Steam:steam_texture exists in SteamBinding.cpp (grepped; absent) -- documented STUB
        // returning nil rather than inventing a texture-cache backend.
        dist.set_function("distribution_texture", [](sol::object, sol::object) -> sol::object {
            return sol::lua_nil;
        }); // STUB -> nil

        // No texture cache exists to remove entries from -- documented no-op STUB.
        dist.set_function("remove_from_distribution_texture_cache", [](sol::object, sol::object) {
        }); // STUB -> no-op

        // No Steam:clear_image_cache exists in SteamBinding.cpp (grepped; absent) -- documented
        // no-op STUB.
        dist.set_function("clear_distribution_texture_cache", [](sol::object) {
        }); // STUB -> no-op

        // --- Task 5: sub-objects (achievements/leaderboard/inventory/ugc) --------------------

        // Mirrors Steam:sa_handler: returns the SAME shared SAHandler singleton/usertype Steam:
        // uses. Its usertype (registered by SteamBinding.cpp's registerSteam) now also carries the
        // 3.0 names (grant_achievement/remove_achievement/start_using_friends_achievements_cache/
        // stop_using_friends_achievements_cache/refresh_global_stats_callback) as aliases to the
        // same backend calls the old Steam: names use -- see SteamBinding.cpp's SAHandler usertype
        // for the alias definitions and the `initialized()` deviation note.
        dist.set_function("achievements", [](sol::object) -> network::steam::SAHandler* {
            return &network::steam::saHandler();
        });

        // Mirrors Steam:lb_handler: returns the same shared LBHandler singleton.
        dist.set_function("leaderboard", [](sol::object) -> network::steam::LBHandler* {
            return &network::steam::lbHandler();
        });

        // Mirrors Steam:ugc_handler, which in SteamBinding.cpp is itself a documented stub
        // returning nil unconditionally (no UGC handler backend exists anywhere in the codebase --
        // grepped). Guarded per the plan's "guard if the handler is absent" instruction.
        dist.set_function("ugc", [](sol::object) -> sol::object {
            return sol::lua_nil;
        }); // STUB -> nil (mirrors Steam:ugc_handler's stub; no UGC backend exists)

        // Mirrors the object Steam:inventory_load/inventory_reward/inventory_reward_promo/
        // inventory_reward_open/inventory_reward_unlock all operate on
        // (network::steam::inventoryHandler(), a singleton) -- wrapped as a small Lua-facing table
        // whose method names match distributionwrapper.lua's Distribution:inventory():X calls.
        // Built fresh per call, but every method dispatches to the SAME underlying singleton, so
        // in-flight requests are shared no matter how many times inventory() is invoked.
        dist.set_function("inventory", [lua](sol::object) mutable -> sol::table {
            sol::table inv = lua.create_table();

            // load_inventory_items(callback): mirrors Steam:inventory_load body.
            inv.set_function("load_inventory_items", [lua](sol::object, sol::object cbObj, sol::this_state ts) mutable {
                network::steam::InventoryLoadCb cb;
                if (cbObj.get_type() == sol::type::function) {
                    auto handle = ownScriptCallback<void(const std::string&, const std::vector<network::steam::InventoryItem>&)>(ts,
                        [fn = cbObj.as<sol::protected_function>(), lua](const std::string& error, const std::vector<network::steam::InventoryItem>& items) {
                            sol::object err = error.empty() ? sol::object(sol::lua_nil) : sol::make_object(lua, error);
                            auto r = fn(err, inventoryItemsToLua(lua, items));
                            if (!r.valid()) { sol::error e = r; std::printf("[Distribution] load_inventory_items cb error: %s\n", e.what()); }
                        });
                    cb = [handle](const std::string& error, const std::vector<network::steam::InventoryItem>& items) {
                        handle(error, items);
                    };
                }
                network::steam::inventoryHandler().loadAll(std::move(cb));
            });

            // reward_item_drop(def_id, callback): mirrors Steam:inventory_reward body (note the
            // wrapper calls this with (def_id, callback) -- the reverse arg order of
            // Steam:inventory_reward(callback, def_id) -- same underlying generateItems() call).
            inv.set_function("reward_item_drop", [lua](sol::object, sol::object defObj, sol::object cbObj, sol::this_state ts) mutable {
                int def = 0;
                if (defObj.is<int>())         def = defObj.as<int>();
                else if (defObj.is<double>()) def = static_cast<int>(defObj.as<double>());
                std::vector<int> defs;
                if (def > 1) defs.push_back(def);
                network::steam::InventoryLoadCb cb;
                if (cbObj.get_type() == sol::type::function) {
                    auto handle = ownScriptCallback<void(const std::string&, const std::vector<network::steam::InventoryItem>&)>(ts,
                        [fn = cbObj.as<sol::protected_function>(), lua](const std::string& error, const std::vector<network::steam::InventoryItem>& items) {
                            sol::object err = error.empty() ? sol::object(sol::lua_nil) : sol::make_object(lua, error);
                            auto r = fn(err, inventoryItemsToLua(lua, items));
                            if (!r.valid()) { sol::error e = r; std::printf("[Distribution] reward_item_drop cb error: %s\n", e.what()); }
                        });
                    cb = [handle](const std::string& error, const std::vector<network::steam::InventoryItem>& items) {
                        handle(error, items);
                    };
                }
                network::steam::inventoryHandler().generateItems(defs, std::move(cb));
            });

            // reward_item_promo(def_id, callback): mirrors Steam:inventory_reward_promo body
            // directly (same (def_id, callback) arg order).
            inv.set_function("reward_item_promo", [lua](sol::object, sol::object defObj, sol::object cbObj, sol::this_state ts) mutable {
                int def = 0;
                if (defObj.is<int>())         def = defObj.as<int>();
                else if (defObj.is<double>()) def = static_cast<int>(defObj.as<double>());
                network::steam::InventoryLoadCb cb;
                if (cbObj.get_type() == sol::type::function) {
                    auto handle = ownScriptCallback<void(const std::string&, const std::vector<network::steam::InventoryItem>&)>(ts,
                        [fn = cbObj.as<sol::protected_function>(), lua](const std::string& error, const std::vector<network::steam::InventoryItem>& items) {
                            sol::object err = error.empty() ? sol::object(sol::lua_nil) : sol::make_object(lua, error);
                            auto r = fn(err, inventoryItemsToLua(lua, items));
                            if (!r.valid()) { sol::error e = r; std::printf("[Distribution] reward_item_promo cb error: %s\n", e.what()); }
                        });
                    cb = [handle](const std::string& error, const std::vector<network::steam::InventoryItem>& items) {
                        handle(error, items);
                    };
                }
                network::steam::inventoryHandler().addPromoItem(def, std::move(cb));
            });

            // exchange_items(consume_instance_ids, output_def_id, callback): mirrors
            // Steam:inventory_reward_open/inventory_reward_unlock bodies, generalized to accept the
            // consume list as a Lua table (those two Steam: methods each hardcode a 1- or 2-element
            // consume list before calling this same exchangeItems backend).
            inv.set_function("exchange_items", [lua](sol::object, sol::object consumeObj, sol::object defObj, sol::object cbObj, sol::this_state ts) mutable {
                std::vector<uint64> consume;
                if (consumeObj.is<sol::table>())
                    for (const auto& entry : consumeObj.as<sol::table>()) {
                        consume.push_back(toSteamId(entry.second));
                    }
                int contentDef = 0;
                if (defObj.is<int>())         contentDef = defObj.as<int>();
                else if (defObj.is<double>()) contentDef = static_cast<int>(defObj.as<double>());
                std::vector<uint64> removedIds = consume;
                network::steam::InventoryLoadCb cb;
                if (cbObj.get_type() == sol::type::function) {
                    auto handle = ownScriptCallback<void(const std::string&, const std::vector<network::steam::InventoryItem>&)>(ts,
                        [fn = cbObj.as<sol::protected_function>(), lua, removedIds](const std::string& error, const std::vector<network::steam::InventoryItem>& items) {
                            sol::state_view L(lua);
                            sol::object err = error.empty() ? sol::object(sol::lua_nil) : sol::make_object(lua, error);
                            sol::table removed = L.create_table();
                            int i = 1;
                            for (uint64 id : removedIds) {
                                sol::table t = L.create_table();
                                t["instance_id"] = std::to_string(id);
                                removed[i++] = t;
                            }
                            auto r = fn(err, inventoryItemsToLua(lua, items), removed);
                            if (!r.valid()) { sol::error e = r; std::printf("[Distribution] exchange_items cb error: %s\n", e.what()); }
                        });
                    cb = [handle](const std::string& error, const std::vector<network::steam::InventoryItem>& items) {
                        handle(error, items);
                    };
                }
                network::steam::inventoryHandler().exchangeItems(consume, contentDef, std::move(cb));
            });

            // split_item_stack(source_instance_id, destination_instance_id, quantity, callback):
            // mapped from Steam:inventory_split_item/inventory_alter_stacks in
            // distributionwrapper.lua, but NEITHER of those exists in SteamBinding.cpp (grepped;
            // absent) and network::steam::InventoryHandler has no split/alter-stack API (its
            // surface is load/create-signature/verify-signature/generate/exchange only -- see
            // InventoryHandler.hpp). No backend to mirror, so this is a documented STUB: it invokes
            // the callback with a "no_backend" error and an empty item list rather than inventing
            // ISteamInventory TransferItemQuantity-style behavior.
            inv.set_function("split_item_stack", [lua](sol::object, sol::object, sol::object, sol::object, sol::object cbObj) mutable {
                if (cbObj.get_type() != sol::type::function) return;
                sol::protected_function f = cbObj.as<sol::function>();
                auto r = f(std::string("no_backend"), lua.create_table());
                if (!r.valid()) { sol::error e = r; std::printf("[Distribution] split_item_stack cb error: %s\n", e.what()); }
            }); // STUB -> callback(error="no_backend", {})

            return inv;
        });

#else
        // No Steam backend in the base build: expose the same Distribution surface as safe stubs.
        // distributionwrapper.lua forwards the 3.0 `Steam` methods and the game managers onto these
        // tables, so every name must exist even when no Steamworks backend is loaded.
        dist.set_function("add_login_callback", [](sol::object, sol::object) {});
        dist.set_function("overlay_available", [](sol::object) -> bool { return false; });
        dist.set_function("overlay_open", [](sol::object, sol::variadic_args) -> bool { return false; });
        dist.set_function("open_overlay", [](sol::object, sol::variadic_args) {});
        dist.set_function("set_overlay_callbacks", [](sol::object, sol::object, sol::object) {});
        dist.set_function("set_join_callbacks", [](sol::object, sol::object, sol::object) {});
        dist.set_function("set_error_callbacks", [](sol::object, sol::object) {});

        dist["ProfilePictureSize_Small"]  = 0;
        dist["ProfilePictureSize_Medium"] = 1;
        dist["ProfilePictureSize_Large"]  = 2;

        dist.set_function("request_user_profile_picture", [](sol::object, sol::object, sol::object, sol::object) {});
        dist.set_function("distribution_texture", [](sol::object, sol::object) -> sol::object { return sol::lua_nil; });
        dist.set_function("remove_from_distribution_texture_cache", [](sol::object, sol::object) {});
        dist.set_function("clear_distribution_texture_cache", [](sol::object) {});

        dist.set_function("achievements", [lua](sol::object) mutable -> sol::table {
            // distributionwrapper.lua's Steam:sa_handler() calls getmetatable(achievements) to
            // shadow the 2.x method names onto the 3.0 aliases, so expose the methods on a
            // metatable (like the real usertype) instead of as direct table fields.
            sol::table a = lua.create_table();
            sol::table m = lua.create_table();
            m["__index"] = m;
            a[sol::metatable_key] = m;
            m.set_function("init", [] { return true; });
            m.set_function("initialized", [] { return true; });
            m.set_function("store_data", [] {});
            m.set_function("clear_all_stats", [] {});
            m.set_function("stats_store_callback", [](sol::object, sol::object cb) {
                deferLuaCall(cb, std::string("success:stats"));
            });
            m.set_function("has_stat", [](sol::object, const std::string&) { return false; });
            m.set_function("has_stat_float", [](sol::object, const std::string&) { return false; });
            m.set_function("set_stat", [](sol::object, const std::string&, int32_t) {});
            m.set_function("set_stat_float", [](sol::object, const std::string&, float) {});
            m.set_function("set_stat_avgrate", [](sol::object, const std::string&, float, double) {});
            m.set_function("set_stats", [](sol::object, sol::table) {});
            m.set_function("get_stat", [](sol::object, const std::string&) -> int32_t { return 0; });
            m.set_function("get_stat_float", [](sol::object, const std::string&) -> double { return 0.0; });
            m.set_function("get_global_stat", [](sol::object, const std::string&, sol::object) -> int32_t { return 0; });
            m.set_function("get_global_stat_float", [](sol::object, const std::string&, sol::object) -> double { return 0.0; });
            m.set_function("get_lifetime_stat", [](sol::object, const std::string&) -> int32_t { return 0; });
            m.set_function("refresh_global_stats", [](sol::object) {});
            m.set_function("refresh_global_stats_cb", [](sol::object, sol::object cb) {
                deferLuaCall(cb, true);
            });
            m.set_function("refresh_global_stats_callback", [](sol::object, sol::object cb) {
                deferLuaCall(cb, true);
            });
            m.set_function("initialized_callback", [](sol::object, sol::object cb) {
                deferLuaCall(cb, std::string("success"));
            });
            m.set_function("achievement_store_callback", [](sol::object, sol::object cb) {
                deferLuaCall(cb);
            });
            m.set_function("set_achievement", [](sol::object, const std::string&) {});
            m.set_function("grant_achievement", [](sol::object, const std::string&) {});
            m.set_function("achievement_attribute", [](sol::object, const std::string&, const std::string&) -> std::string {
                return {};
            });
            m.set_function("clear_achievement", [](sol::object, const std::string&) {});
            m.set_function("remove_achievement", [](sol::object, const std::string&) {});
            m.set_function("has_achievement", [](sol::object, const std::string&) { return false; });
            m.set_function("achievement_unlock_time", [](sol::object, const std::string&) -> uint32_t { return 0; });
            m.set_function("achievement_achieved_percent", [](sol::object, const std::string&) -> double { return 0.0; });
            m.set_function("achievement_icon", [](sol::object, const std::string&) -> int { return 0; });
            m.set_function("indicate_achievement_progress", [](sol::object, const std::string&, uint32_t, uint32_t) {});
            m.set_function("friends_achievements_cache", [](sol::object, sol::object cb) {
                deferLuaCall(cb, true);
            });
            m.set_function("start_using_friends_achievements_cache", [](sol::object, sol::object cb) {
                deferLuaCall(cb, true);
            });
            m.set_function("friends_achievements_clear", [](sol::object) {});
            m.set_function("stop_using_friends_achievements_cache", [](sol::object) {});
            m.set_function("friends_with_achievement", [](sol::object, sol::variadic_args) {});
            m.set_function("concurrent_users_callback", [](sol::object, sol::object cb) {
                deferLuaCall(cb, 0);
            });
            m.set_function("get_concurrent_users", [](sol::object) -> int { return 0; });
            return a;
        });

        dist.set_function("leaderboard", [lua](sol::object) mutable -> sol::table {
            sol::table lb = lua.create_table();
            lb.set_function("register_storage_done_callback", [](sol::object, sol::object) {});
            lb.set_function("register_mappings_done_callback", [](sol::object, sol::object) {});
            lb.set_function("request_storage", [](sol::object, sol::variadic_args) {});
            lb.set_function("request_upload", [](sol::object, sol::variadic_args) {});
            return lb;
        });
        dist.set_function("ugc", [](sol::object) -> sol::object { return sol::lua_nil; });

        dist.set_function("inventory", [lua](sol::object) mutable -> sol::table {
            sol::table inv = lua.create_table();
            inv.set_function("load_inventory_items", [lua](sol::object, sol::variadic_args va) mutable {
                if (va.size() == 0) return;
                sol::object cb = va[va.size() - 1];
                deferLuaCall(cb, sol::object(sol::lua_nil), lua.create_table());
            });
            inv.set_function("reward_item_drop", [lua](sol::object, sol::variadic_args va) mutable {
                if (va.size() == 0) return;
                sol::object cb = va[va.size() - 1];
                deferLuaCall(cb, sol::object(sol::lua_nil), lua.create_table());
            });
            inv.set_function("reward_item_promo", [lua](sol::object, sol::variadic_args va) mutable {
                if (va.size() == 0) return;
                sol::object cb = va[va.size() - 1];
                deferLuaCall(cb, sol::object(sol::lua_nil), lua.create_table());
            });
            inv.set_function("exchange_items", [lua](sol::object, sol::variadic_args va) mutable {
                if (va.size() == 0) return;
                sol::object cb = va[va.size() - 1];
                deferLuaCall(cb, sol::object(sol::lua_nil), lua.create_table(), lua.create_table());
            });
            inv.set_function("split_item_stack", [lua](sol::object, sol::variadic_args va) mutable {
                if (va.size() == 0) return;
                sol::object cb = va[va.size() - 1];
                deferLuaCall(cb, std::string("no_backend"), lua.create_table());
            });
            return inv;
        });
#endif

        sol::table mm = lua.create_named_table("DistributionMatchmaking");
        mm.set_function("type", []() { return core::DistributionMatchmaking::instance().type(); });
        mm.set_function("network_protocol",
                        []() { return core::DistributionMatchmaking::instance().network_protocol(); });

        // --- Task 6: tickets, lobby, browser, voice -------------------------------------------

        // distributionwrapper.lua's Steam:create_ticket(intended_verifier) calls this with a SINGLE
        // argument: the peer that will verify the ticket. The ticket is bound to that peer.
#ifdef PETROL_ENABLE_STEAM
        mm.set_function("create_secure_ticket_for_peer", [](sol::object, sol::object verifyer) -> std::string {
            auto* s = network::Steam::instance();
            return s ? s->createTicket(toSteamId(verifyer)) : std::string();
        });

        // Mirrors Steam:destroy_ticket body.
        mm.set_function("destroy_secure_ticket_for_peer", [](sol::object, sol::object acc) {
            auto* s = network::Steam::instance();
            if (s) s->destroyTicket(toSteamId(acc));
        });

        // Mirrors Steam:begin_ticket_session body.
        mm.set_function("begin_secure_ticket_session_for_peer", [](sol::object, sol::object acc, sol::object ticketObj, sol::object cbObj, sol::this_state ts) -> bool {
            auto* s = network::Steam::instance();
            if (!s) return false;
            const std::string ticket = ticketObj.is<std::string>() ? ticketObj.as<std::string>() : std::string();
            network::TicketVerifyCallback cb;
            if (cbObj.get_type() == sol::type::function) {
                auto handle = ownScriptCallback<void(bool, const std::string&)>(ts, cbObj);
                cb = [handle](bool ok, const std::string& reason) { handle(ok, reason); };
            }
            return s->beginTicketSession(toSteamId(acc), ticket, std::move(cb));
        });

        // Mirrors Steam:end_ticket_session body.
        mm.set_function("end_secure_ticket_session_for_peer", [](sol::object, sol::object acc) {
            auto* s = network::Steam::instance();
            if (s) s->endTicketSession(toSteamId(acc));
        });

        // Mirrors Steam:create_lobby body: callback(result_string, lobby_ptr).
        mm.set_function("create_lobby", [](sol::object, sol::object cb, sol::optional<int> maxMembers, sol::object lobbyTypeObj, sol::this_state ts) {
            auto* s = network::Steam::instance();
            if (!s) return;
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
                    [fn = cb.as<sol::protected_function>(), sp = s](bool success, const std::string& id) {
                        (void)id;
                        if (success) fn(std::string("success"), sp->lobby());
                        else         fn(std::string("failed"), sol::lua_nil);
                    });
                callback = [handle](bool success, const std::string& id) { handle(success, id); };
            }
            s->createLobby(std::move(callback), maxMembers.value_or(4), lobbyType);
        });

        // Mirrors Steam:join_lobby body.
        mm.set_function("join_lobby", [](sol::object, const std::string& lobbyId, sol::object cb, sol::this_state ts) {
            auto* s = network::Steam::instance();
            if (!s) return;
            network::LobbyCallback callback;
            if (cb.get_type() == sol::type::function) {
                auto handle = ownScriptCallback<void(bool, const std::string&)>(ts,
                    [fn = cb.as<sol::protected_function>(), sp = s](bool success, const std::string&) {
                        if (success) fn(std::string("success"), sp->lobby());
                        else         fn(std::string("failed"), sol::lua_nil);
                    });
                callback = [handle](bool success, const std::string& id) { handle(success, id); };
            }
            s->joinLobby(lobbyId, std::move(callback));
        });

        // New-style async lobby lookup. distributionwrapper.lua documents Steam:lobby(lobby_id) as
        // a breaking-change error directing callers here instead, with an async
        // (lobby, result, intended_lobby_id) callback shape. There is no separate async-request
        // backend for a foreign lobby lookup -- network::Steam::lobby(id) (the body Steam:lobby
        // mirrors) is a synchronous pointer/id setter, so the callback fires synchronously with the
        // same SteamLobby* Steam:lobby(id) returns. `from_browser` is accepted for signature parity
        // (distinguishes a CrimeNet-browser-originated id from a direct id) but unused, since the
        // lookup path is identical either way.
        mm.set_function("lobby_from_id", [lua](sol::object, sol::object idObj, sol::object /*fromBrowser*/, sol::object cbObj) {
            auto* s = network::Steam::instance();
            const std::string intendedId = idObj.is<std::string>() ? idObj.as<std::string>() : std::to_string(toSteamId(idObj));
            network::SteamLobby* lobbyPtr = nullptr;
            bool ok = false;
            if (s) {
                uint64 id = toSteamId(idObj);
                if (id) { s->lobby()->setLobbyId(CSteamID(id)); ok = true; }
                lobbyPtr = s->lobby();
            }
            if (cbObj.get_type() != sol::type::function) return;
            sol::protected_function f = cbObj.as<sol::function>();
            sol::object lobbyObj = lobbyPtr ? sol::make_object(lua, lobbyPtr) : sol::object(sol::lua_nil);
            auto r = f(lobbyObj, std::string(ok ? "success" : "failed"), intendedId);
            if (!r.valid()) { sol::error e = r; std::printf("[DistributionMatchmaking] lobby_from_id cb error: %s\n", e.what()); }
        });

        // Mirrors the global LobbyBrowser(refresh_cb, error_cb) constructor (registerLobbyBrowser in
        // SteamBinding.cpp): builds a network::LobbyBrowser and wires on_match as its single refresh
        // callback. The original constructor also accepts (but ignores) a second callback, matching
        // distributionwrapper.lua's LobbyBrowser(on_match_callback, on_update_callback) -- only
        // on_match_callback ends up wired; on_update is accepted for signature parity but unused
        // (same behavior as the ctor it mirrors).
        mm.set_function("create_lobby_browser", [](sol::object, sol::object onMatch, sol::object /*onUpdate*/, sol::this_state ts) {
            auto b = std::make_shared<network::LobbyBrowser>();
            if (onMatch.get_type() == sol::type::function) {
                auto handle = ownScriptCallback<void()>(ts,
                    [fn = onMatch.as<sol::protected_function>()]() {
                        auto r = fn();
                        if (!r.valid()) { sol::error e = r; std::printf("[DistributionMatchmaking] create_lobby_browser refresh cb error: %s\n", e.what()); }
                    });
                b->setRefreshCallback([handle]() { handle(); });
            }
            return b;
        });

        // Mirrors Steam:is_user_product_owned body (network::Steam::isUserInSource via
        // ISteamUser::UserHasLicenseForApp).
        mm.set_function("does_peer_own_product", [](sol::object, sol::object idObj, sol::object appObj) -> bool {
            auto* s = network::Steam::instance();
            if (!s) return false;
            CSteamID id;
            if (idObj.is<std::string>()) { try { id = CSteamID(std::stoull(idObj.as<std::string>())); } catch (...) {} }
            else if (idObj.is<double>()) id = CSteamID(static_cast<uint64>(idObj.as<double>()));
            AppId_t app = 0;
            if (appObj.is<int>())         app = static_cast<AppId_t>(appObj.as<int>());
            else if (appObj.is<double>()) app = static_cast<AppId_t>(appObj.as<double>());
            else if (appObj.is<std::string>()) { try { app = static_cast<AppId_t>(std::stoul(appObj.as<std::string>())); } catch (...) {} }
            return s->isUserInSource(id, app) != k_EUserHasLicenseResultDoesNotHaveLicense;
        });

        // Mirrors Steam:voip_handler body: returns the same shared VoipHandler singleton.
        mm.set_function("voice_chat", [](sol::object) -> network::steam::VoipHandler* {
            return &network::steam::voipHandler();
        });

        // Remaining DistributionMatchmaking methods from the native registrar that
        // game managers call at init (SocialHubManager etc.). Backed by network::Steam where trivial,
        // otherwise safe stubs — enough to boot; refine (real lobby-invite/external-friend handling)
        // when those features are exercised.
        mm.set_function("set_lobby_invite_callbacks", [](sol::object, sol::variadic_args) {});
        mm.set_function("request_lobby_join", [](sol::object, sol::variadic_args) {});
        mm.set_function("lobby_from_hash", [](sol::object, sol::variadic_args) -> sol::object { return sol::lua_nil; });
        mm.set_function("user_id", [](sol::object) {
            auto* s = network::Steam::instance();
            return s ? std::to_string(s->userId().ConvertToUint64()) : std::string();
        });
        mm.set_function("logged_on", [](sol::object) { return network::Steam::instance() != nullptr; });
        mm.set_function("user_from_id", [lua](sol::object, sol::object id) {
            return scripting::bindings::steamapi::makeUser(lua, toSteamId(id));
        });
        mm.set_function("search_users_from_id", [](sol::object, sol::variadic_args) {});
        mm.set_function("add_external_friend_id", [](sol::object, sol::variadic_args) {});
        mm.set_function("remove_external_friend_id", [](sol::object, sol::variadic_args) {});
        mm.set_function("external_friend_ids", [](sol::object, sol::this_state ts) { return sol::state_view(ts).create_table(); });
#else
        mm.set_function("create_secure_ticket_for_peer", [](sol::object, sol::object) -> std::string { return {}; });
        mm.set_function("destroy_secure_ticket_for_peer", [](sol::object, sol::object) {});
        mm.set_function("begin_secure_ticket_session_for_peer", [](sol::object, sol::object, sol::object, sol::object) -> bool {
            return false;
        });
        mm.set_function("end_secure_ticket_session_for_peer", [](sol::object, sol::object) {});
        mm.set_function("create_lobby", [](sol::object, sol::object cb, sol::variadic_args) {
            deferLuaCall(cb, std::string("failed"), sol::object(sol::lua_nil));
        });
        mm.set_function("join_lobby", [](sol::object, sol::object, sol::object cb, sol::variadic_args) {
            deferLuaCall(cb, std::string("failed"), sol::object(sol::lua_nil));
        });
        mm.set_function("lobby_from_id", [](sol::object, sol::object idObj, sol::object, sol::object cb) {
            std::string intendedId = idObj.is<std::string>() ? idObj.as<std::string>() : std::string("0");
            deferLuaCall(cb, sol::object(sol::lua_nil), std::string("failed"), intendedId);
        });
        mm.set_function("create_lobby_browser", [lua](sol::object, sol::object, sol::object) mutable -> sol::table {
            sol::table b = lua.create_table();
            b.set_function("set_interest_keys", [](sol::object, sol::variadic_args) {});
            b.set_function("set_friends_only", [](sol::object, sol::variadic_args) {});
            b.set_function("set_distance_filter", [](sol::object, sol::variadic_args) {});
            b.set_function("clear_lobby_filters", [](sol::object, sol::variadic_args) {});
            b.set_function("set_max_lobby_return_count", [](sol::object, sol::variadic_args) {});
            b.set_function("set_lobby_filter", [](sol::object, sol::variadic_args) {});
            b.set_function("refresh", [](sol::object, sol::variadic_args) {});
            b.set_function("refresh_lan", [](sol::object, sol::variadic_args) {});
            b.set_function("lobbies", [lua](sol::object) mutable -> sol::table { return lua.create_table(); });
            return b;
        });
        mm.set_function("does_peer_own_product", [](sol::object, sol::object, sol::object) { return true; });
        mm.set_function("voice_chat", [lua](sol::object) mutable -> sol::table {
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
        });
        mm.set_function("set_lobby_invite_callbacks", [](sol::object, sol::variadic_args) {});
        mm.set_function("request_lobby_join", [](sol::object, sol::variadic_args) {});
        mm.set_function("lobby_from_hash", [](sol::object, sol::variadic_args) -> sol::object { return sol::lua_nil; });
        mm.set_function("user_id", [](sol::object) -> std::string { return "0"; });
        mm.set_function("logged_on", [](sol::object) { return false; });
        mm.set_function("user_from_id", [lua](sol::object, sol::object idObj) mutable -> sol::table {
            std::string id;
            if (idObj.is<std::string>()) id = idObj.as<std::string>();
            else if (idObj.is<double>()) id = std::to_string(static_cast<long long>(idObj.as<double>()));
            if (id.empty()) id = "0";
            return makeSteamStubUser(lua, id);
        });
        mm.set_function("search_users_from_id", [](sol::object, sol::variadic_args) {});
        mm.set_function("add_external_friend_id", [](sol::object, sol::variadic_args) {});
        mm.set_function("remove_external_friend_id", [](sol::object, sol::variadic_args) {});
        mm.set_function("external_friend_ids", [lua](sol::object) mutable -> sol::table { return lua.create_table(); });
#endif
        mm["LobbyType_Public"]      = 1;
        mm["LobbyType_FriendsOnly"] = 2;
        mm["LobbyType_Private"]     = 3;
        mm["LobbyType_Invisible"]   = 4;

        // Distribution:create_secure_ticket_for_services(service, callback) — builds a web-API auth
        // ticket per service (AccelByte telemetry/login; tdvshelper, loginentitlement). Stub: the
        // menu does not need telemetry auth. Refine with GetAuthTicketForWebApi if a service needs it.
        dist.set_function("create_secure_ticket_for_services", [](sol::object, sol::variadic_args) {});

        // --- Diesel native-class reflection shims (for upstream distributionwrapper.lua) ---
        // (a) The wrapper does `getmetatable(Distribution).ugc and Distribution:ugc()`, expecting a
        //     native object's metatable to expose its methods (in Diesel these are usertypes). Our
        //     Distribution/DistributionMatchmaking are plain tables, so make each its own metatable
        //     — getmetatable(X) then returns the method-holding table itself.
        // (b) Diesel keeps every native class in a global `__classes` table so Lua can extend them
        //     (e.g. `function __classes.SystemInfo:matchmaking_protocol() ... end`). Provide it,
        //     auto-vivifying a per-class table whose reads fall back to the real global class.
        lua.script(R"LUA(
            setmetatable(Distribution, Distribution)
            setmetatable(DistributionMatchmaking, DistributionMatchmaking)
            if not __classes then
                __classes = setmetatable({}, { __index = function(t, k)
                    local cls = setmetatable({}, { __index = _G[k] })
                    rawset(t, k, cls)
                    return cls
                end })
            end
        )LUA");
    }
}
