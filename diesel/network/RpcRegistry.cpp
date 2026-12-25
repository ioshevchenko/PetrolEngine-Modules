#include "RpcSettingsParsing.hpp"
#include "core/XmlReader.hpp"

#include <cmath>
#include <cstdlib>
#include <stdexcept>
#include <limits>

namespace network::rpc {

    using namespace settings;

    RpcRegistry& RpcRegistry::instance() {
        static RpcRegistry s;
        return s;
    }

    // --- quantization bit widths (match the engine's per-param descriptor) -------------

    void settings::computeBits(ParamSpec& p) {
        if (p.type == ParamType::Vector3) {
            // Native ignores a Vector3 "bits" attribute; width comes from its scalar range.
            p.bits = p.vector3Format().bits;
            return;
        }
        if (!std::isfinite(p.min) || !std::isfinite(p.max) || !std::isfinite(p.step) ||
            p.bits < 0 || p.bits > 32 || (p.hasMin && p.hasMax && p.min > p.max) ||
            (p.hasStep && p.step < 0)) throw std::invalid_argument("invalid RPC parameter range");
        if (p.type == ParamType::Int &&
            ((p.hasMin && (p.min < (std::numeric_limits<int32_t>::min)() || p.min > (std::numeric_limits<int32_t>::max)())) ||
             (p.hasMax && (p.max < (std::numeric_limits<int32_t>::min)() || p.max > (std::numeric_limits<int32_t>::max)()))))
            throw std::invalid_argument("RPC int range exceeds int32");
        // Native derives widths from the descriptor, not from `bits` (except rotation).
        if (p.type == ParamType::Int) { p.bits = p.intFormat().bits; return; }
        if (p.type == ParamType::Float) { p.bits = p.bitmask ? 0 : p.floatFormat().bits; return; }
        if (p.type == ParamType::Rotation) { p.bits = p.rotationFormat().tagBits + 3 * p.rotationFormat().compBits; return; }
        if (p.bits > 0) return;
        if (p.type == ParamType::Bool) { p.bits = 1; return; }
        // exact float / string / unit / vector3 etc. encode their own way (bits unused)
        if (p.bits < 0 || p.bits > 32) throw std::invalid_argument("RPC parameter width exceeds 32 bits");
    }

    ParamType settings::parseType(const std::string& s) {
        if (s == "int")        return ParamType::Int;
        if (s == "float")      return ParamType::Float;
        if (s == "bool")       return ParamType::Bool;
        if (s == "string")     return ParamType::String;
        if (s == "longstring") return ParamType::LongString;
        if (s == "vector3")    return ParamType::Vector3;
        if (s == "rotation")   return ParamType::Rotation;
        if (s == "unit")       return ParamType::Unit;
        if (s == "body")       return ParamType::Body;
        if (s == "object3d")   return ParamType::Object3d;
        if (s == "xuid")       return ParamType::Xuid;
        if (s == "xnaddr")     return ParamType::Xnaddr;
        if (s == "idstring64" || s == "idstring") return ParamType::Idstring64;
        if (s.empty()) return ParamType::Int;
        throw std::invalid_argument("unknown RPC parameter type");
    }

    Channel settings::channelOf(const std::string& delivery) {
        if (delivery == "unreliable") return Channel::Unreliable;
        if (delivery == "reliable")   return Channel::Reliable;
        return Channel::Ordered;
    }
    uint8_t settings::directionOf(const std::string& check) {
        if (check == "client_to_server") return 1;
        if (check == "server_to_client") return 2;
        return 0;
    }

    // --- XML path (the bundle ships network.network_settings as XML text) --------------

    static ParamSpec parseParamXml(const core::xml::XmlNode& n) {
        ParamSpec p;
        p.type = parseType(n.attribute("type"));
        if (auto v = n.attributeOpt("min"))  { p.min = std::atof(v->c_str());  p.hasMin = true; }
        if (auto v = n.attributeOpt("max"))  { p.max = std::atof(v->c_str());  p.hasMax = true; }
        if (auto v = n.attributeOpt("step")) { p.step = std::atof(v->c_str()); p.hasStep = true; }
        if (auto v = n.attributeOpt("bits")) p.bits = std::atoi(v->c_str());
        p.exact   = n.attribute("exact") == "true";
        p.bitmask = n.attribute("bitmask") == "true";
        computeBits(p);
        return p;
    }

    // Intercept <quantization> and <sync> elements for global quantization.
    static void parseQuantizationXml(const core::xml::XmlNode& node, SyncQuantization& q) {
        for (const auto& c : node) {
            const auto& name = c.name();
            auto i = [&](const char* k, int def) { auto v = c.attributeOpt(k); return v ? std::atoi(v->c_str()) : def; };
            auto f = [&](const char* k, float def) { auto v = c.attributeOpt(k); return v ? std::atof(v->c_str()) : def; };
            if (name == "unit") {
                q.unit_id_base = i("min", q.unit_id_base);
                q.unit_id_max  = i("max", q.unit_id_max);
                q.unit_id_bits = i("bits", q.unit_id_bits);
            } else if (name == "idstring" || name == "idstring64") {
                q.idstr64_base = i("min", q.idstr64_base);
                q.idstr64_max  = i("max", q.idstr64_max);
                q.idstr64_bits = i("bits", q.idstr64_bits);
            } else if (name == "body") {
                q.body_cnt_base = i("count_min", q.body_cnt_base);
                q.body_cnt_max  = i("count_max", q.body_cnt_max);
                q.body_cnt_bits = i("count_bits", q.body_cnt_bits);
            } else if (name == "unit_sync") {
                q.unit_cnt_base = i("count_min", q.unit_cnt_base);
                q.unit_cnt_max  = i("count_max", q.unit_cnt_max);
                q.unit_cnt_bits = i("count_bits", q.unit_cnt_bits);
            } else if (name == "position") {
                q.pos_cnt_base  = i("count_min", q.pos_cnt_base);
                q.pos_cnt_max   = i("count_max", q.pos_cnt_max);
                q.pos_cnt_bits  = i("count_bits", q.pos_cnt_bits);
            } else if (name == "position_float" || name == "pos") {
                q.pos_float_base = f("base", q.pos_float_base);
                q.pos_float_bits = i("bits", q.pos_float_bits);
                q.pos_float_min  = f("min", q.pos_float_min);
                q.pos_float_max  = f("max", q.pos_float_max);
                q.pos_float_step = f("step", q.pos_float_step);
            } else if (name == "world_object" || name == "object") {
                q.world_obj_base = i("base", q.world_obj_base);
                q.world_obj_bits = i("bits", q.world_obj_bits);
            } else if (name == "type_tag") {
                q.type_tag_base = i("base", q.type_tag_base);
                q.type_tag_bits = i("bits", q.type_tag_bits);
            } else if (name == "rotation") {
                q.rot_tag_bits  = i("tag_bits", q.rot_tag_bits);
                q.rot_comp_bits = i("comp_bits", q.rot_comp_bits);
                q.rot_comp_min  = f("min", q.rot_comp_min);
                q.rot_comp_max  = f("max", q.rot_comp_max);
                q.rot_comp_step = f("step", q.rot_comp_step);
            }
        }
    }

    static void walkXml(const core::xml::XmlNode& node, RpcRegistry& reg) {
        if (node.name() == "message") {
            RpcMessageDef def;
            def.name = node.attribute("name");
            if (!def.name.empty()) {
                def.channel = channelOf(node.attribute("delivery"));
                def.receiver = node.attribute("receiver");
                def.direction = directionOf(node.attribute("check"));
                for (const auto& c : node)
                    if (c.name() == "param") def.params.push_back(parseParamXml(c));
                reg.add(std::move(def));
            }
            return;
        }
        if (node.name() == "quantization" || node.name() == "sync") {
            parseQuantizationXml(node, reg.sync);
            return; // don't recurse into quantization children for messages
        }
        for (const auto& c : node) walkXml(c, reg);
    }

    size_t RpcRegistry::loadFromSettings(std::span<const uint8_t> bytes, BinarySettingsDecoder decoder) {
        clear();
        sync = SyncQuantization{};
        sync.applyWireProfile(m_is3x);
        try {
            if (core::xml::looksLikeTextXml(bytes)) {
                const auto reader = core::xml::createXmlReader();
                if (reader->loadBuffer(bytes)) walkXml(reader->root(), *this);
            } else if (decoder && !bytes.empty()) {
                decoder(*this, bytes);
            }
            const int widths[] = {sync.unit_id_bits, sync.idstr64_bits, sync.unit_extra_bits,
                sync.idstr64_param_bits, sync.vec3_bits, sync.body_cnt_bits, sync.body_subcnt_bits,
                sync.body_velA_bits, sync.body_velB_bits, sync.unit_cnt_bits, sync.pos_cnt_bits,
                sync.world_obj_bits, sync.type_tag_bits, sync.pos_float_bits, sync.rot_comp_bits};
            for (int bits : widths) if (bits < 0 || bits > 32) throw std::invalid_argument("invalid sync width");
            if (sync.rot_tag_bits != 2 || !std::isfinite(sync.pos_float_step) || sync.pos_float_step <= 0 ||
                !std::isfinite(sync.rot_comp_step) || sync.rot_comp_step <= 0 ||
                !std::isfinite(sync.vec3_scale) || sync.vec3_scale <= 0)
                throw std::invalid_argument("invalid sync quantization");
            if (!std::isfinite(sync.pos_float_min) || !std::isfinite(sync.pos_float_max) ||
                sync.pos_float_min > sync.pos_float_max || !std::isfinite(sync.rot_comp_min) ||
                !std::isfinite(sync.rot_comp_max) || sync.rot_comp_min > sync.rot_comp_max ||
                !std::isfinite(sync.pos_float_base) || sync.pos_float_base < -2147483648.0 ||
                sync.pos_float_base > 2147483647.0)
                throw std::invalid_argument("invalid sync descriptor bounds");
            return m_defs.size();
        } catch (const std::exception&) {
            clear(); sync = SyncQuantization{}; sync.applyWireProfile(m_is3x);
            return 0;
        }
    }

}
