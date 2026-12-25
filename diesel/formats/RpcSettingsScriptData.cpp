#include "RpcSettingsScriptData.hpp"

#include "ScriptDataParser.hpp"
#include "diesel/network/RpcSettingsParsing.hpp"

namespace diesel {
    using namespace network::rpc;
    using namespace network::rpc::settings;
    using core::package::ScriptDataValue;
    using core::package::SDTable;

    namespace {
        static const SDTable* asTable(const ScriptDataValue* v) {
            return v ? std::get_if<SDTable>(&v->v) : nullptr;
        }

        static const ScriptDataValue* field(const SDTable& t, const std::string& key) {
            for (const auto& [k, v] : t.entries)
                if (k == key) return v.get();
            return nullptr;
        }

        static std::string strField(const SDTable& t, const std::string& key, const std::string& def = "") {
            const auto* v = field(t, key);
            if (v) if (auto* s = std::get_if<std::string>(&v->v)) return *s;
            return def;
        }

        static bool hasNum(const SDTable& t, const std::string& key, double& out) {
            const auto* v = field(t, key);
            if (!v) return false;
            if (auto* f = std::get_if<float>(&v->v)) { out = *f; return true; }
            return false;
        }

        static bool boolField(const SDTable& t, const std::string& key) {
            const auto* v = field(t, key);
            if (!v) return false;
            if (auto* b = std::get_if<bool>(&v->v)) return *b;
            if (auto* s = std::get_if<std::string>(&v->v)) return *s == "true";
            return false;
        }

        static ParamSpec parseParam(const SDTable& t) {
            ParamSpec p;
            p.type = parseType(strField(t, "type", "int"));
            p.hasMin  = hasNum(t, "min", p.min);
            p.hasMax  = hasNum(t, "max", p.max);
            p.hasStep = hasNum(t, "step", p.step);
            double b = 0.0;
            if (hasNum(t, "bits", b)) p.bits = static_cast<int>(b);
            p.exact   = boolField(t, "exact");
            p.bitmask = boolField(t, "bitmask");
            computeBits(p);
            return p;
        }

        // Parse global sync-quantization from the root ScriptData table.
        // The engine stores these as top-level tables (e.g. unit, body, unit_sync, position).
        // Falls back to SyncQuantization defaults if a key is missing.
        static void parseQuantizationScriptData(const SDTable& root, SyncQuantization& q) {
            auto parseInt = [](const SDTable* t, const char* k, int def) -> int {
                if (!t) return def; double v = 0.0; return hasNum(*t, k, v) ? static_cast<int>(v) : def;
            };
            auto parseFloat = [](const SDTable* t, const char* k, float def) -> float {
                if (!t) return def; double v = 0.0; return hasNum(*t, k, v) ? static_cast<float>(v) : def;
            };

            // "unit" table: min/max/bits for unit-id encoding
            if (auto* u = asTable(field(root, "unit"))) {
                q.unit_id_base = parseInt(u, "min", q.unit_id_base);
                q.unit_id_max  = parseInt(u, "max", q.unit_id_max);
                q.unit_id_bits = parseInt(u, "bits", q.unit_id_bits);
            }
            // "idstring" | "idstring64" table: min/max/bits for Idstring64 index
            if (auto* is = asTable(field(root, "idstring"))) {
                q.idstr64_base = parseInt(is, "min", q.idstr64_base);
                q.idstr64_max  = parseInt(is, "max", q.idstr64_max);
                q.idstr64_bits = parseInt(is, "bits", q.idstr64_bits);
            } else if (auto* is = asTable(field(root, "idstring64"))) {
                q.idstr64_base = parseInt(is, "min", q.idstr64_base);
                q.idstr64_max  = parseInt(is, "max", q.idstr64_max);
                q.idstr64_bits = parseInt(is, "bits", q.idstr64_bits);
            }
            // "body" table: count_min/count_max/count_bits for BodyPacket count
            if (auto* b = asTable(field(root, "body"))) {
                q.body_cnt_base = parseInt(b, "count_min", q.body_cnt_base);
                q.body_cnt_max  = parseInt(b, "count_max", q.body_cnt_max);
                q.body_cnt_bits = parseInt(b, "count_bits", q.body_cnt_bits);
            }
            // "unit_sync" table: count_min/count_max/count_bits for UnitPacket count
            if (auto* us = asTable(field(root, "unit_sync"))) {
                q.unit_cnt_base = parseInt(us, "count_min", q.unit_cnt_base);
                q.unit_cnt_max  = parseInt(us, "count_max", q.unit_cnt_max);
                q.unit_cnt_bits = parseInt(us, "count_bits", q.unit_cnt_bits);
            }
            // "position" table: count_min/count_max/count_bits for position count
            if (auto* p = asTable(field(root, "position"))) {
                q.pos_cnt_base  = parseInt(p, "count_min", q.pos_cnt_base);
                q.pos_cnt_max   = parseInt(p, "count_max", q.pos_cnt_max);
                q.pos_cnt_bits  = parseInt(p, "count_bits", q.pos_cnt_bits);
            }
            // "position_float" | "pos" table: base/bits/min/step for quantized float
            if (auto* pf = asTable(field(root, "position_float"))) {
                q.pos_float_base = parseFloat(pf, "base", q.pos_float_base);
                q.pos_float_bits = parseInt(pf, "bits", q.pos_float_bits);
                q.pos_float_min  = parseFloat(pf, "min", q.pos_float_min);
                q.pos_float_max  = parseFloat(pf, "max", q.pos_float_max);
                q.pos_float_step = parseFloat(pf, "step", q.pos_float_step);
            } else if (auto* pf = asTable(field(root, "pos"))) {
                q.pos_float_base = parseFloat(pf, "base", q.pos_float_base);
                q.pos_float_bits = parseInt(pf, "bits", q.pos_float_bits);
                q.pos_float_min  = parseFloat(pf, "min", q.pos_float_min);
                q.pos_float_max  = parseFloat(pf, "max", q.pos_float_max);
                q.pos_float_step = parseFloat(pf, "step", q.pos_float_step);
            }
            // "world_object" table: base/bits
            if (auto* wo = asTable(field(root, "world_object"))) {
                q.world_obj_base = parseInt(wo, "base", q.world_obj_base);
                q.world_obj_bits = parseInt(wo, "bits", q.world_obj_bits);
            }
            // "type_tag" table: base/bits for the reader dispatch tag
            if (auto* tt = asTable(field(root, "type_tag"))) {
                q.type_tag_base = parseInt(tt, "base", q.type_tag_base);
                q.type_tag_bits = parseInt(tt, "bits", q.type_tag_bits);
            }
            // Also accept "object" as alias for world_object
            if (auto* ob = asTable(field(root, "object"))) {
                q.world_obj_base = parseInt(ob, "base", q.world_obj_base);
                q.world_obj_bits = parseInt(ob, "bits", q.world_obj_bits);
            }
            // "rotation" table: tag_bits, comp_bits, min, step
            if (auto* rot = asTable(field(root, "rotation"))) {
                q.rot_tag_bits  = parseInt(rot, "tag_bits", q.rot_tag_bits);
                q.rot_comp_bits = parseInt(rot, "comp_bits", q.rot_comp_bits);
                q.rot_comp_min  = parseFloat(rot, "min", q.rot_comp_min);
                q.rot_comp_max  = parseFloat(rot, "max", q.rot_comp_max);
                q.rot_comp_step = parseFloat(rot, "step", q.rot_comp_step);
            }
        }

        // Depth-first collect of every <message> table in document order (== wire id order).
        static void collectMessages(const ScriptDataValue* node, std::vector<const SDTable*>& out) {
            const SDTable* t = asTable(node);
            if (!t) return;
            if (t->meta == "message") { out.push_back(t); return; } // params live inside; don't recurse further
            for (const auto& [k, v] : t->entries)
                collectMessages(v.get(), out);
        }

    }

    void decodeRpcSettingsScriptData(RpcRegistry& reg, std::span<const uint8_t> bytes) {
        auto root = core::package::parseScriptData(bytes);
        if (!root) return;
        // Global quantization from top-level tables
        if (const SDTable* rt = asTable(root.get()))
            parseQuantizationScriptData(*rt, reg.sync);
        // Messages
        std::vector<const SDTable*> msgs;
        collectMessages(root.get(), msgs);
        for (const SDTable* m : msgs) {
            RpcMessageDef def;
            def.name = strField(*m, "name");
            if (def.name.empty()) continue;
            def.channel = channelOf(strField(*m, "delivery", "ordered"));
            def.receiver = strField(*m, "receiver");
            def.direction = directionOf(strField(*m, "check"));
            for (const auto& [k, v] : m->entries) {
                const SDTable* pt = asTable(v.get());
                if (pt && pt->meta == "param") def.params.push_back(parseParam(*pt));
            }
            reg.add(std::move(def));
        }
    }

} // namespace diesel
