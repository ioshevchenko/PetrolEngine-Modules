#include "NetworkBinding.hpp"
#include "EventManagerBinding.hpp"
#include "network/NetworkState.hpp"
#ifdef PETROL_ENABLE_STEAM
#include "Steam.hpp"
#endif
#include "diesel/network/RpcManager.hpp"
#include "core/Idstring.hpp"
#include "core/Math/Vector3.hpp"
#include "core/Math/Quaternion.hpp"
#include "world/GameObject.hpp"
#include "world/Scene.hpp"
#include "physics/PhysicsWorld.hpp"
#include "diesel/network/UnitNetworkManager.h"
#include "core/Manager/PackageManager.hpp"
#include "diesel/runtime/DieselUnitRegistry.hpp"
#include "diesel/network/RpcConnection.hpp"
#include "ScriptDataBridge.hpp"
#include "WorldBinding.hpp"
#include "diesel/formats/ScriptDataWriter.hpp"
#include "diesel/network/WorldStream.hpp"
#include "diesel/network/UnitDataBlob.hpp"
#include "diesel/network/RpcRegistry.hpp"
#include "diesel/network/LuaValue.hpp"
#include "diesel/network/SnapshotReceiver.hpp"
#include "diesel/world/UnitSnapshotAdapter.hpp"
#include "diesel/network/HostUnitSpawn.hpp"
#include "diesel/network/NetworkSpawn.hpp"
#include "core/Color.hpp"
#include "core/Math/Polar.hpp"
#include "core/Math/Hash64.hpp"
#include "diesel/world/UnitNetworkSpec.hpp"
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <cstdio>
#include <memory>
#include <optional>
#include <tuple>
#include <vector>
#include <unordered_map>

namespace scripting::bindings {

    using network::NetworkState;
    using network::NetworkRole;

    // Scene-sync receive state (native keeps one active transfer, accepted only from the stored
    // server). File-scope so unbind can drop a transfer that was interrupted MID-way.
    static network::rpc::worldsync::SnapshotReceiver s_snapshotReceiver;


    static uint32_t fbits(float f) { uint32_t u; std::memcpy(&u, &f, 4); return u; }

    static std::vector<uint64_t> rpcConnectionAddresses(const RpcConnection& c) {
        if (!c.multi && c.remoteId == 0) return {};
        return c.addresses();
    }

    static void setRpcConnectionTargets(RpcConnection& c, std::vector<uint64_t> targets) {
        c.remoteId = targets.empty() ? 0 : targets.front();
        if (targets.size() == 1) {
            c.multi = false;
            c.targets.clear();
        } else {
            c.multi = true;
            c.targets = std::move(targets);
        }
    }

    // The worldsync profile for the locally-running Diesel version: Crate packages => 3.0 => DIESEL_3X,
    // else 2.x => DIESEL_2X (the verified default, also used if no package source is loaded yet).
    static const network::rpc::worldsync::WorldSyncProfile& activeWorldSyncProfile() {
        auto* pm = core::manager::PackageManager::instance();
        const bool crate = pm && pm->format() == core::package::PackageFormat::Crate;
        return network::rpc::worldsync::selectProfile(crate);
    }

    // Select the wire dialect of the running engine version: unit-ref widths (RpcRegistry), network id
    // allocator / ranges (UnitNetworkManager). 2.x values stay the default.
    static void applyWireProfile() {
        const bool is3x = activeWorldSyncProfile().v3Layout;
        network::rpc::RpcRegistry::instance().setWireProfile(is3x);
        core::manager::UnitNetworkManager::instance().configure(is3x);
    }

    // GameObject handles inside save()/load() data (stream type 10, GameObject class): while a blob is written,
    // s_saveUnitKeys maps the units that are IN that blob to their record unit id (subtag 0); while it is
    // applied, s_applyUnitKeys maps record unit id -> spawned unit (the native remap map), so
    // handles are rebound after the spawn pass. Main thread only.
    static const std::unordered_map<GameObject*, uint64_t>* s_saveUnitKeys = nullptr;
    static const std::unordered_map<uint64_t, GameObject*>* s_applyUnitKeys = nullptr;

    template <class T>
    struct ScopedPtr {
        T*& slot; T* prev;
        ScopedPtr(T*& s, T* v) : slot(s), prev(s) { slot = v; }
        ~ScopedPtr() { slot = prev; }
    };

    static void putF32(std::vector<uint8_t>& d, float f) {
        uint8_t t[4]; std::memcpy(t, &f, 4); d.insert(d.end(), t, t + 4);
    }
    static float getF32(const std::vector<uint8_t>& d, size_t i) {
        float f = 0.f;
        if ((i + 1) * 4 <= d.size()) std::memcpy(&f, d.data() + i * 4, 4);
        return f;
    }
    static uint64_t getU64(const std::vector<uint8_t>& d) {
        uint64_t v = 0;
        if (d.size() >= 8) std::memcpy(&v, d.data(), 8);
        return v;
    }

    // Subtag 2 reader: the nearest unit with that name around `pos`, max distance FLT_MAX.
    static GameObject* nearestUnitByName(uint64_t nameRaw, float x, float y, float z) {
        auto* world = core::Scene::instance();
        if (!world) return nullptr;
        GameObject* best = nullptr;
        float bestDist = FLT_MAX;
        for (const auto& up : world->getUnits()) {
            GameObject* u = up.get();
            if (!u || !GameObject::isLive(u) || u->getName().raw_hash() != nameRaw) continue;
            const auto p = u->getPosition();
            const float d = (p.x - x) * (p.x - x) + (p.y - y) * (p.y - y) + (p.z - z) * (p.z - z);
            if (!best || d < bestDist) { best = u; bestDist = d; }
        }
        return best;
    }

    // sol <-> neutral Lua value tree for the world-sync blob (3.0 and 2.x). Mapped userdata: Vector3,
    // Rotation (Quaternion, components assumed x,y,z,w - not re-verified for the Lua class), Polar, Color,
    // Idstring (raw hash), SlotMask as type 9; GameObject as type 10 (subtag 0 unit in this blob, 1 slot/world
    // id, 2 name + position). Functions, threads and other userdata become Unsupported: the table writer
    // drops those pairs (the native writer would truncate the table); nesting beyond the codec's depth
    // cap is dropped.
    static std::optional<network::rpc::worldsync::LuaValue> solToLuaValue(const sol::object& o, int depth = 0) {
        using LV = network::rpc::worldsync::LuaValue;
        namespace ws = network::rpc::worldsync;
        if (depth > ws::kLuaValueMaxDepth) return std::nullopt;
        switch (o.get_type()) {
            case sol::type::lua_nil:  return LV::nil();
            case sol::type::boolean:  return LV::boolean(o.as<bool>());
            case sol::type::number:   return LV::number(o.as<double>());
            case sol::type::string:   return LV::string(o.as<std::string>());
            case sol::type::table: {
                LV t = LV::table();
                for (const auto& [k, v] : o.as<sol::table>()) {
                    auto key = solToLuaValue(k, depth + 1);
                    auto val = solToLuaValue(v, depth + 1);
                    if (!key || !val || key->kind == LV::Kind::Nil) continue;
                    t.set(std::move(*key), std::move(*val));
                }
                return t;
            }
            case sol::type::userdata: {
                std::vector<uint8_t> d;
                if (o.is<core::math::Vector3>()) {
                    const auto& v = o.as<core::math::Vector3>();
                    putF32(d, v.x); putF32(d, v.y); putF32(d, v.z);
                    return LV::userdata(ws::kUdVector3, std::move(d));
                }
                if (o.is<core::math::Quaternion>()) {
                    const auto& q = o.as<core::math::Quaternion>();
                    putF32(d, q.x); putF32(d, q.y); putF32(d, q.z); putF32(d, q.w);   // ASSUMED x,y,z,w
                    return LV::userdata(ws::kUdRotation, std::move(d));
                }
                if (o.is<core::math::Polar>()) {
                    const auto& p = o.as<core::math::Polar>();
                    putF32(d, p.r); putF32(d, p.pitch); putF32(d, p.spin);
                    return LV::userdata(ws::kUdPolar, std::move(d));
                }
                if (o.is<core::Color>()) {
                    const auto& c = o.as<core::Color>();
                    putF32(d, c.r); putF32(d, c.g); putF32(d, c.b); putF32(d, c.a);
                    return LV::userdata(ws::kUdColor, std::move(d));
                }
                if (o.is<core::Idstring>()) {
                    const uint64_t h = o.as<core::Idstring>().raw_hash();
                    d.resize(8); std::memcpy(d.data(), &h, 8);
                    return LV::userdata(ws::kUdIdstring, std::move(d));
                }
                if (o.is<SlotMask>()) {
                    const uint64_t bits = o.as<SlotMask>().bits;   // 2 x u32 little-endian == u64 bytes
                    d.resize(8); std::memcpy(d.data(), &bits, 8);
                    return LV::userdata(ws::kUdSlotMask, std::move(d));
                }
                if (o.is<GameObject>()) {
                    GameObject* u = o.as<GameObject*>();
                    if (!u || !GameObject::isLive(u)) return LV::unsupported();
                    if (s_saveUnitKeys)
                        if (const auto it = s_saveUnitKeys->find(u); it != s_saveUnitKeys->end())
                            return LV::unitByKey(it->second);                                  // subtag 0
                    const int32_t slot = core::manager::UnitNetworkManager::instance().slotIdOf(u);
                    if (slot >= 0) return LV::unitByWorldId(static_cast<uint32_t>(slot));       // subtag 1
                    const auto pos = u->getPosition();                                         // subtag 2
                    return LV::unitByName(u->getName().raw_hash(), pos.x, pos.y, pos.z);
                }
                return LV::unsupported();
            }
            default: return LV::unsupported();   // function, thread, lightuserdata
        }
    }

    static sol::object luaValueToSol(sol::state_view lua, const network::rpc::worldsync::LuaValue& v) {
        using LV = network::rpc::worldsync::LuaValue;
        namespace ws = network::rpc::worldsync;
        switch (v.kind) {
            case LV::Kind::Bool:   return sol::make_object(lua, v.b);
            case LV::Kind::Number: return sol::make_object(lua, v.n);
            case LV::Kind::String: return sol::make_object(lua, v.s);
            case LV::Kind::Table: {
                sol::table t = lua.create_table();
                for (size_t i = 0; i < v.keys.size(); ++i) {
                    sol::object key = luaValueToSol(lua, v.keys[i]);
                    if (!key.valid() || key.get_type() == sol::type::lua_nil) continue;   // unresolvable key
                    t[key] = luaValueToSol(lua, v.vals[i]);
                }
                return t;
            }
            case LV::Kind::Userdata: {
                const auto& d = v.payload;
                switch (v.typeId) {
                    case ws::kUdVector3:
                        return sol::make_object(lua, core::math::Vector3(getF32(d, 0), getF32(d, 1), getF32(d, 2)));
                    case ws::kUdRotation:
                        return sol::make_object(lua, core::math::Quaternion(getF32(d, 0), getF32(d, 1), getF32(d, 2), getF32(d, 3)));
                    case ws::kUdPolar:
                        return sol::make_object(lua, core::math::Polar(getF32(d, 0), getF32(d, 1), getF32(d, 2)));
                    case ws::kUdColor:
                        return sol::make_object(lua, core::Color(getF32(d, 0), getF32(d, 1), getF32(d, 2), getF32(d, 3)));
                    case ws::kUdIdstring:
                        return sol::make_object(lua, core::Idstring(getU64(d)));
                    case ws::kUdSlotMask:
                        return sol::make_object(lua, SlotMask{getU64(d)});
                    default: return sol::lua_nil;
                }
            }
            case LV::Kind::Unit: {
                GameObject* u = nullptr;
                if (v.unitSub == 0) {   // rebound to the unit the apply pass spawned for that record
                    if (s_applyUnitKeys)
                        if (const auto it = s_applyUnitKeys->find(v.unitKey); it != s_applyUnitKeys->end()) u = it->second;
                } else if (v.unitSub == 1) {
                    u = core::manager::UnitNetworkManager::instance().bySlotId(static_cast<int32_t>(v.unitWorldId));
                } else {
                    u = nearestUnitByName(v.unitKey, v.unitPos[0], v.unitPos[1], v.unitPos[2]);
                }
                if (!u || !GameObject::isLive(u)) return sol::lua_nil;
                auto shared = u->weak_from_this().lock();
                return shared ? sol::make_object(lua, shared) : sol::object(sol::lua_nil);
            }
            default: return sol::lua_nil;
        }
    }

    // Host drop-in (x64): call the global Lua `save(data)` with a fresh table; that table
    // is what the blob carries after the units. nullopt = no usable save hook (blob writes nil).
    static std::optional<network::rpc::worldsync::LuaValue> hostSaveTable(sol::state_view lua) {
        sol::object fn = lua["save"];
        if (!fn.valid() || fn.get_type() != sol::type::function) return std::nullopt;
        sol::table data = lua.create_table();
        sol::protected_function pf(fn);
        auto res = pf(data);
        if (!res.valid()) {
            sol::error e = res;
            std::printf("[worldsync] save() error: %s\n", e.what());
            return std::nullopt;
        }
        return solToLuaValue(data);
    }

    // Host: announce a freshly networked unit to all peers so they spawn + register it under the
    // same wire id before any RPC that references it arrives (queued on the same ordered channel).
    static void broadcastUnitSpawn(GameObject* u, uint16_t wireId) {
        const auto pos = u->getPosition();
        const auto rot = u->getRotation();
        auto payload = network::rpc::RpcConnection::buildSpawnUnit(
            u->getName().raw_hash(),   // Idstring(uint64) stores its argument as the raw hash
            fbits(pos.x), fbits(pos.y), fbits(pos.z),
            fbits(rot.x), fbits(rot.y), fbits(rot.z), fbits(rot.w),
            wireId);
        network::rpc::RpcManager::instance().broadcastSubpacket(payload);
    }

    // Lua value -> wire value. Whole numbers go as int, fractional as float. Vector3/Rotation
    // userdata carry their real components so the schema codec can quantize vector3/rotation
    // params exactly. (GameObject refs need a network-unit-id registry — see RpcCodec follow-up — so
    // they still go as nil/0 rather than the per-instance GameObject::id, which is the wrong id space.)
    static network::rpc::RpcValue luaToRpc(const sol::object& o) {
        switch (o.get_type()) {
            case sol::type::table: {
                const sol::table table = o.as<sol::table>();
                const sol::optional<uint32_t> bodyId = table["_body_id"];
                GameObject* unit = bodyId ? GameObject::byBody(*bodyId) : nullptr;
                if (!unit || !GameObject::isLive(unit)) return {};
                auto value = luaToRpc(sol::make_object(sol::state_view(o.lua_state()), unit->weak_from_this().lock()));
                if (value.type() != network::rpc::RpcType::UnitRef) return {};
                auto ref = value.asUnitRef();
                for (size_t i = 0; i < unit->physicsBodies().size(); ++i)
                    if (unit->physicsBodies()[i].bodyId == *bodyId) {
                        ref.body = true; ref.bodyIndex = static_cast<int32_t>(i);
                        return network::rpc::RpcValue(ref);
                    }
                return {};
            }
            case sol::type::boolean: return network::rpc::RpcValue(o.as<bool>());
            case sol::type::string:  return network::rpc::RpcValue(o.as<std::string>());
            case sol::type::number: {
                double d = o.as<double>();
                if (std::floor(d) == d && std::abs(d) < 2147483647.0)
                    return network::rpc::RpcValue(static_cast<int32_t>(d));
                return network::rpc::RpcValue(static_cast<float>(d));
            }
            case sol::type::userdata: {
                if (o.is<core::math::Vector3>())    return network::rpc::RpcValue(o.as<core::math::Vector3>());
                if (o.is<core::math::Quaternion>()) return network::rpc::RpcValue(o.as<core::math::Quaternion>());
                if (o.is<GameObject>()) {
                    GameObject* u = o.as<GameObject*>();
                    auto& reg = core::manager::UnitNetworkManager::instance();
                    uint16_t id = reg.wireIdOf(u);
                    // Host authoritatively assigns a wire id the first time a unit hits the wire,
                    // and broadcasts a SpawnUnit so peers create+register it before the RPC lands.
                    if (id == reg.kInvalidUnitId && NetworkState::instance().isServer()) {
                        id = reg.hostRegister(u);
                        if (id != reg.kInvalidUnitId) broadcastUnitSpawn(u, id);
                    }
                    // tag0 network id, else tag1 slot id, else tag2 pending client spawn, else tag0 -1.
                    return network::rpc::RpcValue(network::rpc::encodeUnitRef(reg, u));
                }
                return network::rpc::RpcValue();
            }
            default: return network::rpc::RpcValue();
        }
    }

    // Wire value -> Lua value (UInt64 ids surface as strings, matching Steam id usage).
    static sol::object rpcToLua(sol::state_view lua, const network::rpc::RpcValue& v, uint64_t sender = 0) {
        using network::rpc::RpcType;
        switch (v.type()) {
            case RpcType::Bool:   return sol::make_object(lua, v.asBool());
            case RpcType::Int:    return sol::make_object(lua, v.asInt());
            case RpcType::Float:  return sol::make_object(lua, v.asFloat());
            case RpcType::String: return sol::make_object(lua, v.asString());
            case RpcType::UInt64: return sol::make_object(lua, std::to_string(v.asUInt64()));
            case RpcType::Vec3:   return sol::make_object(lua, v.asVec3());
            case RpcType::Quat:   return sol::make_object(lua, v.asQuat());
            case RpcType::UnitRef: {
                const auto ref = v.asUnitRef();
                auto& registry = core::manager::UnitNetworkManager::instance();
                if (ref.id < 0) return sol::lua_nil;
                GameObject* u = nullptr;
                if (ref.tag == 0 && ref.id <= registry.maxWireId())
                    u = registry.byWireId(static_cast<uint16_t>(ref.id));
                else if (ref.tag == 1) u = registry.bySlotId(ref.id);
                // tag2 (x64): per-sender client-assigned id looked up by (peer, id).
                else if (ref.tag == 2) u = registry.byPeerRef(sender, ref.id);
                if (!u || !GameObject::isLive(u)) return sol::lua_nil;
                sol::object object = sol::make_object(lua, u->weak_from_this().lock());
                if (!ref.body) return object;
                if (ref.bodyIndex < 0 || static_cast<size_t>(ref.bodyIndex) >= u->physicsBodies().size()) return sol::lua_nil;
                const sol::userdata user = object.as<sol::userdata>();
                sol::protected_function body = user["body"];
                if (!body.valid()) return sol::lua_nil;
                auto result = body(object, ref.bodyIndex);
                return result.valid() ? result.get<sol::object>() : sol::lua_nil;
            }
            default:              return sol::lua_nil;
        }
    }

    // The .unit's <network> record (sync mode / remote_unit), read lazily like unit_data():network_sync().
    static const diesel::DieselUnitRegistry::UnitDataRecord* unitNetworkRecord(const core::Idstring& name) {
        auto* pm = core::manager::PackageManager::instance();
        if (!pm) return nullptr;
        auto* registry = diesel::DieselUnitRegistry::instance();
        const uint64_t raw = name.raw_hash();
        const auto* rec = registry->unitData(raw);
        if (!rec || rec->networkSync.empty()) {
            if (const auto file = pm->read(raw, core::math::Hash64::hashString("unit", 0))) {
                const auto spec = parseUnitNetworkFromUnitFile(*file);
                registry->setUnitNetworkSync(core::Idstring(raw), unitNetworkSyncMode(spec),
                                             spec ? spec->remoteUnit : std::string{});
                rec = registry->unitData(raw);
            }
        }
        return rec;
    }

    // Spawn through the Lua World:spawn_unit binding (it instantiates the extensions) with the
    // network-aware path bypassed: native host-side spawns that are announced explicitly use the raw
    // local spawn, not the network-aware path.
    static GameObject* spawnLocalViaLua(sol::state_view lua, const core::Idstring& name, const core::math::Vector3& p,
                                  const core::math::Quaternion& q, sol::object* keep = nullptr) {
        sol::object world = lua["World"];
        if (world.get_type() != sol::type::userdata) return nullptr;
        sol::protected_function fn = world.as<sol::userdata>()["spawn_unit"];
        if (!fn.valid()) return nullptr;
        auto& mgr = core::manager::UnitNetworkManager::instance();
        mgr.beginRawSpawn();
        struct EndRaw { core::manager::UnitNetworkManager& m; ~EndRaw() { m.endRawSpawn(); } } endRaw{mgr};
        auto res = fn(world, name, p, q);
        if (!res.valid()) return nullptr;
        sol::object spawned = res.get<sol::object>();
        if (keep) *keep = spawned;
        return spawned.is<GameObject>() ? spawned.as<GameObject*>() : nullptr;
    }

    GameObject* spawnUnitNetworked(const core::Idstring& name, const core::math::Vector3& pos,
                             const core::math::Quaternion& rot, const std::function<GameObject*()>& plain) {
        auto& mgr = core::manager::UnitNetworkManager::instance();
        auto& ns = NetworkState::instance();
        network::rpc::NetSpawnRequest req;
        if (!mgr.rawSpawnActive()) {
            if (ns.isServer()) req.role = network::rpc::NetSpawnRole::Server;
            else if (ns.isClient()) req.role = network::rpc::NetSpawnRole::Client;
        }
        if (req.role == network::rpc::NetSpawnRole::None) return plain();
        if (const auto* rec = unitNetworkRecord(name)) req.networkSync = rec->networkSync;
        req.nameHash = name.raw_hash();
        req.pos[0] = pos.x; req.pos[1] = pos.y; req.pos[2] = pos.z;
        req.rot[0] = rot.x; req.rot[1] = rot.y; req.rot[2] = rot.z; req.rot[3] = rot.w;
        req.server = network::rpc::RpcManager::instance().serverAddress();
        network::rpc::NetSpawnHooks hooks;
        hooks.spawnLocal = plain;
        hooks.broadcast = [](std::vector<uint8_t> payload) {
            network::rpc::RpcManager::instance().broadcastSubpacket(payload);
        };
        hooks.send = [](uint64_t to, std::vector<uint8_t> payload) {
            network::rpc::RpcManager::instance().sendSubpacket(to, std::move(payload));
        };
        return network::rpc::networkAwareSpawn(req, mgr, hooks);
    }

    void clearNetworkReceivers() {
        auto &rpc = network::rpc::RpcManager::instance();
        rpc.clearReceivers();
        // The packet and world-chunk handlers capture a raw lua_State* (see registerNetwork).
        // The next state's registerNetwork() re-installs fresh ones; until then a queued packet
        // must not reach the old state.
        rpc.clearScriptHandlers();
    }

    void registerNetwork(sol::state_view& lua) {
        applyWireProfile();
        auto rpcType = lua.new_usertype<RpcConnection>(
            "RpcConnection",
            sol::no_constructor,
            "ip_at_index", [](RpcConnection &c, int i) -> std::string {
                if (!c.multi) return c.idStr();
                return i >= 0 && static_cast<size_t>(i) < c.targets.size() ? RpcConnection::idStrOf(c.targets[static_cast<size_t>(i)]) : std::string();
            },
            "ip_address", [](RpcConnection &c) -> std::string { return c.idStr(); },
            "protocol_at_index", [](RpcConnection &c, int i) -> std::string {
                const uint64_t id = c.multi && i >= 0 && static_cast<size_t>(i) < c.targets.size() ? c.targets[static_cast<size_t>(i)] : c.remoteId;
                return network::rpc::IPv4Endpoint::isToken(id) ? "TCP_IP" : "STEAM";
            },
            "name_at_index", [](RpcConnection &c, int i) -> std::string {
                uint64_t id = c.remoteId;
                if (c.multi) {
                    if (i < 0 || static_cast<size_t>(i) >= c.targets.size()) return {};
                    id = c.targets[static_cast<size_t>(i)];
                }
                if (id == 0) return {};
                if (network::rpc::IPv4Endpoint::isToken(id)) return RpcConnection::idStrOf(id);
#ifdef PETROL_ENABLE_STEAM
                if (auto* s = network::Steam::instance(); s && s->isInitialized() && SteamFriends()) {
                    const char* name = SteamFriends()->GetFriendPersonaName(CSteamID(static_cast<uint64_t>(id)));
                    if (name && *name) return name;
                }
#endif
                return RpcConnection::idStrOf(id);
            },
            // Same RTT as qos(rpc).ping (reliable send -> Acknowledge), whole milliseconds.
            "ping_at_index", [](RpcConnection &c, int i) -> int {
                const uint64_t id = c.multi ? (i >= 0 && static_cast<size_t>(i) < c.targets.size() ? c.targets[static_cast<size_t>(i)] : 0) : c.remoteId;
                return static_cast<int>(std::lround(network::rpc::RpcManager::instance().pingMs(id)));
            },
            "num_peers", [](RpcConnection &c) -> int { return c.multi ? static_cast<int>(c.targets.size()) : 1; },
            // Single-peer handle: index 0 is the remote itself. Returning nil here while
            // num_peers reports 1 made `conn:peer_at_index(0):method` deref nil and hard-error.
            "peer_at_index", [](RpcConnection &c, sol::this_state ts, int i) -> sol::object {
                if (!c.multi) return sol::make_object(sol::state_view(ts), c);
                if (i < 0 || static_cast<size_t>(i) >= c.targets.size()) return sol::lua_nil;
                RpcConnection single; single.remoteId = c.targets[static_cast<size_t>(i)];
                return sol::make_object(sol::state_view(ts), single);
            },
            "is_client", [](RpcConnection &c) -> bool {
                const auto addrs = rpcConnectionAddresses(c);
                if (addrs.empty()) return true;
                if (!NetworkState::instance().isServer()) return false;
                auto& rpc = network::rpc::RpcManager::instance();
                for (const uint64_t id : addrs)
                    if (!rpc.isClient(id)) return false;
                return true;
            },
            "add", [](RpcConnection &c, sol::variadic_args va) {
                auto targets = rpcConnectionAddresses(c);
                for (auto a : va) {
                    if (!a.is<RpcConnection>()) continue;
                    for (const uint64_t id : rpcConnectionAddresses(a.as<RpcConnection>())) {
                        if (id == 0) continue;
                        if (std::find(targets.begin(), targets.end(), id) == targets.end())
                            targets.push_back(id);
                    }
                }
                setRpcConnectionTargets(c, std::move(targets));
            },
            "remove", [](RpcConnection &c, sol::variadic_args va) {
                auto targets = rpcConnectionAddresses(c);
                for (auto a : va) {
                    if (!a.is<RpcConnection>()) continue;
                    for (const uint64_t id : rpcConnectionAddresses(a.as<RpcConnection>())) {
                        if (const auto it = std::find(targets.begin(), targets.end(), id); it != targets.end())
                            targets.erase(it);
                    }
                }
                setRpcConnectionTargets(c, std::move(targets));
            },
            "to_string", [](RpcConnection &c) -> std::string { return c.idStr(); }
        );
        // Unknown keys are treated as RPC names: return a closure that, when called as
        // rpc:name(args) (Lua passes the connection as the first arg), encodes and sends to
        // the remote peer. Mirrors the engine's __index-generated send stubs.
        rpcType[sol::meta_function::index] =
            [](RpcConnection &c, sol::object key, sol::this_state ts) -> sol::object {
                sol::state_view view(ts);
                if (key.get_type() != sol::type::string) return sol::lua_nil;
                std::string name = key.as<std::string>();
                uint64_t remote = c.remoteId;
                const bool lan = c.lanBroadcast;
                const uint16_t lanPort = c.broadcastPort;
                const bool multi = c.multi;
                const std::vector<uint64_t> targets = c.targets;
                return sol::make_object(view, [name, remote, lan, lanPort, multi, targets](sol::variadic_args va) {
                    network::rpc::RpcArgs args;
                    bool first = true;
                    for (auto a : va) {
                        if (first) { first = false; continue; } // skip the self (rpc) argument
                        args.push_back(luaToRpc(a.get<sol::object>()));
                    }
                    if (lan) network::rpc::RpcManager::instance().broadcastLan(name, args, lanPort);
                    else if (multi) network::rpc::RpcManager::instance().sendToTargets(targets, name, args);
                    else     network::rpc::RpcManager::instance().send(remote, name, args);
                });
            };

        sol::table net = lua.create_named_table("Network");
        auto &ns = NetworkState::instance();

        // Non-RPC ordered sub-packets: spawn/despawn networked units and keep the wire-id
        // registry in sync. Runs on the main loop (RpcManager::update), so Scene access is safe.
        network::rpc::RpcManager::instance().setPacketHandler(
            [L = lua.lua_state()](network::rpc::RpcConnection::SubType type, const uint8_t* data,
                                  size_t size, uint64_t senderId) {
                using ST = network::rpc::RpcConnection::SubType;
                // Host side: a client confirmed it received our whole world snapshot. The
                // SaveGameReceivedPacket handler fires net_save_received with the
                // sender's address only; HostNetworkSession:on_peer_save_received then marks the peer
                // synched — without this the joiner stays at "joining 100%" on the host.
                if (type == ST::SaveGameReceived) {
                    triggerNetSaveReceived(L, -1, 0, std::to_string(senderId));
                    return;
                }
                auto* world = core::Scene::instance();
                if (!world || !data) return;
                auto& reg = core::manager::UnitNetworkManager::instance();
                if (type == ST::ClientSpawnUnit) {
                    // Host: a client spawned a network_sync "client" unit.
                    auto& rm = network::rpc::RpcManager::instance();
                    network::rpc::ClientSpawnRequest req;
                    req.isServer = NetworkState::instance().isServer();
                    req.senderIsClient = rm.isClient(senderId);
                    req.sender = senderId;
                    req.peers = rm.connectionIds();
                    req.data = data; req.size = size;
                    network::rpc::ClientSpawnHooks hooks;
                    hooks.spawnLocal = [L](uint64_t hash, const float* p, const float* q) -> GameObject* {
                        core::Idstring name(hash);
                        // The host keeps the remote_unit (husk) variant when the unit declares one.
                        if (const auto* rec = unitNetworkRecord(name); rec && !rec->remoteUnit.empty())
                            name = core::Idstring(rec->remoteUnit);
                        return spawnLocalViaLua(sol::state_view(L), name, core::math::Vector3(p[0], p[1], p[2]),
                                                core::math::Quaternion(q[0], q[1], q[2], q[3]));
                    };
                    hooks.send = [](uint64_t to, std::vector<uint8_t> payload) {
                        network::rpc::RpcManager::instance().sendSubpacket(to, std::move(payload));
                    };
                    hooks.destroyLocal = [](GameObject* u) {
                        if (auto* w = core::Scene::instance()) { destroyUnitExtensions(u); w->deleteUnit(u); }
                    };
                    network::rpc::handleClientSpawnUnit(req, reg, hooks);
                } else if (type == ST::AssignClientUnitId) {
                    // Client: the host assigned the network id of one of our pending spawns.
                    network::rpc::handleAssignClientUnit(reg, NetworkState::instance().isClient(),
                        network::rpc::RpcManager::instance().serverAddress(), senderId, data, size);
                } else if (type == ST::SpawnUnit || type == ST::SpawnUnitOnClient) {
                    if (size < 38) return; // [u64 hash][3×f32 pos][4×f32 rot][u16 id]
                    uint64_t nameHash; std::memcpy(&nameHash, data, 8);
                    float p[3], q4[4];
                    std::memcpy(p, data + 8, 12);
                    std::memcpy(q4, data + 20, 16);
                    const uint16_t wireId = static_cast<uint16_t>(data[36] | (data[37] << 8));
                    GameObject* u = world->spawnUnit(core::Idstring(nameHash),
                                               core::math::Vector3(p[0], p[1], p[2]),
                                               core::math::Quaternion(q4[0], q4[1], q4[2], q4[3]));
                    if (u) reg.clientRegister(u, wireId);
                } else if (type == ST::UnspawnUnit || type == ST::UnspawnUnitFreeAssets) {
                    if (size < 2) return;
                    const uint16_t wireId = static_cast<uint16_t>(data[0] | (data[1] << 8));
                    // Same teardown as World:delete_unit — a despawn RPC kills the unit just as
                    // dead as a script call does, and skipping pre_destroy here would leave the
                    // client's managers holding a unit that no longer exists.
                    if (GameObject* u = reg.byWireId(wireId)) {
                        reg.unregister(u);
                        destroyUnitExtensions(u);
                        world->deleteUnit(u);
                    }
                }
            });

        // Bit-packed GameObject/UnitPosition/Body packets: move the referenced unit. hasRot=false for
        // position-only packets (keep current rotation).
        network::rpc::RpcManager::instance().setTransformHandler(
            [](uint16_t unitId, float px, float py, float pz,
               bool hasRot, float qx, float qy, float qz, float qw, uint64_t) {
                GameObject* u = core::manager::UnitNetworkManager::instance().byWireId(unitId);
                if (!u) return;
                u->setPosition(core::math::Vector3(px, py, pz));
                if (hasRot) u->setRotation(core::math::Quaternion(qx, qy, qz, qw));
            });
        network::rpc::RpcManager::instance().setBodyHandler(
            [](const network::rpc::RpcConnection::BodyState& body, uint64_t) {
                GameObject* u = core::manager::UnitNetworkManager::instance().byWireId(body.unitId);
                if (!u || body.bodyIndex < 0 || static_cast<size_t>(body.bodyIndex) >= u->physicsBodies().size()) return;
                const auto id = u->physicsBodies()[body.bodyIndex].bodyId;
                if (id == physics::INVALID_BODY) return;
                auto& phys = physics::PhysicsWorld::instance();
                phys.setBodyTransform(id, body.position * .01f, body.rotation);
                phys.setBodyVelocity(id, body.linearVelocity * .01f, body.angularVelocity);
            });

        // Bridge each unit's mission_element_data through the tail format of its snapshot profile.
        const core::TailSerializer serializeTail = [](GameObject& u) -> std::vector<uint8_t> {
            auto& med = missionElementData();
            auto it = med.find(&u);
            if (it == med.end() || it->second.empty()) return {};
            auto sd = scripting::solToScriptData(it->second);
            const auto width = activeWorldSyncProfile().v3Layout
                ? core::package::ScriptDataWidth::Bits64 : core::package::ScriptDataWidth::Bits32;
            return core::package::serializeScriptData(sd, width);
        };
        const core::TailValueSerializer serializeTailValue = [](GameObject& u) -> std::optional<network::rpc::worldsync::LuaValue> {
            auto& med = missionElementData();
            auto it = med.find(&u);
            if (it == med.end() || it->second.empty()) return std::nullopt;
            return solToLuaValue(it->second);
        };

        // Late-join world sync receive path: reassemble SaveGameSegment (0x12) chunks per peer
        // into the framed blob, decompress + decode it, and apply it to the live Scene. One
        // BlobReassembler per sender id keeps concurrent/late peers' transfers independent.
        {
            network::rpc::RpcManager::instance().setWorldChunkHandler(
                // The VM cleanup registry clears this handler before destroying the captured state.
                [L = lua.lua_state()](const uint8_t* data, size_t size, uint64_t senderId) {
                    auto chunk = network::rpc::worldsync::parseWorldChunk(data, size);
                    if (!chunk) return;
                    network::rpc::worldsync::SnapshotReceiver::Context ctx;
                    ctx.isClient = NetworkState::instance().isClient();
                    ctx.server = network::rpc::RpcManager::instance().serverAddress();
                    network::rpc::worldsync::SnapshotReceiver::Hooks hooks;
                    // Decode + apply + load(). Any failure is only logged: the receiver sends
                    // net_save_loaded and the SaveGameReceived ACK regardless (native),
                    // otherwise the vanilla host waits at "joining 100%" forever.
                    hooks.apply = [L](const std::vector<uint8_t>& framed) -> bool {
                        auto blob = network::rpc::worldsync::unframeBlob(framed);
                        if (!blob) { std::printf("[worldsync] unframe failed\n"); return false; }
                        const auto& prof = activeWorldSyncProfile();
                        auto units = network::rpc::worldsync::deserializeBlob(*blob, prof, core::package::scriptDataByteSize);
                        if (!units) { std::printf("[worldsync] deserialize failed (%zu bytes)\n", blob->size()); return false; }
                        auto* world = core::Scene::instance();
                        if (!world) return false;
                        // Native: the apply-in-progress counter (mgr+144) covers purge, spawn,
                        // post-init AND the final pcall(load, data).
                        auto& registry = core::manager::UnitNetworkManager::instance();
                        registry.beginApply();
                        struct EndApply { core::manager::UnitNetworkManager& r; ~EndApply() { r.endApply(); } } endApply{registry};
                        // Record unit id -> spawned unit, so subtag-0 GameObject handles inside the Lua tables
                        // (per-unit tails during the post-init pass, the global table below) rebind to the
                        // spawned units; the table is converted after the spawn pass.
                        std::unordered_map<uint64_t, GameObject*> keyMap;
                        ScopedPtr<const std::unordered_map<uint64_t, GameObject*>> keyScope(s_applyUnitKeys, &keyMap);
                        const core::TailApplier applyTail = [L](GameObject& u, std::span<const uint8_t> bytes) {
                            if (auto v = core::package::parseScriptData(bytes))
                                missionElementData()[&u] = scripting::scriptDataToSol(*v, sol::state_view(L));
                        };
                        const core::TailValueApplier applyTailValue =
                            [L](GameObject& u, const network::rpc::worldsync::LuaValue& value) {
                                sol::object o = luaValueToSol(sol::state_view(L), value);
                                if (o.get_type() == sol::type::table) missionElementData()[&u] = o.as<sol::table>();
                            };
                        if (!core::applySnapshot(*world, units->units, prof, keyMap, applyTail, applyTailValue))
                            return false;
                        // Fire the global Lua "load" hook with the blob's table (load(data), 3.0 and 2.x:
                        // x86 carries the same trailing table). Mirrors
                        // ScriptEngine::callCallback's minimal behavior against the captured state.
                        sol::state_view lua(L);
                        sol::object fn = lua["load"];
                        if (fn.valid() && fn.get_type() == sol::type::function) {
                            sol::protected_function pf(fn);
                            auto res = units->lua_table
                                ? pf(luaValueToSol(lua, *units->lua_table))
                                : pf();
                            if (!res.valid()) {
                                sol::error e = res;
                                std::printf("[worldsync] load() error: %s\n", e.what());
                                return false;
                            }
                        }
                        return true;
                    };
                    hooks.loaded = [L, senderId] { triggerNetSaveLoaded(L, senderId); };
                    hooks.sendAck = [senderId] {
                        network::rpc::RpcManager::instance().sendSubpacket(
                            senderId, network::rpc::RpcConnection::buildSaveGameReceived());
                    };
                    // Per-chunk progress: {index = chunk_idx + 1, total = ceil(total_size / 1070)}.
                    hooks.progress = [L](int index, int total) { triggerNetSaveReceived(L, index, total, std::string()); };
                    s_snapshotReceiver.onChunk(*chunk, senderId, ctx, hooks);
                });
        }

        net["set_multiplayer"] = [&ns](bool v) { ns.setMultiplayer(v); };
        net["multiplayer"] = [&ns]() -> bool { return ns.multiplayer(); };

        net["set_server"] = [&ns](sol::variadic_args) {
            ns.setRole(NetworkRole::Server);
            network::rpc::RpcManager::instance().clearPeerLists(); // clears client + co-client lists
            network::rpc::RpcManager::instance().setAccepting(true); // admit joining clients
        };
        // Network:set_client(server_rpc[, bool]): stores the server address (Network+296);
        // world-sync chunks are accepted only from it.
        net["set_client"] = [&ns](sol::variadic_args va) {
            ns.setRole(NetworkRole::Client);
            auto& rpc = network::rpc::RpcManager::instance();
            rpc.setAccepting(true);
            for (auto a : va)
                if (a.is<RpcConnection>()) { rpc.setServerAddress(a.as<RpcConnection>().remoteId); break; }
        };
        // role 0 + forget the server address. Connections stay alive (prepare_to_close
        // still drains queued RPCs) and the Steam lobby is never touched - leaving it is the lobby
        // API's job, which Lua calls separately.
        net["set_disconnected"] = [&ns](sol::variadic_args) {
            std::printf("[net] set_disconnected\n");
            ns.setRole(NetworkRole::Disconnected);
            network::rpc::RpcManager::instance().setDisconnected();
        };

        net["is_server"] = [&ns]() -> bool { return ns.isServer(); };
        net["is_client"] = [&ns]() -> bool { return ns.isClient(); };
        net["is_disconnected"] = [&ns]() -> bool { return ns.isDisconnected(); };

        // Network:self(protocol) — the local peer's own connection (its SteamID), used by
        // sessions to compare ip_at_index(0) against peers to detect the local peer.
        net["self"] = [](sol::this_state ts, sol::variadic_args va) -> sol::object {
            RpcConnection conn;
            bool tcpIp = false; // "TCP_IP" -> the loopback caller 127.0.0.1:<bound port>
            for (auto a : va)
                if (a.get_type() == sol::type::string && a.as<std::string>() == "TCP_IP") tcpIp = true;
            if (tcpIp) conn.remoteId = network::rpc::RpcManager::instance().loopbackAddress();
            else {
                conn.remoteId = network::rpc::RpcManager::instance().loopbackAddress();
#ifdef PETROL_ENABLE_STEAM
                if (auto* s = network::Steam::instance(); s && s->isInitialized())
                    conn.remoteId = s->userId().ConvertToUint64();
#endif
            }
            return sol::make_object(ts, conn);
        };

        // Local address used where native returns the loopback caller (127.0.0.1:port): the SteamID when
        // Steam is up (what Network:self() reports and peers compare against), else the loopback token.
        const auto localAddress = []() -> uint64_t {
#ifdef PETROL_ENABLE_STEAM
            if (auto* s = network::Steam::instance(); s && s->isInitialized()) return s->userId().ConvertToUint64();
#endif
            return network::rpc::RpcManager::instance().loopbackAddress();
        };
        // Build an RPCCaller over an address list. Exactly one address -> a plain handle (also usable
        // as an rpc argument); otherwise a multi-address caller (num_peers/ip_at_index + fan-out sends).
        const auto makeCaller = [](sol::this_state ts, std::vector<uint64_t> targets) -> sol::object {
            RpcConnection c;
            c.remoteId = targets.empty() ? 0 : targets.front();
            if (targets.size() != 1) { c.multi = true; c.targets = std::move(targets); }
            return sol::make_object(sol::state_view(ts), c);
        };
        // First address of an rpc argument (native add/remove_client use the first address only).
        const auto firstRpcAddress = [](sol::variadic_args va) -> std::optional<uint64_t> {
            for (auto a : va)
                if (a.is<RpcConnection>()) {
                    const auto addrs = a.as<RpcConnection>().addresses();
                    if (!addrs.empty()) return addrs.front();
                    return std::nullopt;
                }
            return std::nullopt;
        };
        // Every address of the rpc argument, removed from the caller.
        const auto rpcAddresses = [](sol::variadic_args va) -> std::vector<uint64_t> {
            for (auto a : va) if (a.is<RpcConnection>()) return a.as<RpcConnection>().addresses();
            return {};
        };

        // disconnected -> empty caller, server -> self, client -> the stored server address.
        net["server"] = [localAddress, makeCaller](sol::this_state ts, sol::variadic_args) -> sol::object {
            return makeCaller(ts, network::rpc::RpcManager::instance().serverTargets(localAddress()));
        };
        // an RPCCaller over the CLIENT list only (co-clients excluded; empty off the server).
        net["clients"] = [makeCaller](sol::this_state ts, sol::variadic_args) -> sol::object {
            return makeCaller(ts, network::rpc::RpcManager::instance().clientsTargets());
        };
        // client -> empty, server -> every client + self, disconnected -> self.
        net["all"] = [localAddress, makeCaller](sol::this_state ts, sol::variadic_args) -> sol::object {
            return makeCaller(ts, network::rpc::RpcManager::instance().allTargets(localAddress()));
        };
        // clients()/all() minus every address of the rpc argument.
        net["clients_except"] = [makeCaller, rpcAddresses](sol::this_state ts, sol::variadic_args va) -> sol::object {
            auto targets = network::rpc::RpcManager::instance().clientsTargets();
            for (const uint64_t a : rpcAddresses(va)) targets = network::rpc::RpcManager::withoutAddress(std::move(targets), a);
            return makeCaller(ts, std::move(targets));
        };
        net["all_except"] = [localAddress, makeCaller, rpcAddresses](sol::this_state ts, sol::variadic_args va) -> sol::object {
            auto targets = network::rpc::RpcManager::instance().allTargets(localAddress());
            for (const uint64_t a : rpcAddresses(va)) targets = network::rpc::RpcManager::withoutAddress(std::move(targets), a);
            return makeCaller(ts, std::move(targets));
        };
        net["clients_within_distance"] = [makeCaller](sol::this_state ts, sol::variadic_args va) -> sol::object {
            core::math::Vector3 pos;
            float distance = 0.0f;
            bool hasPos = false, hasDistance = false;
            for (auto a : va) {
                if (!hasPos && a.is<core::math::Vector3>()) {
                    pos = a.as<core::math::Vector3>();
                    hasPos = true;
                } else if (!hasDistance && a.get_type() == sol::type::number) {
                    distance = static_cast<float>(a.as<double>());
                    hasDistance = true;
                }
            }
            if (!hasPos || !hasDistance) return makeCaller(ts, {});
            return makeCaller(ts, network::rpc::RpcManager::instance().clientsWithinDistance(
                pos.x, pos.y, pos.z, distance));
        };

        net["set_server_is_playing"] = [&ns](bool v) { ns.setPlaying(v); };
        net["playing"] = [&ns]() -> bool { return ns.playing(); };

        // client and co-client lists (first address of the rpc).
        net["add_client"] = [firstRpcAddress](sol::variadic_args va) {
            if (const auto a = firstRpcAddress(va)) network::rpc::RpcManager::instance().addClient(*a);
        };
        net["add_co_client"] = [firstRpcAddress](sol::variadic_args va) {
            if (const auto a = firstRpcAddress(va)) network::rpc::RpcManager::instance().addCoClient(*a);
        };
        net["add_fake_clients"] = [](sol::variadic_args) {};
        net["remove_client"] = [firstRpcAddress](sol::variadic_args va) {
            if (const auto a = firstRpcAddress(va)) network::rpc::RpcManager::instance().removeClient(*a);
        };
        net["remove_co_client"] = [firstRpcAddress](sol::variadic_args va) {
            if (const auto a = firstRpcAddress(va)) network::rpc::RpcManager::instance().removeCoClient(*a);
        };

        // Network:bind(port, handler) - port -1 means "already bound, keep". Otherwise opens the
        // IPv4 datagram socket on INADDR_ANY:port with SO_BROADCAST (LAN discovery); a failed rebind keeps
        // the previous socket. Exclusive bind (native sets SO_REUSEADDR).
        net["bind"] = [](sol::object /*self*/, sol::object portObj, sol::variadic_args) {
            if (portObj.get_type() != sol::type::number) return;
            const double port = portObj.as<double>();
            if (port < 0 || port > 65535) return;
            network::rpc::UdpP2PTransport::BindOptions options;
            options.broadcast = true;
            auto& rpc = network::rpc::RpcManager::instance();
            if (!rpc.bindIp(static_cast<uint16_t>(port), options))
                std::printf("[net] bind(%d) failed (os error %d)\n", static_cast<int>(port), rpc.ipTransport()->nativeError());
        };
        // full teardown (UDP socket, every connection, server address). The Steam lobby is
        // not touched. GameObject wire ids / a half-received snapshot belong to the session being closed.
        net["unbind"] = [](sol::variadic_args) {
            std::printf("[net] unbind\n");
            network::rpc::RpcManager::instance().unbind();
            core::manager::UnitNetworkManager::instance().clear();
            s_snapshotReceiver.clear();
#ifdef PETROL_ENABLE_STEAM
            if (auto* s = network::Steam::instance()) s->endAllAuthSessions();
#endif
        };

        // Network:handshake(addr, port, protocol) — for "STEAM" the addr is a SteamID64. 2.x Lua
        // passes it as a string (host_id:tostring()); 3.0 Lua passes the host-id object from
        // get_server_details itself, so an object is resolved through its tostring()/ip_at_index.
        // Opens an RPC connection to that peer and returns the connection handle.
        // Called with ':' so the Network table arrives as the first (ignored) argument.
        net["handshake"] = [](sol::this_state ts, sol::object /*self*/, sol::object addrObj,
                              sol::object portObj, sol::object protocolObj) -> sol::object {
            sol::state_view view(ts);
            std::string addr;
            if (addrObj.get_type() == sol::type::string) {
                addr = addrObj.as<std::string>();
            } else if (addrObj.is<RpcConnection>()) {
                addr = addrObj.as<RpcConnection>().idStr();
            } else {
                const auto viaMethods = [&](auto indexable) {
                    for (const char* method : {"tostring", "ip_at_index"}) {
                        sol::object fn = indexable[method];
                        if (fn.get_type() != sol::type::function) continue;
                        sol::protected_function_result r = fn.as<sol::protected_function>()(addrObj, 0);
                        if (r.valid() && r.get_type() == sol::type::string) { addr = r.get<std::string>(); return; }
                    }
                };
                if (addrObj.get_type() == sol::type::table)         viaMethods(addrObj.as<sol::table>());
                else if (addrObj.get_type() == sol::type::userdata) viaMethods(addrObj.as<sol::userdata>());
            }
            // "TCP_IP" path: literal TCP_IP protocol / address prefix, host[:port] split at the
            // first colon, explicit numeric Lua port overrides the parsed one. A host that cannot be
            // resolved yields the zero address (native): the handle exists but never sends.
            const bool ipProtocol = protocolObj.get_type() == sol::type::string && protocolObj.as<std::string>() == "TCP_IP";
            if (ipProtocol || addr.rfind("TCP_IP:", 0) == 0 || (addrObj.is<RpcConnection>() && addrObj.as<RpcConnection>().isIp())) {
                std::optional<int> portOverride;
                if (portObj.get_type() == sol::type::number) portOverride = static_cast<int>(portObj.as<double>());
                else if (portObj.get_type() == sol::type::string) { // Lua splits "ip:port" into strings
                    const std::string p = portObj.as<std::string>();
                    if (!p.empty() && p.size() <= 5 && p.find_first_not_of("0123456789") == std::string::npos)
                        portOverride = std::stoi(p);
                }
                const auto endpoint = network::rpc::IPv4Endpoint::resolve(addr, portOverride);
                const uint64_t token = endpoint.value_or(network::rpc::IPv4Endpoint{}).token();
                network::rpc::RpcManager::instance().handshake(token);
                std::printf("[rpc] handshake TCP_IP '%s' -> %s\n", addr.c_str(),
                            endpoint ? endpoint->toString().c_str() : "unresolved (zero address)");
                RpcConnection c; c.remoteId = token;
                return sol::make_object(view, c);
            }
            uint64_t remote = 0;
            try { remote = std::stoull(addr); }
            catch (...) {
                std::printf("[rpc] handshake: cannot resolve a SteamID64 from the address (lua type %d, '%s')\n",
                            static_cast<int>(addrObj.get_type()), addr.c_str());
                return sol::lua_nil;
            }
            network::rpc::RpcManager::instance().handshake(remote);
            std::printf("[rpc] handshake -> %llu\n", static_cast<unsigned long long>(remote));
            RpcConnection c; c.remoteId = remote;
            return sol::make_object(view, c);
        };

        // Network:set_receiver(Idstring(category), handler) — register the Lua handler object
        // for a message category; incoming messages call handler:method(args..., sender_rpc).
        net["set_receiver"] = [](sol::object /*self*/, sol::object catObj, sol::object handlerObj) {
            std::string category;
            if (catObj.is<core::Idstring>())                 category = catObj.as<core::Idstring>().s();
            else if (catObj.get_type() == sol::type::string) category = catObj.as<std::string>();
            if (category.empty() || handlerObj.get_type() != sol::type::table) return;

            auto handler = std::make_shared<sol::object>(handlerObj);
            network::rpc::RpcManager::instance().setReceiver(category,
                [handler](const std::string&, const std::string& msgName,
                          const network::rpc::RpcArgs& args, uint64_t senderId) {
                    sol::object h = *handler;
                    sol::state_view view(h.lua_state());
                    sol::protected_function fn = h.as<sol::table>()[msgName];
                    if (!fn.valid()) return;

                    std::vector<sol::object> callArgs;
                    callArgs.reserve(args.size() + 2);
                    callArgs.push_back(h); // self
                    for (const auto &a : args) callArgs.push_back(rpcToLua(view, a, senderId));
                    RpcConnection sender; sender.remoteId = senderId;
                    callArgs.push_back(sol::make_object(view, sender));

                    auto res = fn(sol::as_args(callArgs));
                    if (!res.valid()) {
                        sol::error e = res;
                        std::printf("[rpc] receiver '%s' error: %s\n", msgName.c_str(), e.what());
                    }
                });
        };
        // Network:set_client_send_callback(fn): fn(rpc) before and fn(rpc, true) after every
        // connection flush in RpcManager::update. That is the only path that sends the
        // OVERWRITEABLE_MSGS (set_look_dir, criminal_hurt, suspicion) via NetworkPeer:on_send.
        net["set_client_send_callback"] = [](sol::variadic_args va) {
            sol::object fn;
            for (auto a : va)
                if (a.get_type() == sol::type::function) { fn = a.get<sol::object>(); break; }
            if (!fn.valid() || fn.get_type() != sol::type::function) {
                network::rpc::RpcManager::instance().setSendCallback({});
                return;
            }
            auto cb = std::make_shared<sol::protected_function>(fn);
            network::rpc::RpcManager::instance().setSendCallback([cb](uint64_t remote, bool post) {
                RpcConnection rpc; rpc.remoteId = remote;
                sol::protected_function_result res = post ? (*cb)(rpc, true) : (*cb)(rpc);
                if (!res.valid()) {
                    sol::error e = res;
                    std::printf("[net] send callback error: %s\n", e.what());
                }
            });
        };
        // Network:broadcast(msg_name, args...) — queue an ordered RPC to every connected peer.
        // The first string arg is the message name; preceding non-strings (self table / a
        // connection filter) are skipped, everything after the name is encoded as parameters.
        net["broadcast"] = [](sol::this_state ts, sol::variadic_args va) -> sol::object {
            std::string name;
            network::rpc::RpcArgs args;
            for (auto a : va) {
                sol::object o = a.get<sol::object>();
                if (name.empty()) {
                    // Network:broadcast(port) - LAN form: returns an RPC caller that
                    // sends rpc:name(args) to every broadcast address.
                    if (o.get_type() == sol::type::number) {
                        const double port = o.as<double>();
                        RpcConnection caller;
                        caller.lanBroadcast = true;
                        caller.broadcastPort = (port >= 0 && port <= 65535) ? static_cast<uint16_t>(port) : 0;
                        return sol::make_object(ts, caller);
                    }
                    if (o.get_type() == sol::type::string) name = o.as<std::string>();
                    continue; // skip self/filter until we reach the message name
                }
                args.push_back(luaToRpc(o));
            }
            if (!name.empty()) network::rpc::RpcManager::instance().broadcast(name, args);
            return sol::lua_nil;
        };
        net["send_debug_string"] = [](sol::variadic_args va) {
            const RpcConnection* rpc = nullptr;
            std::string text;
            bool hasText = false;
            for (auto a : va) {
                if (!rpc && a.is<RpcConnection>()) rpc = &a.as<RpcConnection>();
                else if (!hasText && a.get_type() == sol::type::string) {
                    text = a.as<std::string>();
                    hasText = true;
                }
            }
            if (!rpc || !hasText) return;
            const auto payload = network::rpc::RpcConnection::buildDebugString(text);
            for (const uint64_t id : rpcConnectionAddresses(*rpc))
                network::rpc::RpcManager::instance().sendSubpacket(id, payload);
        };

        // resets ONE connection (the rpc argument), deferred to the next update. No role
        // change, no other peer affected, lobby untouched. The peer also leaves both client lists.
        net["reset_connection"] = [](sol::variadic_args va) {
            for (auto a : va)
                if (a.is<RpcConnection>()) {
                    network::rpc::RpcManager::instance().resetConnection(a.as<RpcConnection>().remoteId);
                    return;
                }
        };
        // every connection's timeout = seconds (first number argument).
        net["reset_all_timeouts"] = [](sol::variadic_args va) {
            for (auto a : va)
                if (a.get_type() == sol::type::number) {
                    network::rpc::RpcManager::instance().resetAllTimeouts(a.as<double>());
                    return;
                }
        };

        net["set_forwarding_enabled"] = [](sol::object, bool enabled) {
            network::rpc::RpcManager::instance().setForwardingEnabled(enabled);
        };
        // Network:set_use_compression([connection,] enabled) — toggle packet zlib compression
        // (default on, matching the original). Find the bool among the args (ignores self/conn).
        net["set_use_compression"] = [](sol::variadic_args va) {
            for (auto a : va) {
                if (a.get_type() == sol::type::boolean) {
                    network::rpc::RpcManager::instance().setUseCompression(a.as<bool>());
                    break;
                }
            }
        };
        // Network:set_loading_state(bool) — setup.lua:788 (true, before the black loading screen),
        // networkmanager.lua:282 (false). While set, links stay alive but nothing reaches Lua.
        net["set_loading_state"] = [](sol::variadic_args va) {
            for (auto a : va)
                if (a.get_type() == sol::type::boolean) {
                    network::rpc::RpcManager::instance().setLoadingState(a.as<bool>());
                    return;
                }
        };
        net["set_connection_id"] = [](sol::object, sol::object connection, int id) {
            if (id < 0 || id > 255) return;
            const uint64_t remote = connection.is<RpcConnection>() ? connection.as<RpcConnection>().remoteId : 0;
            network::rpc::RpcManager::instance().setConnectionId(remote, static_cast<uint8_t>(id));
        };
        // find-only, marks the connection exempt from the timeout sweep.
        net["set_connection_persistent"] = [](sol::variadic_args va) {
            const RpcConnection* rpc = nullptr; std::optional<bool> flag;
            for (auto a : va) {
                if (a.is<RpcConnection>()) { if (!rpc) rpc = &a.as<RpcConnection>(); }
                else if (a.get_type() == sol::type::boolean) flag = a.as<bool>();
            }
            if (!rpc || !flag) return;
            for (const uint64_t id : rpc->addresses())
                network::rpc::RpcManager::instance().setConnectionPersistent(id, *flag);
        };
        net["set_connection_nr_limit"] = [](sol::variadic_args va) {
            for (auto a : va)
                if (a.get_type() == sol::type::number) {
                    network::rpc::RpcManager::instance().setConnectionNrLimit(static_cast<int>(a.as<double>()));
                    return;
                }
        };
        // stores the flag (find-or-create). NO EFFECT: the native per-frame send budget it
        // bypasses is not modelled (RpcManager::update treats every connection as allowed).
        net["set_throttling_disabled"] = [](sol::variadic_args va) {
            const RpcConnection* rpc = nullptr; std::optional<bool> flag;
            for (auto a : va) {
                if (a.is<RpcConnection>()) { if (!rpc) rpc = &a.as<RpcConnection>(); }
                else if (a.get_type() == sol::type::boolean) flag = a.as<bool>();
            }
            if (!rpc || !flag) return;
            for (const uint64_t id : rpc->addresses())
                network::rpc::RpcManager::instance().setThrottlingDisabled(id, *flag);
        };
        net["set_server_kbps"] = [](sol::variadic_args) {};
        net["set_uplink_kbps"] = [](sol::variadic_args) {};
        net["set_client_position"] = [](sol::variadic_args va) {
            const RpcConnection* rpc = nullptr;
            const core::math::Vector3* pos = nullptr;
            for (auto a : va) {
                if (!rpc && a.is<RpcConnection>()) rpc = &a.as<RpcConnection>();
                else if (!pos && a.is<core::math::Vector3>()) pos = &a.as<core::math::Vector3>();
            }
            if (!rpc || !pos) return;
            const auto addrs = rpcConnectionAddresses(*rpc);
            if (addrs.empty()) return;
            network::rpc::RpcManager::instance().setClientPosition(addrs.front(), pos->x, pos->y, pos->z);
        };
        // timeout (seconds) of every address of the rpc, start = now.
        net["set_timeout"] = [](sol::variadic_args va) {
            const RpcConnection* rpc = nullptr; std::optional<double> seconds;
            for (auto a : va) {
                if (a.is<RpcConnection>()) { if (!rpc) rpc = &a.as<RpcConnection>(); }
                else if (a.get_type() == sol::type::number) seconds = a.as<double>();
            }
            if (!rpc || !seconds) return;
            for (const uint64_t id : rpc->addresses())
                network::rpc::RpcManager::instance().setTimeout(id, *seconds);
        };

        // gethostname(), "127.0.0.1" on failure.
        net["hostname"] = []() -> std::string { return network::rpc::IPv4Endpoint::hostName(); };
        // TWO numbers - min and max timeout over the rpc's addresses (0, 0 when none).
        net["timeout"] = [](sol::variadic_args va) -> std::tuple<double, double> {
            for (auto a : va)
                if (a.is<RpcConnection>()) {
                    const auto range = network::rpc::RpcManager::instance().timeoutRange(a.as<RpcConnection>().addresses());
                    return {range.first, range.second};
                }
            return {0.0, 0.0};
        };
        net["time_since_position_ack"] = []() -> float {
            return network::rpc::RpcManager::instance().timeSincePositionAck();
        };
        // Network:receive_silent_time(rpc) — NetworkPeer:chk_timeout kicks the peer when this exceeds
        // CONNECTION_TIMEOUT / LOADING_CONNECTION_TIMEOUT. A constant 0 meant nobody was ever kicked
        // and the loading gates waited for a vanished peer forever.
        net["receive_silent_time"] = [](sol::variadic_args va) -> float {
            for (auto a : va)
                if (a.is<RpcConnection>())
                    return static_cast<float>(
                        network::rpc::RpcManager::instance().receiveSilentTime(a.as<RpcConnection>().remoteId));
            return 0.f;
        };
        net["download_status"] = []() -> std::string { return "not implemented"; };
        net["download_read_bytes"] = []() -> int { return 0; };
        net["get_connection_send_status"] = [](sol::this_state ts, sol::object, const RpcConnection& connection) -> sol::object {
            if (!network::rpc::RpcManager::instance().hasConnection(connection.remoteId)) return sol::lua_nil;
            sol::table result = sol::state_view(ts).create_table();
            for (const auto& [name, count] : network::rpc::RpcManager::instance().sendStatus(connection.remoteId))
                result[name] = count;
            return result;
        };
        net["get_ip_address_from_user_id"] = [](sol::variadic_args va) -> std::string {
            for (auto a : va) {
                if (a.is<RpcConnection>()) {
                    const auto addrs = rpcConnectionAddresses(a.as<RpcConnection>());
                    if (!addrs.empty()) return RpcConnection::idStrOf(addrs.front());
                } else if (a.get_type() == sol::type::number) {
                    const uint64_t id = static_cast<uint64_t>(a.as<double>());
                    if (id != 0) return RpcConnection::idStrOf(id);
                } else if (a.get_type() == sol::type::string) {
                    const std::string s = a.as<std::string>();
                    if (s.empty()) return {};
                    auto& rpc = network::rpc::RpcManager::instance();
                    const auto matches = [&s](uint64_t id) {
                        return std::to_string(id) == s || RpcConnection::idStrOf(id) == s;
                    };
                    for (const uint64_t id : rpc.connectionIds())
                        if (matches(id)) return RpcConnection::idStrOf(id);
                    for (const uint64_t id : rpc.clientList())
                        if (matches(id)) return RpcConnection::idStrOf(id);
                    for (const uint64_t id : rpc.coClientList())
                        if (matches(id)) return RpcConnection::idStrOf(id);
                    try {
                        const uint64_t id = std::stoull(s);
                        if (network::rpc::IPv4Endpoint::isToken(id)) return RpcConnection::idStrOf(id);
                    } catch (...) {}
                    if (const auto ep = network::rpc::IPv4Endpoint::parse(s)) return ep->toString();
                    return {};
                }
            }
            return {};
        };

        net["download"] = [](sol::variadic_args) -> int { return 0; };
        net["remove_download"] = [](sol::variadic_args) {};
        // Network:drop_in(peer) — host streams the live world snapshot to a late-joining peer:
        // serialize -> zlib-frame -> 1070B-chunk -> send each chunk as a SaveGameSegment (0x12)
        // sub-packet, ordered, via the same RpcManager::sendSubpacket path buildSpawnUnit's
        // caller (broadcastUnitSpawn) uses for its sub-packets.
        net["drop_in"] = [serializeTail, serializeTailValue](sol::variadic_args va) {
            uint64_t remote = 0;
            for (auto a : va) {
                sol::object o = a.get<sol::object>();
                if (o.is<RpcConnection>()) { remote = o.as<RpcConnection>().remoteId; break; }
            }
            if (!remote) return;
            auto* world = core::Scene::instance();
            if (!world) return;
            const auto& prof = activeWorldSyncProfile();
            // Units that go into this blob, keyed by their record unit id (editor id; unique non-zero only)
            // so Lua unit handles in save() data can be written as "unit in this blob" (subtag 0).
            std::unordered_map<GameObject*, uint64_t> saveKeys;
            {
                const auto blobUnits = core::snapshotUnits(*world);
                std::unordered_map<uint64_t, int> uses;
                for (GameObject* u : blobUnits) {
                    const uint64_t id = diesel::DieselUnitRegistry::instance()->editorId(u);
                    if (id != 0) ++uses[id];
                }
                for (GameObject* u : blobUnits) {
                    const uint64_t id = diesel::DieselUnitRegistry::instance()->editorId(u);
                    if (id != 0 && uses[id] == 1) saveKeys[u] = id;
                }
            }
            ScopedPtr<const std::unordered_map<GameObject*, uint64_t>> keyScope(s_saveUnitKeys, &saveKeys);
            auto units = core::serializeSnapshot(*world, prof, serializeTail, serializeTailValue);
            // global save(data) (x64 / x86 equivalent): both versions carry the table.
            std::optional<network::rpc::worldsync::LuaValue> table = hostSaveTable(sol::state_view(va.lua_state()));
            auto framed = network::rpc::worldsync::frameBlob(
                network::rpc::worldsync::serializeBlob(units, prof, table));
            static uint16_t s_transferId = 0;
            const uint16_t tid = ++s_transferId;
            for (const auto& c : network::rpc::worldsync::chunkFramed(framed, tid)) {
                auto pkt = network::rpc::RpcConnection::buildSaveGameSegment(
                    c.transfer_id, c.chunk_idx, c.total_size,
                    c.data.data(), static_cast<uint32_t>(c.data.size()));
                network::rpc::RpcManager::instance().sendSubpacket(remote, std::move(pkt));
            }
        };
        // unregister the unit from network management (network id -> -1) and mark it detached.
        net["detach_unit"] = [](sol::variadic_args va) {
            for (auto a : va)
                if (a.is<GameObject>()) { core::manager::UnitNetworkManager::instance().detach(a.as<GameObject*>()); return; }
        };
        // host only, rpc must be in the client list and the unit's network_sync
        // "client". Spawns the unit locally (remote_unit variant), sends SpawnUnitOnClient to that client
        // and SpawnUnit to every other connection, records the owner. Returns the unit, or nil.
        net["spawn_unit_on_client"] = [](sol::this_state ts, sol::variadic_args va) -> sol::object {
            sol::state_view lua(ts);
            const RpcConnection* rpc = nullptr;
            const core::Idstring* name = nullptr;
            const core::math::Vector3* pos = nullptr;
            const core::math::Quaternion* rot = nullptr;
            for (auto a : va) {
                if (!rpc && a.is<RpcConnection>()) rpc = &a.as<RpcConnection>();
                else if (!name && a.is<core::Idstring>()) name = &a.as<core::Idstring>();
                else if (!pos && a.is<core::math::Vector3>()) pos = &a.as<core::math::Vector3>();
                else if (!rot && a.is<core::math::Quaternion>()) rot = &a.as<core::math::Quaternion>();
            }
            if (!rpc || !name) return sol::lua_nil;
            auto& rm = network::rpc::RpcManager::instance();
            network::rpc::HostSpawnRequest req;
            req.isServer = NetworkState::instance().isServer();
            req.target = rpc->remoteId;
            req.targetIsClient = rm.isClient(req.target);
            req.peers = rm.connectionIds();
            req.nameHash = name->raw_hash();   // wire name = raw hash (Idstring(uint64) inverse)
            const core::math::Vector3 p = pos ? *pos : core::math::Vector3();
            const core::math::Quaternion q = rot ? *rot : core::math::Quaternion();
            req.pos[0] = p.x; req.pos[1] = p.y; req.pos[2] = p.z;
            req.rot[0] = q.x; req.rot[1] = q.y; req.rot[2] = q.z; req.rot[3] = q.w;
            if (req.isServer && req.targetIsClient) {
                // network_sync / remote_unit come from the .unit (read lazily, same as unit_data()).
                if (const auto* rec = unitNetworkRecord(*name)) {
                    req.networkSync = rec->networkSync;
                    if (!rec->remoteUnit.empty())
                        req.remoteUnitHash = core::Idstring(rec->remoteUnit).raw_hash();
                }
            }
            sol::object spawned = sol::lua_nil;
            network::rpc::HostSpawnHooks hooks;
            hooks.spawnLocal = [&](uint64_t hash) -> GameObject* {
                return spawnLocalViaLua(lua, core::Idstring(hash), p, q, &spawned);
            };
            hooks.send = [](uint64_t to, std::vector<uint8_t> payload) {
                network::rpc::RpcManager::instance().sendSubpacket(to, std::move(payload));
            };
            hooks.destroyLocal = [&](GameObject* u) {
                if (auto* w = core::Scene::instance()) { destroyUnitExtensions(u); w->deleteUnit(u); }
            };
            GameObject* unit = network::rpc::hostSpawnUnitOnClient(req, core::manager::UnitNetworkManager::instance(), hooks);
            return unit ? spawned : sol::object(sol::lua_nil);
        };

        // an RPCCaller to the unit's recorded owner; a unit without an entry belongs to the
        // host, so the caller is the local (loopback) address. Never nil.
        net["owner"] = [localAddress, makeCaller](sol::this_state ts, sol::variadic_args va) -> sol::object {
            for (auto a : va)
                if (a.is<GameObject>()) {
                    if (const auto owner = core::manager::UnitNetworkManager::instance().ownerOf(a.as<GameObject*>()))
                        return makeCaller(ts, {*owner});
                    break;
                }
            return makeCaller(ts, {localAddress()});
        };
        // insert/erase in the locally owned unit set.
        net["take_ownership"] = [](sol::variadic_args va) {
            for (auto a : va)
                if (a.is<GameObject>()) { core::manager::UnitNetworkManager::instance().takeOwnership(a.as<GameObject*>()); return; }
        };
        net["resign_ownership"] = [](sol::variadic_args va) {
            for (auto a : va)
                if (a.is<GameObject>()) { core::manager::UnitNetworkManager::instance().resignOwnership(a.as<GameObject*>()); return; }
        };
        net["drop_unreliable_packets_for_connection"] = [](sol::object, const RpcConnection& connection) {
            network::rpc::RpcManager::instance().dropUnreliable(connection.remoteId);
        };

        // measurements of the rpc's first address (zeros when it has no
        // connection; native find-or-creates one, which here would send a phantom handshake).
        net["qos"] = [](sol::this_state ts, sol::variadic_args va) -> sol::table {
            sol::state_view l(ts);
            network::rpc::RpcConnection::QosStats s;
            for (auto a : va)
                if (a.is<RpcConnection>()) {
                    const auto addrs = a.as<RpcConnection>().addresses();
                    if (!addrs.empty()) s = network::rpc::RpcManager::instance().qos(addrs.front());
                    break;
                }
            sol::table q = l.create_table();
            q["down_kbps"] = s.downKbps;
            q["up_kbps"] = s.upKbps;
            q["ping"] = s.pingMs;               // milliseconds (Lua divides by 1000)
            q["packet_loss"] = s.packetLoss;    // percent of reliable transmissions that were resends
            q["fps"] = s.fps;
            q["unacknowledged"] = static_cast<int>(s.unacknowledged);
            q["window"] = static_cast<int>(s.window);
            q["pending"] = static_cast<int>(s.pending);
            return q;
        };
    }
}
