#include "DieselPhysicsSettings.hpp"

#include <algorithm>
#include <cstdio>
#include <functional>
#include <stdexcept>

#include "core/Manager/PackageManager.hpp"
#include "core/Math/Hash64.hpp"
#include "core/XmlReader.hpp"

namespace diesel {
    namespace {
        std::vector<uint64_t> splitRayHashes(const std::string& s) {
            std::vector<uint64_t> out;
            for (size_t i = 0; i < s.size();) {
                const size_t sp = s.find(' ', i);
                const std::string tok = s.substr(i, sp == std::string::npos ? sp : sp - i);
                if (!tok.empty()) out.push_back(core::math::Hash64::hashString(tok, 0));
                if (sp == std::string::npos) break;
                i = sp + 1;
            }
            return out;
        }

        void rayAdd(core::BodyTemplate& t, uint64_t h) {
            std::erase(t.removeRay, h);
            if (std::find(t.addRay.begin(), t.addRay.end(), h) == t.addRay.end()) t.addRay.push_back(h);
        }

        void rayRemove(core::BodyTemplate& t, uint64_t h) {
            std::erase(t.addRay, h);
            if (std::find(t.removeRay.begin(), t.removeRay.end(), h) == t.removeRay.end())
                t.removeRay.push_back(h);
        }

        core::PhysicsSettings parsePhysicsSettings() {
            core::PhysicsSettings settings;
            const auto pm = core::manager::PackageManager::instance();
            if (!pm) return settings;
            const auto data = pm->read(core::math::Hash64::hashString("settings/physics_settings", 0),
                                       core::math::Hash64::hashString("physics_settings", 0));
            if (!data) {
                std::printf("[phys_templates] settings/physics_settings NOT FOUND in packages\n");
                return settings;
            }
            const auto reader = core::xml::createXmlReader();
            if (!reader->loadBuffer(*data)) {
                std::printf("[phys_templates] read %zu bytes but XML parse FAILED "
                            "(likely binary scriptdata, not text XML)\n", data->size());
                return settings;
            }

            struct Raw {
                std::string parent;
                core::BodyTemplate t;
                bool moverCallbackSet = false;
            };
            std::unordered_map<std::string, Raw> raw;
            const auto root = reader->root();
            std::vector<std::pair<std::string, std::string>> collisionPairs;
            std::vector<std::string> collisionClassOrder;
            int nextClassBit = 1; // bit 0 belongs to the default (unclassed) class
            for (const auto& group : root) {
                if (group.name() == "physics") {
                    const std::string param = group.attribute("parameter");
                    if (param.empty() || !group.hasAttribute("value")) continue;
                    try {
                        const float v = std::stof(group.attribute("value"));
                        if (param == "friction") settings.defaults.friction = v;
                        else if (param == "restitution") settings.defaults.restitution = v;
                        else if (param == "linear_damping") settings.defaults.linearDamping = v;
                        else if (param == "angular_damping") settings.defaults.angularDamping = v;
                        else if (param == "collision_radius") settings.defaults.collisionRadius = v;
                    } catch (const std::exception&) {
                    }
                    continue;
                }
                if (group.name() == "collision_class") {
                    const std::string name = group.attribute("name");
                    if (name.empty()) continue;
                    core::CollisionClassDef def;
                    def.ignoreNormal = group.hasAttribute("ignore_normal")
                                            && group.attribute("ignore_normal") == "true";
                    const auto parseSlots = [&](const std::string& s) {
                        size_t i = 0;
                        while (i < s.size()) {
                            while (i < s.size() && (s[i] == ' ' || s[i] == ',' || s[i] == '\t')) ++i;
                            if (i >= s.size()) break;
                            size_t j = i;
                            while (j < s.size() && s[j] != ' ' && s[j] != ',' && s[j] != '\t') ++j;
                            try { def.autoCategories.push_back(std::stoi(s.substr(i, j - i))); }
                            catch (const std::exception&) {}
                            i = j;
                        }
                    };
                    if (group.hasAttribute("auto_slot")) parseSlots(group.attribute("auto_slot"));
                    if (group.hasAttribute("auto_slots")) parseSlots(group.attribute("auto_slots"));
                    if (nextClassBit < 63) {
                        def.bit = 1ull << nextClassBit++;
                        if (!settings.collision.classes.contains(name))
                            collisionClassOrder.push_back(name);
                        settings.collision.classes[name] = std::move(def);
                    }
                    continue;
                }
                if (group.name() == "enable_collision") {
                    const std::string a = group.attribute("between");
                    const std::string b = group.attribute("and");
                    if (!a.empty() && !b.empty()) collisionPairs.emplace_back(a, b);
                    continue;
                }
                if (group.name() != "body_templates") continue;
                for (const auto& tpl : group) {
                    if (tpl.name() != "template") continue;
                    const std::string name = tpl.attribute("name");
                    if (name.empty()) continue;
                    Raw rw;
                    rw.parent = tpl.attribute("template");
                    for (const auto& props : tpl) {
                        if (props.name() != "properties") continue;
                        if (props.hasAttribute("no_collision"))
                            rw.t.noCollision = props.attribute("no_collision") == "true";
                        if (props.hasAttribute("collides_with_mover"))
                            rw.t.collidesWithMover = props.attribute("collides_with_mover") == "true";
                        if (props.hasAttribute("keyframed"))
                            rw.t.keyframed = props.attribute("keyframed") == "true";
                        if (props.hasAttribute("pushed_by_mover"))
                            rw.t.pushedByMover = props.attribute("pushed_by_mover") == "true";
                        if (props.hasAttribute("give_standing_velocity"))
                            rw.t.giveStandingVelocity =
                                props.attribute("give_standing_velocity") == "true";
                        if (props.hasAttribute("collision_force_from_mover"))
                            rw.t.collisionForceFromMover =
                                props.attribute("collision_force_from_mover") == "true";
                        if (props.hasAttribute("ignore_static"))
                            rw.t.ignoreStatic = props.attribute("ignore_static") == "true";
                        if (props.hasAttribute("editor_only"))
                            rw.t.editorOnly = props.attribute("editor_only") == "true";
                        if (props.hasAttribute("collision_class"))
                            rw.t.collisionClass = props.attribute("collision_class");
                        if (props.hasAttribute("minor_body"))
                            rw.t.minorBody = props.attribute("minor_body") == "true";
                        if (props.hasAttribute("collides_with_wheels"))
                            rw.t.collidesWithWheels = props.attribute("collides_with_wheels") == "true";
                        if (props.hasAttribute("get_standing_weight"))
                            rw.t.getStandingWeight = props.attribute("get_standing_weight") == "true";
                        if (props.hasAttribute("sweep"))
                            rw.t.sweep = props.attribute("sweep") == "true";
                        if (props.hasAttribute("two_sided"))
                            rw.t.twoSided = props.attribute("two_sided") == "true";
                        if (props.hasAttribute("findable"))
                            rw.t.findable = props.attribute("findable") == "true";
                        if (props.hasAttribute("editable"))
                            rw.t.editable = props.attribute("editable") == "true";
                        if (props.hasAttribute("collides_with_cloth"))
                            rw.t.collidesWithCloth = props.attribute("collides_with_cloth") == "true";
                        if (props.hasAttribute("hardware"))
                            rw.t.hardware = props.attribute("hardware") == "true";
                        if (props.hasAttribute("synchronized"))
                            rw.t.synchronized = props.attribute("synchronized") == "true";
                        if (props.hasAttribute("wind_coefficient")) {
                            try { rw.t.windCoefficient = std::stof(props.attribute("wind_coefficient")); }
                            catch (const std::exception&) {}
                        }
                        if (props.hasAttribute("water_density")) {
                            try { rw.t.waterDensity = std::stof(props.attribute("water_density")); }
                            catch (const std::exception&) {}
                        }
                        if (props.hasAttribute("collision_script_filter")) {
                            const std::string value = props.attribute("collision_script_filter");
                            try { rw.t.collisionScriptFilter = std::stoi(value); }
                            catch (const std::exception&) {}
                            try { rw.t.collisionScriptFilterSpeed = std::stof(value); }
                            catch (const std::exception&) {}
                        }
                        if (props.hasAttribute("collision_script_quiet_time")) {
                            try { rw.t.collisionScriptQuietTime = std::stof(props.attribute("collision_script_quiet_time")); }
                            catch (const std::exception&) {}
                        }
                        if (props.hasAttribute("kick_velocity")) {
                            try { rw.t.kickVelocity = std::stof(props.attribute("kick_velocity")); }
                            catch (const std::exception&) {}
                        }
                        if (props.hasAttribute("mover")) {
                            rw.t.moverCallback = props.attribute("mover") == "callback";
                            rw.moverCallbackSet = true;
                        }
                        for (const uint64_t h : splitRayHashes(props.attribute("add_ray_type")))
                            rayAdd(rw.t, h);
                        for (const uint64_t h : splitRayHashes(props.attribute("remove_ray_type")))
                            rayRemove(rw.t, h);
                    }
                    raw[name] = std::move(rw);
                }
            }

            std::function<core::BodyTemplate(const std::string&, int)> resolve =
                [&](const std::string& name, int depth) -> core::BodyTemplate {
                if (const auto it = settings.templates.find(name); it != settings.templates.end())
                    return it->second;
                core::BodyTemplate out;
                const auto it = raw.find(name);
                if (it == raw.end() || depth > 16) return out;
                if (!it->second.parent.empty()) out = resolve(it->second.parent, depth + 1);
                const core::BodyTemplate& own = it->second.t;
                if (own.collidesWithMover != -1) out.collidesWithMover = own.collidesWithMover;
                if (own.keyframed != -1)         out.keyframed = own.keyframed;
                if (own.noCollision != -1)       out.noCollision = own.noCollision;
                if (own.pushedByMover != -1)     out.pushedByMover = own.pushedByMover;
                if (own.giveStandingVelocity != -1)
                    out.giveStandingVelocity = own.giveStandingVelocity;
                if (own.collisionForceFromMover != -1)
                    out.collisionForceFromMover = own.collisionForceFromMover;
                if (own.ignoreStatic != -1) out.ignoreStatic = own.ignoreStatic;
                if (own.editorOnly != -1)        out.editorOnly = own.editorOnly;
                if (!own.collisionClass.empty()) out.collisionClass = own.collisionClass;
                if (own.minorBody != -1)         out.minorBody = own.minorBody;
                if (own.collidesWithWheels != -1) out.collidesWithWheels = own.collidesWithWheels;
                if (own.getStandingWeight != -1) out.getStandingWeight = own.getStandingWeight;
                if (own.sweep != -1)             out.sweep = own.sweep;
                if (own.twoSided != -1)          out.twoSided = own.twoSided;
                if (own.findable != -1)          out.findable = own.findable;
                if (own.editable != -1)          out.editable = own.editable;
                if (own.collidesWithCloth != -1) out.collidesWithCloth = own.collidesWithCloth;
                if (own.hardware != -1)          out.hardware = own.hardware;
                if (own.synchronized != -1)      out.synchronized = own.synchronized;
                if (own.windCoefficient >= 0.f)  out.windCoefficient = own.windCoefficient;
                if (own.waterDensity >= 0.f)     out.waterDensity = own.waterDensity;
                if (own.collisionScriptFilter != -1) out.collisionScriptFilter = own.collisionScriptFilter;
                if (own.collisionScriptQuietTime >= 0.f) out.collisionScriptQuietTime = own.collisionScriptQuietTime;
                if (own.kickVelocity >= 0.f) out.kickVelocity = own.kickVelocity;
                if (own.collisionScriptFilterSpeed >= 0.f)
                    out.collisionScriptFilterSpeed = own.collisionScriptFilterSpeed;
                if (it->second.moverCallbackSet) out.moverCallback = own.moverCallback;
                for (const uint64_t h : own.addRay)    rayAdd(out, h);
                for (const uint64_t h : own.removeRay) rayRemove(out, h);
                settings.templates[name] = out;
                return out;
            };
            for (const auto& [name, _] : raw) resolve(name, 0);

            settings.collision.defaultCollideMask = 1ull;
            for (const std::string& name : collisionClassOrder) {
                auto& def = settings.collision.classes[name];
                settings.collision.defaultCollideMask |= def.bit;
                def.collideMask = def.ignoreNormal ? 0ull : 1ull;
            }
            for (const auto& [a, b] : collisionPairs) {
                const auto ia = settings.collision.classes.find(a);
                const auto ib = settings.collision.classes.find(b);
                if (ia == settings.collision.classes.end() || ib == settings.collision.classes.end())
                    continue;
                ia->second.collideMask |= ib->second.bit;
                ib->second.collideMask |= ia->second.bit;
            }
            if (const auto it = settings.templates.find("mover_blocker"); it != settings.templates.end())
                std::printf("[phys_templates] loaded %zu templates; mover_blocker "
                            "collides_with_mover=%d addRay=%zu removeRay=%zu\n",
                            settings.templates.size(), it->second.collidesWithMover,
                            it->second.addRay.size(), it->second.removeRay.size());
            else
                std::printf("[phys_templates] loaded %zu templates (mover_blocker MISSING)\n",
                            settings.templates.size());
            return settings;
        }
    }

    const core::PhysicsSettings& dieselPhysicsSettings() {
        static const core::PhysicsSettings settings = parsePhysicsSettings();
        return settings;
    }
}
