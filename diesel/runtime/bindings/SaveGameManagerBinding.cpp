#include "SaveGameManagerBinding.hpp"

#include "WorldBinding.hpp"          // SlotMask
#include "core/Color.hpp"
#include "core/Idstring.hpp"
#include "diesel/runtime/SaveGameManager.hpp"
#include "core/Math/Polar.hpp"
#include "core/Math/Quaternion.hpp"
#include "core/Math/Vector3.hpp"

#include <cstring>
#include <iostream>
#include <string>

namespace scripting::bindings {

    // ---------------------------------------------------------------------------------------
    // ObjRef <-> Lua.
    //
    // The savefile's ObjRef tag carries one of six fixed-size engine values. Both directions used
    // to be stubbed: reading produced sol::nil and writing produced Nil, so any script that put a
    // Vector3 or an Idstring into its save table got a nil back — and, worse, the next save wrote
    // that nil out, erasing the value for good. Symmetric silence is what made it invisible.
    //
    // On layout: the six payload sizes are known from the original's own dispatch table (12/12/16/
    // 16/8/8), and Vector3/Idstring/SlotMask have only one sensible reading. Colour and rotation
    // channel ORDER is NOT confirmed against original data — none of the three real savefiles on
    // this machine contains a single ObjRef of any type, so there was nothing to check against.
    // What is guaranteed here is that read and write are exact inverses, so our own saves round-
    // trip losslessly. If an original save ever turns up carrying a Color or Rotation, verify the
    // order before trusting it.
    // ---------------------------------------------------------------------------------------

    static float f32At(const std::vector<uint8_t>& d, const size_t i) {
        float v = 0.f;
        if ((i + 1) * 4 <= d.size()) std::memcpy(&v, d.data() + i * 4, 4);
        return v;
    }

    static uint64_t u64At(const std::vector<uint8_t>& d) {
        uint64_t v = 0;
        if (d.size() >= 8) std::memcpy(&v, d.data(), 8);
        return v;
    }

    static void putF32(std::vector<uint8_t>& d, const float v) {
        const size_t at = d.size();
        d.resize(at + 4);
        std::memcpy(d.data() + at, &v, 4);
    }

    static void putU64(std::vector<uint8_t>& d, const uint64_t v) {
        const size_t at = d.size();
        d.resize(at + 8);
        std::memcpy(d.data() + at, &v, 8);
    }

    static sol::object objRefToLua(const diesel::ObjRef& ref, sol::state_view& l) {
        const auto& d = ref.data;
        switch (ref.typeId) {
            case diesel::ObjRefType::Idstring:
                // Idstring(uint64) and raw_hash() are an exact inverse pair — see Idstring.cpp,
                // where the ctor stores the argument as m_swapped_bytes and raw_hash returns it.
                return sol::make_object(l, core::Idstring(u64At(d)));
            case diesel::ObjRefType::SlotMask:
                return sol::make_object(l, SlotMask{u64At(d)});
            case diesel::ObjRefType::Vector3:
                return sol::make_object(l, core::math::Vector3(f32At(d, 0), f32At(d, 1), f32At(d, 2)));
            case diesel::ObjRefType::Polar:
                return sol::make_object(l, core::math::Polar(f32At(d, 0), f32At(d, 1), f32At(d, 2)));
            case diesel::ObjRefType::Rotation:
                return sol::make_object(l, core::math::Quaternion(f32At(d, 0), f32At(d, 1),
                                                                  f32At(d, 2), f32At(d, 3)));
            case diesel::ObjRefType::Color:
                return sol::make_object(l, core::Color(f32At(d, 0), f32At(d, 1),
                                                       f32At(d, 2), f32At(d, 3)));
        }
        return sol::nil;
    }

    // Returns false when obj is not one of the six — the caller then falls through to its normal
    // handling (a table is a dictionary, anything else is Nil).
    static bool luaToObjRef(const sol::object& obj, diesel::ObjRef& out) {
        if (obj.is<core::Idstring>()) {
            out.typeId = diesel::ObjRefType::Idstring;
            putU64(out.data, obj.as<core::Idstring>().raw_hash());
            return true;
        }
        if (obj.is<SlotMask>()) {
            out.typeId = diesel::ObjRefType::SlotMask;
            putU64(out.data, obj.as<SlotMask>().bits);
            return true;
        }
        if (obj.is<core::math::Vector3>()) {
            const auto& v = obj.as<core::math::Vector3>();
            out.typeId = diesel::ObjRefType::Vector3;
            putF32(out.data, v.x);
            putF32(out.data, v.y);
            putF32(out.data, v.z);
            return true;
        }
        if (obj.is<core::math::Quaternion>()) {
            const auto& q = obj.as<core::math::Quaternion>();
            out.typeId = diesel::ObjRefType::Rotation;
            putF32(out.data, q.x);
            putF32(out.data, q.y);
            putF32(out.data, q.z);
            putF32(out.data, q.w);
            return true;
        }
        if (obj.is<core::Color>()) {
            const auto& c = obj.as<core::Color>();
            out.typeId = diesel::ObjRefType::Color;
            putF32(out.data, c.r);
            putF32(out.data, c.g);
            putF32(out.data, c.b);
            putF32(out.data, c.a);
            return true;
        }
        if (obj.is<core::math::Polar>()) {
            const auto& p = obj.as<core::math::Polar>();
            out.typeId = diesel::ObjRefType::Polar;
            putF32(out.data, p.r);
            putF32(out.data, p.pitch);
            putF32(out.data, p.spin);
            return true;
        }
        return false;
    }

    static sol::object saveValueToLua(const diesel::SaveValue& sv, sol::state_view& l) {
        return std::visit([&](auto&& arg) -> sol::object {
            using T = std::decay_t<decltype(arg)>;
            if constexpr (std::is_same_v<T, std::nullptr_t>) {
                return sol::nil;
            } else if constexpr (std::is_same_v<T, bool>) {
                return sol::make_object(l, arg);
            } else if constexpr (std::is_same_v<T, uint8_t> || std::is_same_v<T, int16_t>) {
                return sol::make_object(l, static_cast<double>(arg));
            } else if constexpr (std::is_same_v<T, float>) {
                return sol::make_object(l, static_cast<double>(arg));
            } else if constexpr (std::is_same_v<T, std::string>) {
                return sol::make_object(l, arg);
            } else if constexpr (std::is_same_v<T, diesel::SaveValue::Dict>) {
                sol::table t = l.create_table();
                for (const auto& [k, v] : arg) {
                    t[saveValueToLua(k, l)] = saveValueToLua(v, l);
                }
                return t;
            } else if constexpr (std::is_same_v<T, diesel::ObjRef>) {
                return objRefToLua(arg, l);
            }
        }, sv.v);
    }

    static diesel::SaveValue luaToSaveValue(const sol::object& obj) {
        // Ahead of the type switch: all six arrive as userdata, which the switch drops through
        // `default` into Nil.
        if (obj.get_type() == sol::type::userdata) {
            if (diesel::ObjRef ref; luaToObjRef(obj, ref)) return {std::move(ref)};
        }

        switch (obj.get_type()) {
            case sol::type::nil:
            case sol::type::none:
                return {nullptr};
            case sol::type::boolean:
                return {obj.as<bool>()};
            case sol::type::number: {
                double d = obj.as<double>();
                if (d == static_cast<int>(d) && d >= 0 && d <= 255)
                    return {static_cast<uint8_t>(d)};
                return {static_cast<float>(d)};
            }
            case sol::type::string:
                return {obj.as<std::string>()};
            case sol::type::table: {
                sol::table t = obj.as<sol::table>();
                diesel::SaveValue::Dict dict;
                for (auto& [k, v] : t) {
                    dict.emplace_back(luaToSaveValue(k), luaToSaveValue(v));
                }
                return {std::move(dict)};
            }
            default:
                return {nullptr};
        }
    }

    void registerSaveGameManager(sol::state_view& lua, diesel::SaveGameManager& manager) {
        sol::table sgm = lua.create_named_table("SaveGameManager");
        sgm["set_max_nr_slots"] = [&manager](sol::object, sol::object count) {
            manager.setMaxNrSlots(count.as<int>());
        };
        sgm["save"] = [&manager](sol::object, sol::object task_data, sol::object cb, sol::this_state ts) {
            sol::state_view l(ts);
            sol::table td = task_data.as<sol::table>();
            int slot = td.get<int>("first_slot");
            std::string saveSystem = td.get_or<std::string>("save_system", "steam_cloud");

            sol::table dataArray = td.get<sol::table>("data");
            sol::object luaData = dataArray[1];
            auto saveVal = luaToSaveValue(luaData);

            bool ok = manager.save(slot, saveVal, saveSystem);

            sol::table result = l.create_table();
            sol::table slotResult = l.create_table();
            slotResult["status"] = ok ? "OK" : "ERROR";
            result[slot] = slotResult;

            sol::protected_function callback = cb;
            callback(task_data, result);
        };
        sgm["load"] = [&manager](sol::object, sol::object task_data, sol::object cb, sol::this_state ts) {
            sol::state_view l(ts);
            sol::table td = task_data.as<sol::table>();
            int slot = td.get<int>("first_slot");
            std::string saveSystem = td.get_or<std::string>("save_system", "steam_cloud");

            auto [status, data] = manager.load(slot, saveSystem);

            std::cerr << "[SGM] load slot=" << slot << " status=" << status << std::endl;

            sol::table result = l.create_table();
            sol::table slotResult = l.create_table();
            slotResult["status"] = status;
            if (status == "OK") {
                sol::object luaData = saveValueToLua(data, l);
                slotResult["data"] = luaData;
                if (luaData.get_type() == sol::type::table) {
                    sol::table t = luaData.as<sol::table>();
                    sol::object ver = t["version"];
                    sol::object uid = t["user_id"];
                    auto objToStr = [](const sol::object& o) -> std::string {
                        if (!o.valid()) return "nil";
                        if (o.get_type() == sol::type::string) return o.as<std::string>();
                        if (o.get_type() == sol::type::number) return std::to_string(o.as<double>());
                        if (o.get_type() == sol::type::boolean) return o.as<bool>() ? "true" : "false";
                        return "type:" + std::to_string(static_cast<int>(o.get_type()));
                    };
                    // Length and type matter as much as the text: SavefileManager compares
                    // user_id with Steam:userid() by ==, so a trailing byte or a number-vs-string
                    // difference reads as "this save belongs to someone else" while printing
                    // identically.
                    const std::string uidStr = objToStr(uid);
                    std::cerr << "[SGM]   data.version=" << objToStr(ver)
                              << " data.user_id=" << uidStr
                              << " (luatype=" << static_cast<int>(uid.get_type())
                              << " len=" << uidStr.size() << ")"
                              << std::endl;

                    // Every manager reads its own sub-table by name (data.ExperienceManager,
                    // data.MoneyManager, ...) and silently falls back to a zeroed default when the
                    // key is missing — ExperienceManager:load does exactly that for level and rank.
                    // A key that failed to decode is therefore indistinguishable from a fresh
                    // profile at the symptom level, so list what actually arrived.
                    std::cerr << "[SGM]   top-level keys:";
                    int shown = 0;
                    for (auto& kv : t) {
                        if (kv.first.get_type() != sol::type::string) continue;
                        if (shown++ >= 40) { std::cerr << " ..."; break; }
                        std::cerr << " " << kv.first.as<std::string>();
                    }
                    std::cerr << std::endl;

                    if (sol::object xp = t["ExperienceManager"]; xp.get_type() == sol::type::table) {
                        sol::table xpt = xp.as<sol::table>();
                        const auto describe = [&](const char* field) {
                            sol::object v = xpt[field];
                            std::cerr << "  " << field << "=(luatype="
                                      << static_cast<int>(v.get_type());
                            if (v.get_type() == sol::type::string)
                                std::cerr << " len=" << v.as<std::string>().size();
                            else if (v.get_type() == sol::type::number)
                                std::cerr << " value=" << v.as<double>();
                            std::cerr << ")";
                        };
                        std::cerr << "[SGM]   ExperienceManager:";
                        describe("level");
                        describe("rank");
                        describe("total");
                        std::cerr << std::endl;
                    } else {
                        std::cerr << "[SGM]   ExperienceManager key is MISSING (luatype="
                                  << static_cast<int>(t["ExperienceManager"].get_type()) << ")"
                                  << std::endl;
                    }
                } else {
                    std::cerr << "[SGM]   data is NOT a table, type=" << static_cast<int>(luaData.get_type()) << std::endl;
                }
            }
            result[slot] = slotResult;

            sol::protected_function callback = cb;
            auto res = callback(task_data, result);
            if (!res.valid()) {
                sol::error err = res;
                std::cerr << "[SGM] load callback ERROR: " << err.what() << std::endl;
                l.script(R"(
                    if managers and managers.savefile and managers.savefile._save_slots_to_load then
                        for k, _ in pairs(managers.savefile._save_slots_to_load) do
                            managers.savefile._save_slots_to_load[k] = nil
                        end
                        io.stderr:write("[SGM] Force-cleared _save_slots_to_load after callback error\n")
                    end
                )");
            }
        };
        sgm["delete_game"] = [](sol::variadic_args) {};
        sgm["remove"] = [&manager](sol::object, sol::object task_data, sol::object cb, sol::this_state ts) {
            sol::state_view l(ts);
            sol::table td = task_data.as<sol::table>();
            int slot = td.get<int>("first_slot");
            std::string saveSystem = td.get_or<std::string>("save_system", "steam_cloud");

            manager.remove(slot, saveSystem);

            sol::table result = l.create_table();
            sol::table slotResult = l.create_table();
            slotResult["status"] = "OK";
            result[slot] = slotResult;

            sol::protected_function callback = cb;
            callback(task_data, result);
        };
        sgm["abort"] = [](sol::variadic_args) {};
        sgm["has_data_in_slot"] = [&manager](sol::object, sol::object slotObj) -> bool {
            int slot = slotObj.as<int>();
            auto [status, data] = manager.load(slot, "steam_cloud");
            return status == "OK";
        };
        sgm["iterate_savegame_slots"] = [&manager](sol::object, sol::object task_data, sol::object cb, sol::this_state ts) {
            sol::state_view l(ts);
            sol::table td = task_data.as<sol::table>();
            int firstSlot = td.get_or("first_slot", 0);
            int lastSlot = td.get_or("last_slot", 99);
            std::string saveSystem = td.get_or<std::string>("save_system", "steam_cloud");

            auto slots = manager.enumerateSlots(firstSlot, lastSlot, saveSystem);

            std::cerr << "[SGM] iterate_savegame_slots range=[" << firstSlot << "," << lastSlot << "] found " << slots.size() << " slots:";
            for (int s : slots) std::cerr << " " << s;
            std::cerr << std::endl;

            sol::table result = l.create_table();
            for (int slot : slots) {
                sol::table slotData = l.create_table();
                slotData["status"] = "OK";
                result[slot] = slotData;
            }

            sol::protected_function callback = cb;
            auto res = callback(task_data, result);
            if (!res.valid()) {
                sol::error err = res;
                std::cerr << "[SGM] iterate callback ERROR: " << err.what() << std::endl;
            }
        };
    }
}
