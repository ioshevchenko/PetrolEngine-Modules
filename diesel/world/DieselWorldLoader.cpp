#include "DieselWorldLoader.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <ranges>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

#include "world/Scene.hpp"
#include "world/MaterialConfig.hpp"
#include "world/PhysicsTemplateSettings.hpp"
#include "world/PhysicsBodyReference.hpp"
#include "core/Manager/PackageManager.hpp"
#include "core/Math/Hash64.hpp"
#include "core/XmlReader.hpp"
#include "render/Model/ModelAsset.hpp"
#include "render/Model/ModelLoader.hpp"

namespace diesel {
    using namespace core;

    namespace {
        static std::vector<uint64_t> splitRayHashes(const std::string& s) {
            std::vector<uint64_t> out;
            for (size_t i = 0; i < s.size();) {
                const size_t sp = s.find(' ', i);
                const std::string tok = s.substr(i, sp == std::string::npos ? sp : sp - i);
                if (!tok.empty()) out.push_back(math::Hash64::hashString(tok, 0));
                if (sp == std::string::npos) break;
                i = sp + 1;
            }
            return out;
        }
    }

    bool dieselUnitAssetExists(const Scene&, const Idstring& hash) {
        const auto pm = manager::PackageManager::instance();
        if (!pm) return false;
        return pm->has(hash.raw_hash(), math::Hash64::hashString("unit", 0));
    }

    std::optional<SceneAsset> loadDieselUnitAsset(const Scene& scene, const Idstring& hash,
                                                  math::Vector3 position, math::Quaternion rotation) {
        const auto pm = manager::PackageManager::instance();
        const uint64_t pathHash = hash.raw_hash();

        const auto unitData = pm->read(pathHash, math::Hash64::hashString("unit", 0));
        std::string modelPath;
        std::string animStateMachineName;
        bool hasCharacterExtension = false;
        bool editorOnlyVisual = false;
        int32_t slot = -1;

        const auto warnNoExtensions = [&](const char* why) {
            static std::unordered_set<uint64_t> seen;
            if (!seen.insert(pathHash).second) return;
            std::printf("[spawn_unit] '%s': %s — spawning with NO extensions "
                        "(unit:base() and friends will answer nil)\n",
                        hash.tostring().c_str(), why);
            std::fflush(stdout);
        };

        if (unitData) {
            const auto rootNode = xml::parseXmlOrBinary(*unitData);
            if (rootNode.valid()) {
                if (const auto objectNode = rootNode.child("object");
                    objectNode.valid() && objectNode.hasAttribute("file")) {
                    modelPath = objectNode.attribute("file");
                }
                if (const auto asmNode = rootNode.child("anim_state_machine"); asmNode.valid())
                    animStateMachineName = asmNode.attribute("name");
                if (rootNode.hasAttribute("slot")) {
                    try {
                        slot = static_cast<int32_t>(std::stol(rootNode.attribute("slot")));
                    } catch (const std::exception&) { slot = -1; }
                }
                scene.applyAssetSpecs(hash, *unitData);
                bool hasExtensions = false;
                if (const auto extNode = rootNode.child("extensions"); extNode.valid()) {
                    for (const auto& ext : extNode) {
                        if (ext.name() != "extension") continue;
                        hasExtensions = true;
                        if (ext.attribute("name") == "brain") hasCharacterExtension = true;
                    }
                }
                if (!hasExtensions)
                    warnNoExtensions(".unit parsed but declares no <extensions>");
                if (const auto extNode = rootNode.child("extensions"); extNode.valid()) {
                    for (const auto& ext : extNode) {
                        if (ext.name() != "extension" || ext.attribute("name") != "unit_data") continue;
                        for (const auto& var : ext) {
                            if (var.name() != "var") continue;
                            const auto varName = var.attribute("name");
                            if ((varName == "only_exists_in_editor" || varName == "only_visible_in_editor")
                                && var.attribute("value") == "true") {
                                editorOnlyVisual = true;
                            }
                        }
                    }
                }
            } else {
                warnNoExtensions(".unit asset present but parses as neither XML nor scriptdata");
            }
        } else {
            warnNoExtensions(".unit asset not found in the mounted packages");
        }

        SceneAsset asset;
        asset.kind = SceneAssetKind::Unit;
        asset.sourcePath = modelPath;

        SceneAssetEntity entity;
        entity.id = hash;
        entity.position = position;
        entity.rotation = rotation;
        entity.slot = slot;
        entity.hasCharacterExtension = hasCharacterExtension;
        entity.visualSuppressed = editorOnlyVisual;
        entity.animationStateMachine = animStateMachineName;
        entity.root.position = position;
        entity.root.rotation = rotation;

        const uint64_t modelPathHash = modelPath.empty() ? pathHash : math::Hash64::hashString(modelPath, 0);
        auto fillBareMetadata = [&]() {
            std::string bareSeqFile, bareMaterials;
            if (const auto objData = pm->read(modelPathHash, math::Hash64::hashString("object", 0))) {
                if (const auto r = xml::createXmlReader(); r->loadBuffer(*objData)) {
                    if (const auto sm = r->root().child("sequence_manager"); sm.valid())
                        bareSeqFile = sm.attribute("file");
                    if (const auto d = r->root().child("diesel"); d.valid())
                        bareMaterials = d.attribute("materials");
                }
            }
            entity.sequenceManagerResource = bareSeqFile;
            entity.materialConfigResource = bareMaterials;
            // Legacy spawnBareUnit does not install the animation scope/model path.
            entity.animationStateMachine.clear();
            entity.animationDef.clear();
        };
        // Resolve through the neutral resource-path provider first (for example a built
        // resource from a mounted package layer), then fall back to raw .model bytes.
        std::optional<render::model::ModelAsset> model;
        if (!modelPath.empty())
            model = render::model::resolveModelAsset(modelPath, "model");
        if (!model) {
            if (const auto data = pm->read(modelPathHash, math::Hash64::hashString("model", 0)))
                model = render::model::decodeModelBytes(*data);
        }
        if (!model || model->models.empty()) {
            fillBareMetadata();
            asset.entities.push_back(std::move(entity));
            return asset;
        }
        entity.sourcePath = modelPath;

        // --- Node tree + lights ------------------------------------------------------------
        struct NodeSource {
            uint32_t sectionId;
            const render::model::Object3DData* object;
            const render::model::LightData* light;
        };
        std::vector<NodeSource> nodeSources;
        nodeSources.reserve(model->objects.size() + model->models.size() + model->lights.size());
        for (const auto& [sid, o] : model->objects) nodeSources.push_back({sid, &o, nullptr});
        for (const auto& [sid, m] : model->models) nodeSources.push_back({sid, &m.object3d, nullptr});
        for (const auto& [sid, l] : model->lights) nodeSources.push_back({sid, &l.object3d, &l});

        std::unordered_map<uint32_t, int32_t> nodeIndexBySection;
        std::unordered_map<uint32_t, uint64_t> nodeNameBySection;
        for (size_t i = 0; i < nodeSources.size(); ++i) {
            nodeIndexBySection[nodeSources[i].sectionId] = static_cast<int32_t>(i);
            nodeNameBySection[nodeSources[i].sectionId] = nodeSources[i].object->hashName;
        }
        for (size_t i = 0; i < nodeSources.size(); ++i) {
            const auto& src = nodeSources[i];
            const auto& o = *src.object;
            const auto& t = o.transform;
            const math::Vector3 row0(t[0], t[1], t[2]);
            const math::Vector3 row1(t[4], t[5], t[6]);
            const math::Vector3 row2(t[8], t[9], t[10]);
            const math::Vector3 pos(o.position[0], o.position[1], o.position[2]);
            const math::Quaternion rot(row0.normalize(), row1.normalize(), row2.normalize());
            SceneAssetNode node;
            node.name = Idstring(o.hashName);
            if (o.parentId != 0) {
                if (const auto it = nodeIndexBySection.find(o.parentId);
                    it != nodeIndexBySection.end())
                    node.parentIndex = it->second;
            }
            node.local.position = pos;
            node.local.rotation = rot;
            node.local.scale = math::Vector3(row0.length(), row1.length(), row2.length());
            node.visible = true;
            entity.nodes.push_back(node);

            if (!src.light) continue;
            const auto& ld = *src.light;
            SceneAssetLight light;
            light.node = node.name;
            light.kind = ld.kind == 2 ? SceneAssetLightKind::Spot : SceneAssetLightKind::Omni;
            light.enabled = ld.enable;
            light.color = math::Vector3(ld.color[0], ld.color[1], ld.color[2]);
            light.multiplier = ld.multiplier;
            light.nearRange = ld.nearRange;
            light.farRange = ld.farRange;
            constexpr float kRadToDeg = 57.2957795f;
            light.spotAngleStartDeg = ld.spotAngleStart * kRadToDeg;
            light.spotAngleEndDeg = ld.spotAngleEnd * kRadToDeg;
            light.specular = true;
            light.shadowCaster = false;
            entity.lights.push_back(light);
        }

        // Node path transforms in unit-root space (used for mesh fallback transforms).
        std::vector<math::Vector3> nodeWorldPos(entity.nodes.size());
        std::vector<math::Quaternion> nodeWorldRot(entity.nodes.size());
        std::vector<bool> nodeWorldDone(entity.nodes.size(), false);
        std::function<void(size_t)> solveNodeWorld = [&](size_t index) {
            if (nodeWorldDone[index]) return;
            nodeWorldDone[index] = true;
            const auto& node = entity.nodes[index];
            if (node.parentIndex < 0 || static_cast<size_t>(node.parentIndex) >= entity.nodes.size()) {
                nodeWorldPos[index] = node.local.position;
                nodeWorldRot[index] = node.local.rotation;
                return;
            }
            const size_t parent = static_cast<size_t>(node.parentIndex);
            solveNodeWorld(parent);
            nodeWorldPos[index] = nodeWorldPos[parent] + nodeWorldRot[parent].rotate(node.local.position);
            nodeWorldRot[index] = nodeWorldRot[parent] * node.local.rotation;
        };
        for (size_t i = 0; i < entity.nodes.size(); ++i) solveNodeWorld(i);

        // --- Skeleton bones ----------------------------------------------------------------
        {
            std::vector<uint32_t> boneParentSections;
            std::unordered_map<uint32_t, uint32_t> sectionToBoneIdx;
            for (const auto& [sectionId, obj] : model->objects) {
                SceneAssetBone bone;
                bone.name = Idstring(obj.hashName);
                std::memcpy(bone.localTransform.data(), obj.transform, sizeof(float) * 16);
                sectionToBoneIdx[sectionId] = static_cast<uint32_t>(entity.skeletonBones.size());
                boneParentSections.push_back(obj.parentId);
                entity.skeletonBones.push_back(bone);
            }
            for (const auto& [sectionId, modelSection] : model->models) {
                const auto& obj = modelSection.object3d;
                SceneAssetBone bone;
                bone.name = Idstring(obj.hashName);
                std::memcpy(bone.localTransform.data(), obj.transform, sizeof(float) * 16);
                sectionToBoneIdx[sectionId] = static_cast<uint32_t>(entity.skeletonBones.size());
                boneParentSections.push_back(obj.parentId);
                entity.skeletonBones.push_back(bone);
            }
            for (size_t i = 0; i < entity.skeletonBones.size(); ++i) {
                if (boneParentSections[i] == 0) continue;
                if (const auto it = sectionToBoneIdx.find(boneParentSections[i]);
                    it != sectionToBoneIdx.end())
                    entity.skeletonBones[i].parentIndex = static_cast<int32_t>(it->second);
            }
        }

        // --- .object metadata, groups, graphics, bodies, constraints -----------------------
        std::unordered_map<uint64_t, ResolvedMaterial> matByName;
        struct GfxInfo { bool shadowCaster = false; bool enabled = true; int lodGroup = -1; int lodIndex = 0; float maxDistance = 3.4e38f; };
        std::unordered_map<uint64_t, GfxInfo> gfxByNode;
        std::unordered_set<uint64_t> decalMeshNodes;
        std::unordered_set<uint64_t> collisionShapeNodes;
        std::unordered_set<uint64_t> occluderNodes;
        std::unordered_map<uint64_t, std::vector<uint64_t>> graphicGroups;
        std::unordered_map<uint64_t, std::string> graphicGroupNames;
        std::unordered_set<uint64_t> activeGraphicGroups;
        std::string materialsPath;
        std::string seqManagerFile;
        std::string orientationObjectName;
        std::unordered_map<uint64_t, std::vector<uint64_t>> animGroups;
        std::unordered_map<uint64_t, std::string> animGroupNames;
        std::vector<uint64_t> animGroupOrder;

        {
            const auto objData = pm->read(modelPathHash, math::Hash64::hashString("object", 0));
            if (objData) {
                const auto rootNode = xml::parseXmlOrBinary(*objData);
                if (rootNode.valid()) {
                    if (const auto d = rootNode.child("diesel"); d.valid()) {
                        materialsPath = d.attribute("materials");
                        orientationObjectName = d.attribute("orientation_object");
                    }
                    if (!orientationObjectName.empty()) entity.orientationNode = orientationObjectName;
                    if (const auto sm = rootNode.child("sequence_manager"); sm.valid())
                        seqManagerFile = sm.attribute("file");

                    if (const auto ad = rootNode.child("animation_def"); ad.valid()) {
                        const std::string adName = ad.attribute("name");
                        if (!adName.empty()) entity.animationDef = adName;
                    }

                    if (const auto animsNode = rootNode.child("animations"); animsNode.valid()) {
                        for (const auto& grp : animsNode) {
                            if (grp.name() != "animation_group") continue;
                            const std::string gname = grp.attribute("name");
                            if (gname.empty()) continue;
                            std::vector<uint64_t> objs;
                            for (const auto& o : grp) {
                                if (o.name() != "object") continue;
                                const std::string on = o.attribute("name");
                                if (on.empty()) continue;
                                if (o.hasAttribute("enabled") && o.attribute("enabled") == "false")
                                    continue;
                                objs.push_back(math::Hash64::hashString(on, 0));
                            }
                            const uint64_t groupHash = math::Hash64::hashString(gname, 0);
                            animGroups[groupHash] = std::move(objs);
                            animGroupNames[groupHash] = gname;
                            animGroupOrder.push_back(groupHash);
                        }
                    }

                    auto regObj = [&](const auto& o, int group) {
                        const std::string nm = o.attribute("name");
                        if (nm.empty()) return;
                        GfxInfo gi;
                        gi.lodGroup = group;
                        if (o.hasAttribute("lod")) {
                            gi.lodIndex = static_cast<int>(strtol(o.attribute("lod").c_str(), nullptr, 10));
                        } else {
                            const auto lodPos = nm.rfind("lod");
                            if (lodPos != std::string::npos) {
                                size_t digitsStart = lodPos + 3;
                                if (digitsStart < nm.size() && std::isdigit(static_cast<unsigned char>(nm[digitsStart])))
                                    gi.lodIndex = static_cast<int>(strtol(nm.c_str() + digitsStart, nullptr, 10));
                            }
                        }
                        if (o.hasAttribute("max_distance"))
                            gi.maxDistance = strtof(o.attribute("max_distance").c_str(), nullptr);
                        if (o.hasAttribute("shadow_caster") && o.attribute("shadow_caster") == "true")
                            gi.shadowCaster = true;
                        if (o.hasAttribute("enabled") && o.attribute("enabled") == "false")
                            gi.enabled = false;
                        gfxByNode[math::Hash64::hashString(nm, 0)] = gi;
                    };
                    auto regContainer = [&](const auto& container, int& nextLodGroup,
                                            std::vector<uint64_t>* members) {
                        auto note = [&](const auto& o) {
                            if (!members) return;
                            const std::string nm = o.attribute("name");
                            if (!nm.empty()) members->push_back(math::Hash64::hashString(nm, 0));
                        };
                        for (const auto& c : container) {
                            if (c.name() == "lod_object") {
                                const int group = nextLodGroup++;
                                for (const auto& o : c)
                                    if (o.name() == "object") { regObj(o, group); note(o); }
                            } else if (c.name() == "object") {
                                regObj(c, -1);
                                note(c);
                            }
                        }
                    };
                    if (const auto g = rootNode.child("graphics"); g.valid()) {
                        int nextLodGroup = 0;
                        regContainer(g, nextLodGroup, nullptr);
                        for (const auto& grp : g) {
                            if (grp.name() != "graphic_group") continue;
                            std::vector<uint64_t> members;
                            regContainer(grp, nextLodGroup, &members);
                            const std::string gname = grp.attribute("name");
                            const bool groupOff = grp.hasAttribute("enabled")
                                               && grp.attribute("enabled") == "false";
                            if (!gname.empty()) {
                                const uint64_t gh = math::Hash64::hashString(gname, 0);
                                if (!groupOff) activeGraphicGroups.insert(gh);
                                graphicGroups[gh] = std::move(members);
                                graphicGroupNames[gh] = gname;
                            }
                        }
                    }

                    if (const auto ds = rootNode.child("decal_surfaces"); ds.valid()) {
                        for (const auto& dm : ds) {
                            if (dm.name() != "decal_mesh") continue;
                            const std::string nm = dm.attribute("name");
                            if (nm.empty()) continue;
                            const uint64_t nh = math::Hash64::hashString(nm, 0);
                            if (!gfxByNode.contains(nh)) decalMeshNodes.insert(nh);
                        }
                    }
                    if (const auto oc = rootNode.child("occluders"); oc.valid()) {
                        for (const auto& o : oc) {
                            if (o.name() != "occluder") continue;
                            const std::string nm = o.attribute("name");
                            if (nm.empty()) continue;
                            const uint64_t nh = math::Hash64::hashString(nm, 0);
                            if (!gfxByNode.contains(nh)) occluderNodes.insert(nh);
                        }
                    }

                    auto object3dOf = [&](uint32_t sid) -> const render::model::Object3DData* {
                        if (const auto it = model->objects.find(sid); it != model->objects.end())
                            return &it->second;
                        if (const auto it = model->models.find(sid); it != model->models.end())
                            return &it->second.object3d;
                        return nullptr;
                    };
                    auto mul = [](const float* a, const float* b, float* out) {
                        for (int r = 0; r < 4; ++r)
                            for (int c = 0; c < 4; ++c)
                                out[r * 4 + c] = a[r * 4 + 0] * b[0 * 4 + c]
                                               + a[r * 4 + 1] * b[1 * 4 + c]
                                               + a[r * 4 + 2] * b[2 * 4 + c]
                                               + a[r * 4 + 3] * b[3 * 4 + c];
                    };
                    auto composeWorld = [&](uint32_t sid, float* out) -> bool {
                        const auto* o = object3dOf(sid);
                        if (!o) return false;
                        std::memcpy(out, o->transform, sizeof(float) * 16);
                        uint32_t p = o->parentId;
                        for (int guard = 0; p != 0 && guard < 64; ++guard) {
                            const auto* po = object3dOf(p);
                            if (!po) break;
                            float tmp[16];
                            mul(out, po->transform, tmp);
                            std::memcpy(out, tmp, sizeof(float) * 16);
                            p = po->parentId;
                        }
                        return true;
                    };
                    std::unordered_map<uint64_t, const render::model::ModelSectionData*> sectionByName;
                    for (const auto& [sid, sec] : model->models)
                        sectionByName[sec.object3d.hashName] = &sec;
                    std::unordered_map<uint64_t, uint32_t> sectionIdByName;
                    for (const auto& [sid, sec] : model->models)
                        sectionIdByName[sec.object3d.hashName] = sid;
                    for (const auto& [sid, o] : model->objects)
                        sectionIdByName[o.hashName] = sid;

                    if (const auto bodiesNode = rootNode.child("bodies"); bodiesNode.valid()) {
                        for (const auto& bd : bodiesNode) {
                            if (bd.name() != "body") continue;
                            const std::string bname = bd.attribute("name");
                            if (bname.empty()) continue;
                            const bool enabled = bd.attribute("enabled") != "false";
                            const std::string tmpl = bd.attribute("template");
                            const BodyTemplate* tp = nullptr;
                            if (const auto& tpls = physicsSettings().templates; !tmpl.empty())
                                if (const auto it = tpls.find(tmpl); it != tpls.end()) tp = &it->second;

                            auto splitHashes = [](const std::string& s) { return splitRayHashes(s); };
                            const auto boolProp = [&](const char* attr, int tval, bool fallback) {
                                if (bd.hasAttribute(attr)) return bd.attribute(attr) == "true";
                                if (tval != -1) return tval == 1;
                                return fallback;
                            };
                            const bool keyframed = boolProp("keyframed", tp ? tp->keyframed : -1, false);
                            const bool noCollision = boolProp("no_collision", tp ? tp->noCollision : -1, false);
                            const bool dynamic = !boolProp("ignore_static", tp ? tp->ignoreStatic : -1, true);
                            const bool editorBody = boolProp("editor_only", tp ? tp->editorOnly : -1, false);
                            const bool givesStanding = boolProp("give_standing_velocity",
                                                                tp ? tp->giveStandingVelocity : -1, false);
                            const bool takesMoverForce = boolProp("collision_force_from_mover",
                                                                  tp ? tp->collisionForceFromMover : -1, false);
                            const bool pushedByMover = boolProp("pushed_by_mover",
                                                                tp ? tp->pushedByMover : -1, false);
                            const bool moverCallback = bd.hasAttribute("mover")
                                                           ? bd.attribute("mover") == "callback"
                                                           : (tp ? tp->moverCallback : false);
                            const bool minorBody = boolProp("minor_body", tp ? tp->minorBody : -1, false);
                            const bool collidesWithWheels = boolProp("collides_with_wheels",
                                                                     tp ? tp->collidesWithWheels : -1, true);
                            const bool getStandingWeight = boolProp("get_standing_weight",
                                                                    tp ? tp->getStandingWeight : -1, false);
                            const bool sweepBody = boolProp("sweep", tp ? tp->sweep : -1, false);
                            const bool twoSided = boolProp("two_sided", tp ? tp->twoSided : -1, false);
                            const bool findable = boolProp("findable", tp ? tp->findable : -1, false);
                            const bool editable = boolProp("editable", tp ? tp->editable : -1, false);
                            const bool collidesWithCloth = boolProp("collides_with_cloth",
                                                                    tp ? tp->collidesWithCloth : -1, false);
                            const bool hardware = boolProp("hardware", tp ? tp->hardware : -1, false);
                            const bool synchronized = boolProp("synchronized", tp ? tp->synchronized : -1, true);
                            const auto floatProp = [&](const char* attr, float tval, float fallback) {
                                if (bd.hasAttribute(attr)) {
                                    try { return std::stof(bd.attribute(attr)); }
                                    catch (const std::exception&) { return fallback; }
                                }
                                return tval >= 0.f ? tval : fallback;
                            };
                            const auto intProp = [&](const char* attr, int tval, int fallback) {
                                if (bd.hasAttribute(attr)) {
                                    try { return std::stoi(bd.attribute(attr)); }
                                    catch (const std::exception&) { return fallback; }
                                }
                                return tval >= 0 ? tval : fallback;
                            };
                            const float windCoefficient = floatProp("wind_coefficient",
                                                                    tp ? tp->windCoefficient : -1.f, 0.f);
                            const float waterDensity = floatProp("water_density",
                                                                 tp ? tp->waterDensity : -1.f, 0.f);
                            const int collisionScriptFilter = intProp("collision_script_filter",
                                                                      tp ? tp->collisionScriptFilter : -1, -1);
                            const float collisionScriptFilterSpeed = floatProp(
                                "collision_script_filter",
                                tp ? tp->collisionScriptFilterSpeed : -1.f, -1.f);
                            const float collisionScriptQuietTime = floatProp(
                                "collision_script_quiet_time", tp ? tp->collisionScriptQuietTime : -1.f, 0.f);
                            const float kickVelocity = floatProp(
                                "kick_velocity", tp ? tp->kickVelocity : -1.f, 0.f);
                            int32_t collisionGroup = -1;
                            const bool hasCollisionGroups = bd.hasAttribute("collides_with");
                            if (bd.hasAttribute("collision_group")) {
                                try { collisionGroup = std::stoi(bd.attribute("collision_group")); }
                                catch (const std::exception&) { collisionGroup = -1; }
                            }
                            uint32_t collidesWithMask = 0xFFFFFFFFu;
                            if (bd.hasAttribute("collides_with")) {
                                collidesWithMask = 0;
                                const std::string s = bd.attribute("collides_with");
                                size_t i = 0;
                                while (i < s.size()) {
                                    while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) ++i;
                                    if (i >= s.size()) break;
                                    size_t j = i;
                                    while (j < s.size() && s[j] != ' ' && s[j] != '\t') ++j;
                                    try {
                                        const int g = std::stoi(s.substr(i, j - i));
                                        if (g >= 0 && g < 32) collidesWithMask |= 1u << g;
                                    } catch (const std::exception&) {}
                                    i = j;
                                }
                            }
                            bool collidesWithMover;
                            if (bd.hasAttribute("collides_with_mover"))
                                collidesWithMover = bd.attribute("collides_with_mover") != "false";
                            else if (tp && tp->collidesWithMover != -1)
                                collidesWithMover = tp->collidesWithMover == 1;
                            else
                                collidesWithMover = true;

                            std::string collisionClass = bd.attribute("collision_class");
                            if (collisionClass.empty() && tp) collisionClass = tp->collisionClass;

                            auto rayTypes = tp ? tp->addRay : std::vector<uint64_t>{};
                            auto removedRayTypes = tp ? tp->removeRay : std::vector<uint64_t>{};
                            const auto applyAdd = [&](uint64_t h) {
                                std::erase(removedRayTypes, h);
                                if (std::find(rayTypes.begin(), rayTypes.end(), h) == rayTypes.end())
                                    rayTypes.push_back(h);
                            };
                            const auto applyRemove = [&](uint64_t h) {
                                std::erase(rayTypes, h);
                                if (std::find(removedRayTypes.begin(), removedRayTypes.end(), h)
                                    == removedRayTypes.end())
                                    removedRayTypes.push_back(h);
                            };
                            for (const uint64_t h : splitHashes(bd.attribute("add_ray_type"))) applyAdd(h);
                            for (const uint64_t h : splitHashes(bd.attribute("ray_type"))) applyAdd(h);
                            for (const uint64_t h : splitHashes(bd.attribute("remove_ray_type"))) applyRemove(h);

                            struct ShapeDecl {
                                std::string name;
                                std::string collType;
                                float mass = 0.f;
                                float padding = 0.f;
                            };
                            std::vector<ShapeDecl> shapeDecls;
                            const std::string attachName = world::physicsBodyReferenceName(bd);
                            for (const auto& o : bd) {
                                if (o.name() != "object") continue;
                                if (o.hasAttribute("collision_type")) {
                                    ShapeDecl shape{o.attribute("name"), o.attribute("collision_type")};
                                    if (o.hasAttribute("mass")) {
                                        try { shape.mass = std::stof(o.attribute("mass")); }
                                        catch (const std::exception&) {}
                                    }
                                    if (o.hasAttribute("padding")) {
                                        try {
                                            const float padding = std::stof(o.attribute("padding"));
                                            if (std::isfinite(padding)) shape.padding = padding;
                                        } catch (const std::exception&) {}
                                    }
                                    if (!shape.name.empty()) {
                                        const uint64_t snh = math::Hash64::hashString(shape.name, 0);
                                        if (!gfxByNode.contains(snh)) collisionShapeNodes.insert(snh);
                                    }
                                    shapeDecls.push_back(std::move(shape));
                                }
                            }
                            if (shapeDecls.empty()) shapeDecls.push_back({});

                            SceneAssetCollider col;
                            col.name = Idstring(bname);
                            col.attachNode = attachName.empty() ? Idstring(uint64_t{0}) : Idstring(attachName);
                            col.hasAttachNode = !attachName.empty();
                            col.templateName = tmpl;
                            col.collisionClass = collisionClass;
                            col.collisionGroup = collisionGroup;
                            col.collidesWithMask = collidesWithMask;
                            col.hasCollisionGroups = hasCollisionGroups;
                            col.enabled = enabled;
                            col.keyframed = keyframed;
                            col.dynamic = dynamic;
                            col.noCollision = noCollision;
                            col.editorOnly = editorBody;
                            col.collidesWithMover = collidesWithMover;
                            col.rayTypes = rayTypes;
                            col.removedRayTypes = removedRayTypes;
                            auto bodyFloatAttr = [&](const char* attr) -> float {
                                if (!bd.hasAttribute(attr)) return -1.f;
                                try { return std::stof(bd.attribute(attr)); }
                                catch (const std::exception&) { return -1.f; }
                            };
                            col.friction = bodyFloatAttr("friction");
                            col.restitution = bodyFloatAttr("restitution");
                            col.linearDamping = bodyFloatAttr("lin_damping");
                            col.angularDamping = bodyFloatAttr("ang_damping");
                            col.givesStandingVelocity = givesStanding;
                            col.takesMoverForce = takesMoverForce;
                            col.pushedByMover = pushedByMover;
                            col.moverCallback = moverCallback;
                            col.kickVelocity = kickVelocity;
                            col.collisionScriptFilterSpeed = collisionScriptFilterSpeed;
                            col.sweep = sweepBody;
                            col.twoSided = twoSided;
                            col.collidesWithWheels = collidesWithWheels;
                            col.getStandingWeight = getStandingWeight;
                            col.minorBody = minorBody;
                            col.findable = findable;
                            col.editable = editable;
                            col.collidesWithCloth = collidesWithCloth;
                            col.hardware = hardware;
                            col.synchronized = synchronized;
                            col.collisionScriptFilter = collisionScriptFilter;
                            col.collisionScriptQuietTime = collisionScriptQuietTime;
                            col.windCoefficient = windCoefficient;
                            col.waterDensity = waterDensity;

                            for (const auto& sd : shapeDecls) {
                                const std::string& shapeName = sd.name;
                                const std::string& collType = sd.collType;
                                SceneAssetColliderShapeDesc sdsc;
                                sdsc.mass = sd.mass;
                                sdsc.geometryNode = shapeName.empty()
                                                        ? Idstring(uint64_t{0})
                                                        : Idstring(shapeName);
                                const bool noShape = collType == "none" || collType.empty();
                                if (noShape) {
                                    sdsc.shape = SceneAssetColliderShape::Unsupported;
                                    col.shapes.push_back(std::move(sdsc));
                                    continue;
                                }
                                const render::model::ModelSectionData* csec = nullptr;
                                math::Vector3 shapeScale(1.f, 1.f, 1.f);
                                bool shapeFlatUpright = true;
                                if (!shapeName.empty()) {
                                    const uint64_t shapeHash = math::Hash64::hashString(shapeName, 0);
                                    if (auto it = sectionByName.find(shapeHash); it != sectionByName.end())
                                        csec = it->second;
                                    if (const auto sit = sectionIdByName.find(shapeHash);
                                        sit != sectionIdByName.end()) {
                                        float w[16];
                                        if (composeWorld(sit->second, w)) {
                                            const math::Vector3 row0(w[0], w[1], w[2]);
                                            const math::Vector3 row1(w[4], w[5], w[6]);
                                            const math::Vector3 row2(w[8], w[9], w[10]);
                                            shapeScale = math::Vector3(row0.length(), row1.length(),
                                                                       row2.length());
                                            // A flat, unrotated box tile is kept at its authored
                                            // bounds: expanding adjacent floor tiles makes their
                                            // Jolt colliders overlap, and CharacterVirtual lifts the
                                            // capsule at every overlap. Tilted boxes (stair ramps)
                                            // and non-box primitives do get the global shell.
                                            shapeFlatUpright =
                                                row2.length() > 1e-5f &&
                                                std::fabs(row2.z) / row2.length() >= 0.999f;
                                        }
                                    }
                                }
                                const float collisionRadius = std::max(
                                    physicsSettings().defaults.collisionRadius, 0.f);
                                // Authored per-shape padding is relative to the 2.5 cm global
                                // shell (`padding="-2.5"` cancels it). Mesh shapes ignore it.
                                // Flat upright unpadded slabs (floor tiles / stair landings) expand
                                // only along their vertical axis: the top surface still gets the
                                // original +2.5 cm (so it matches a shelled tilted stair ramp),
                                // while adjacent tiles do not overlap horizontally and trigger
                                // Jolt CharacterVirtual's coplanar-seam lift.
                                const bool meshShapeType = collType == "mesh_mopp" || collType == "mesh";
                                const bool verticalOnlyShell =
                                    collType == "box" && sd.padding == 0.f && shapeFlatUpright;
                                const float shapeInflate =
                                    meshShapeType ? 0.f : sd.padding + collisionRadius;
                                float hx = 15.f, hy = 15.f, hz = 15.f;
                                math::Vector3 half(15.f, 15.f, 15.f);
                                math::Vector3 centre(0.f, 0.f, 0.f);
                                math::Vector3 localCentre(0.f, 0.f, 0.f);
                                float sphereRadius = collisionRadius;
                                if (csec) {
                                    // Padding and the global collision shell are signed/extra
                                    // distances in centimeters per side. Primitive half extents
                                    // are NOT multiplied by node scale in the original.
                                    half = (csec->boundsMax - csec->boundsMin) * 0.5f;
                                    localCentre = (csec->boundsMin + csec->boundsMax) * 0.5f;
                                    if (verticalOnlyShell) {
                                        hx = std::max(half.x, collisionRadius);
                                        hy = std::max(half.y, collisionRadius);
                                        hz = std::max(half.z + shapeInflate, collisionRadius);
                                    } else {
                                        hx = std::max(half.x + shapeInflate, collisionRadius);
                                        hy = std::max(half.y + shapeInflate, collisionRadius);
                                        hz = std::max(half.z + shapeInflate, collisionRadius);
                                    }
                                    sphereRadius = std::max(
                                        (csec->boundingRadius > 0.f ? csec->boundingRadius
                                                                    : half.length()) + shapeInflate,
                                        collisionRadius);
                                    centre = math::Vector3(localCentre.x * shapeScale.x,
                                                           localCentre.y * shapeScale.y,
                                                           localCentre.z * shapeScale.z);
                                }
                                const bool isConvex = collType == "convex";
                                const bool isMesh = collType == "mesh_mopp" || collType == "mesh";
                                const render::model::GeometryData* g = nullptr;
                                const render::model::TopologyData* topo = nullptr;
                                if ((isMesh || isConvex) && csec
                                    && model->passthroughs.contains(csec->passthroughGPId)) {
                                    const auto& [gid, tid] = model->passthroughs.at(csec->passthroughGPId);
                                    if (model->geometries.contains(gid) && model->topologies.contains(tid)) {
                                        const auto& candG = model->geometries.at(gid);
                                        const auto& candT = model->topologies.at(tid);
                                        if (!candG.positions.empty() && !candT.faces.empty()) {
                                            g = &candG;
                                            topo = &candT;
                                        }
                                    }
                                }
                                if ((isMesh || isConvex) && g && topo) {
                                    sdsc.shape = isConvex ? SceneAssetColliderShape::ConvexHull
                                                          : SceneAssetColliderShape::TriangleMesh;
                                    sdsc.geometryScale = shapeScale;
                                    sdsc.halfExtents = math::Vector3(hx, hy, hz);
                                    sdsc.center = centre;
                                    sdsc.geometry.vertexCount = g->vertexCount;
                                    if (isConvex) {
                                        // Original convex baking inflates every local vertex radially
                                        // from the bounds centre by padding + collision shell before
                                        // baking; mesh_mopp is exact and ignores both.
                                        sdsc.geometry.positions.reserve(g->positions.size());
                                        for (const auto& p : g->positions) {
                                            math::Vector3 dir = p - localCentre;
                                            const float len = dir.length();
                                            sdsc.geometry.positions.push_back(
                                                len > 1e-5f
                                                    ? p + dir * (shapeInflate / len)
                                                    : p);
                                        }
                                    } else {
                                        sdsc.geometry.positions = g->positions;
                                    }
                                    sdsc.geometry.normals = g->normals;
                                    sdsc.geometry.uvs = g->uvs;
                                    sdsc.geometry.binormals = g->binormals;
                                    sdsc.geometry.tangents = g->tangents;
                                    sdsc.geometry.blendIndices = g->blendIndices;
                                    sdsc.geometry.blendWeights = g->blendWeights;
                                    sdsc.geometry.hasBones = g->hasBones;
                                    // Render topology winding is inverted for Direct3D's
                                    // FrontCounterClockwise rasterizer state; Jolt collision meshes
                                    // expect outward CCW triangles. Swap b/c only for the collision
                                    // copy — never touch the render indices ShaderManager consumes.
                                    sdsc.topology.faces.reserve(topo->faces.size());
                                    for (const auto& f : topo->faces)
                                        sdsc.topology.faces.push_back({f.a, f.c, f.b});
                                } else if (collType == "sphere") {
                                    sdsc.shape = SceneAssetColliderShape::Sphere;
                                    sdsc.radius = sphereRadius;
                                    sdsc.halfExtents = math::Vector3(hx, hy, hz);
                                    sdsc.center = centre;
                                } else if (collType == "capsule") {
                                    const float ex[3] = {half.x, half.y, half.z};
                                    const int lng = (ex[0] >= ex[1] && ex[0] >= ex[2]) ? 0
                                                  : (ex[1] >= ex[2]) ? 1 : 2;
                                    const float minExtent = std::min(ex[0], std::min(ex[1], ex[2]));
                                    const float maxExtent = ex[lng];
                                    const float rr = std::max(minExtent + shapeInflate,
                                                              collisionRadius);
                                    const float hh = std::max(maxExtent - minExtent, 1.f);
                                    const math::Vector3 axis(lng == 0 ? 1.f : 0.f,
                                                             lng == 1 ? 1.f : 0.f,
                                                             lng == 2 ? 1.f : 0.f);
                                    sdsc.shape = SceneAssetColliderShape::Capsule;
                                    sdsc.radius = rr;
                                    sdsc.halfHeight = hh;
                                    sdsc.halfExtents = math::Vector3(hx, hy, hz);
                                    sdsc.center = centre;
                                    sdsc.rotation = math::Quaternion::vectorRotation(
                                        {0.f, 1.f, 0.f}, axis);
                                } else {
                                    sdsc.shape = SceneAssetColliderShape::Box;
                                    sdsc.halfExtents = math::Vector3(hx, hy, hz);
                                    sdsc.center = centre;
                                }
                                col.shapes.push_back(std::move(sdsc));
                            }
                            entity.colliders.push_back(std::move(col));
                        }
                    }

                    if (const auto constraintsNode = rootNode.child("constraints"); constraintsNode.valid()) {
                        const auto parseFloat = [](const std::string& s, float fallback) -> float {
                            try { return std::stof(s); }
                            catch (const std::exception&) { return fallback; }
                        };
                        const auto parseNodeRef = [](const std::string& v, uint64_t& nodeHash) {
                            const auto colon = v.find(':');
                            const std::string name = colon == std::string::npos ? v : v.substr(colon + 1);
                            if (!name.empty()) nodeHash = math::Hash64::hashString(name, 0);
                        };
                        const auto parseAxis = [&](const std::string& v, uint64_t& nodeHash, uint8_t& kind) {
                            if (v.rfind("xaxis:", 0) == 0) kind = 0;
                            else if (v.rfind("yaxis:", 0) == 0) kind = 1;
                            else if (v.rfind("zaxis:", 0) == 0) kind = 2;
                            parseNodeRef(v, nodeHash);
                        };
                        for (const auto& cn : constraintsNode) {
                            if (cn.name() != "constraint") continue;
                            const std::string ctype = cn.attribute("type");
                            const std::string cname = cn.attribute("name");
                            if (ctype.empty() || cname.empty()) continue;
                            SceneAssetConstraint desc;
                            desc.type = ctype;
                            desc.name = Idstring(cname);
                            desc.pivotNode = Idstring(uint64_t{0});
                            desc.twistAxisNode = Idstring(uint64_t{0});
                            desc.planeAxisNode = Idstring(uint64_t{0});
                            for (const auto& pmNode : cn) {
                                if (pmNode.name() != "param") continue;
                                if (pmNode.hasAttribute("body_a"))
                                    desc.bodyA = pmNode.attribute("body_a");
                                if (pmNode.hasAttribute("body_b"))
                                    desc.bodyB = pmNode.attribute("body_b");
                                if (pmNode.hasAttribute("pivot")) {
                                    uint64_t h = desc.pivotNode.raw_hash();
                                    parseNodeRef(pmNode.attribute("pivot"), h);
                                    desc.pivotNode = Idstring(h);
                                }
                                if (pmNode.hasAttribute("twist_axis")) {
                                    uint64_t h = desc.twistAxisNode.raw_hash();
                                    parseAxis(pmNode.attribute("twist_axis"), h, desc.twistAxisKind);
                                    desc.twistAxisNode = Idstring(h);
                                }
                                if (pmNode.hasAttribute("axis")) {
                                    uint64_t h = desc.twistAxisNode.raw_hash();
                                    parseAxis(pmNode.attribute("axis"), h, desc.twistAxisKind);
                                    desc.twistAxisNode = Idstring(h);
                                }
                                if (pmNode.hasAttribute("plane_axis")) {
                                    uint64_t h = desc.planeAxisNode.raw_hash();
                                    parseAxis(pmNode.attribute("plane_axis"), h, desc.planeAxisKind);
                                    desc.planeAxisNode = Idstring(h);
                                }
                                if (pmNode.hasAttribute("twist_min"))
                                    desc.twistMin = parseFloat(pmNode.attribute("twist_min"), desc.twistMin);
                                if (pmNode.hasAttribute("twist_max"))
                                    desc.twistMax = parseFloat(pmNode.attribute("twist_max"), desc.twistMax);
                                if (pmNode.hasAttribute("cone_y"))
                                    desc.coneY = parseFloat(pmNode.attribute("cone_y"), desc.coneY);
                                if (pmNode.hasAttribute("cone_z"))
                                    desc.coneZ = parseFloat(pmNode.attribute("cone_z"), desc.coneZ);
                                if (pmNode.hasAttribute("min_angle"))
                                    desc.minAngle = parseFloat(pmNode.attribute("min_angle"), desc.minAngle);
                                if (pmNode.hasAttribute("max_angle"))
                                    desc.maxAngle = parseFloat(pmNode.attribute("max_angle"), desc.maxAngle);
                                if (pmNode.hasAttribute("min_restitution"))
                                    desc.minRestitution = parseFloat(pmNode.attribute("min_restitution"), desc.minRestitution);
                                if (pmNode.hasAttribute("max_restitution"))
                                    desc.maxRestitution = parseFloat(pmNode.attribute("max_restitution"), desc.maxRestitution);
                                if (pmNode.hasAttribute("damping"))
                                    desc.damping = parseFloat(pmNode.attribute("damping"), desc.damping);
                                if (pmNode.hasAttribute("spring_constant"))
                                    desc.springConstant = parseFloat(pmNode.attribute("spring_constant"), desc.springConstant);
                                if (pmNode.hasAttribute("twist_freedom"))
                                    desc.twistFreedom = parseFloat(pmNode.attribute("twist_freedom"), desc.twistFreedom);
                                if (pmNode.hasAttribute("cone_freedom"))
                                    desc.coneFreedom = parseFloat(pmNode.attribute("cone_freedom"), desc.coneFreedom);
                                if (pmNode.hasAttribute("projection"))
                                    desc.projection = parseFloat(pmNode.attribute("projection"), desc.projection);
                            }
                            desc.enabled = cn.hasAttribute("enabled")
                                            && cn.attribute("enabled") == "true";
                            entity.constraints.push_back(std::move(desc));
                        }
                    }

                    entity.hasGraphics = !gfxByNode.empty();
                    if (!materialsPath.empty())
                        matByName = parseMaterialConfig(math::Hash64::hashString(materialsPath, 0));
                }
            }
        }

        entity.sequenceManagerResource = seqManagerFile;
        entity.materialConfigResource = materialsPath;

        // Seed per-node visibility from <graphics> (also covers geometry-less locators).
        for (auto& node : entity.nodes) {
            if (const auto it = gfxByNode.find(node.name.raw_hash()); it != gfxByNode.end())
                node.visible = it->second.enabled;
        }

        // Named group descriptors.
        for (const auto& [gh, members] : graphicGroups) {
            SceneAssetGraphicGroup grp;
            if (const auto nit = graphicGroupNames.find(gh); nit != graphicGroupNames.end())
                grp.name = Idstring(nit->second);
            else
                grp.name = Idstring(gh);
            grp.enabled = activeGraphicGroups.count(gh) != 0;
            grp.nodes.reserve(members.size());
            for (const uint64_t m : members) grp.nodes.push_back(Idstring(m));
            entity.graphicGroups.push_back(std::move(grp));
        }
        for (const uint64_t gh : animGroupOrder) {
            const auto mit = animGroups.find(gh);
            if (mit == animGroups.end()) continue;
            SceneAssetAnimationGroup grp;
            if (const auto nit = animGroupNames.find(gh); nit != animGroupNames.end())
                grp.name = Idstring(nit->second);
            else
                grp.name = Idstring(gh);
            grp.nodes.reserve(mit->second.size());
            for (const uint64_t m : mit->second) grp.nodes.push_back(Idstring(m));
            entity.animationGroups.push_back(std::move(grp));
        }

        // Embedded object animation tracks (the <animation_group> mechanism).
        if (!animGroups.empty()) {
            auto collectObjectAnims = [&](const render::model::Object3DData& o) {
                if (o.animSectionIds.empty()) return;
                animation::Track posTrack;
                animation::Track rotTrack;
                for (const uint32_t trackId : o.animSectionIds) {
                    const auto tit = model->animTracks.find(trackId);
                    if (tit == model->animTracks.end()) continue;
                    if (!tit->second.rotationKeys.empty()) rotTrack = tit->second;
                    else if (!tit->second.positionKeys.empty()) posTrack = tit->second;
                }
                if (!posTrack.positionKeys.empty() || !rotTrack.rotationKeys.empty()) {
                    SceneAssetObjectAnimation desc;
                    desc.node = Idstring(o.hashName);
                    desc.position = std::move(posTrack);
                    desc.rotation = std::move(rotTrack);
                    entity.objectAnimations.push_back(std::move(desc));
                }
            };
            for (const auto& [sid, o] : model->objects) collectObjectAnims(o);
            for (const auto& [sid, m] : model->models) collectObjectAnims(m.object3d);
        }

        // The legacy mesh fallback transform is measured from the pre-shift request rotation
        // (invUnitRot = rotation.inverse()), while node positions/rotations are expressed in
        // the orientation-shifted root frame. The composition inv(rotation) * shiftedRootRot is
        // exactly the inverse of the orientation node's path rotation.
        math::Quaternion meshLocalCompensation;
        if (!orientationObjectName.empty()) {
            const uint64_t orientationHash = math::Hash64::hashString(orientationObjectName, 0);
            for (size_t i = 0; i < entity.nodes.size(); ++i) {
                if (entity.nodes[i].name.raw_hash() == orientationHash) {
                    meshLocalCompensation = nodeWorldRot[i].inverse();
                    break;
                }
            }
        }

        // --- Render meshes ------------------------------------------------------------------
        for (const auto& [sectionId, modelSection] : model->models) {
            const auto& obj = modelSection.object3d;
            if (entity.hasGraphics && !gfxByNode.contains(obj.hashName)) continue;
            if (decalMeshNodes.contains(obj.hashName)) continue;
            if (collisionShapeNodes.contains(obj.hashName)) continue;
            if (occluderNodes.contains(obj.hashName)) continue;
            auto& t = obj.transform;
            const math::Vector3 scale(
                math::Vector3(t[0], t[1], t[2]).length(),
                math::Vector3(t[4], t[5], t[6]).length(),
                math::Vector3(t[8], t[9], t[10]).length());

            SceneAssetMesh mesh;
            mesh.node = Idstring(obj.hashName);
            mesh.resource = modelPath;
            mesh.sectionIndex = sectionId;
            if (modelSection.skinbonesId != 0) {
                mesh.local.position = math::Vector3(0.f, 0.f, 0.f);
                mesh.local.rotation = math::Quaternion();
                mesh.local.scale = math::Vector3(1.f, 1.f, 1.f);
            } else if (const auto nit = nodeIndexBySection.find(sectionId);
                       nit != nodeIndexBySection.end() &&
                       static_cast<size_t>(nit->second) < entity.nodes.size()) {
                const size_t idx = static_cast<size_t>(nit->second);
                mesh.local.position = meshLocalCompensation.rotate(nodeWorldPos[idx]);
                mesh.local.rotation = meshLocalCompensation * nodeWorldRot[idx];
                mesh.local.scale = scale;
            } else {
                mesh.local.position = math::Vector3(obj.position[0], obj.position[1], obj.position[2]);
                mesh.local.rotation = math::Quaternion(
                    math::Vector3(t[0], t[1], t[2]).normalize(),
                    math::Vector3(t[4], t[5], t[6]).normalize(),
                    math::Vector3(t[8], t[9], t[10]).normalize());
                mesh.local.scale = scale;
            }
            mesh.linkNode = entity.hasGraphics;
            if (const auto git = gfxByNode.find(obj.hashName); git != gfxByNode.end()) {
                mesh.enabled = git->second.enabled;
                mesh.shadowCaster = git->second.shadowCaster;
                mesh.lodGroup = git->second.lodGroup;
                mesh.lodIndex = git->second.lodIndex;
                mesh.maxDistance = git->second.maxDistance;
            }

            if (const auto pit = model->passthroughs.find(modelSection.passthroughGPId);
                pit != model->passthroughs.end()) {
                const auto& [geometryId, topologyId] = pit->second;
                const auto git2 = model->geometries.find(geometryId);
                const auto tit2 = model->topologies.find(topologyId);
                if (git2 != model->geometries.end() && tit2 != model->topologies.end()) {
                    const auto& g = git2->second;
                    const auto& topologyData = tit2->second;
                    mesh.geometry.vertexCount = g.vertexCount;
                    mesh.geometry.positions = g.positions;
                    mesh.geometry.normals = g.normals;
                    mesh.geometry.uvs = g.uvs;
                    mesh.geometry.binormals = g.binormals;
                    mesh.geometry.tangents = g.tangents;
                    mesh.geometry.blendIndices = g.blendIndices;
                    mesh.geometry.blendWeights = g.blendWeights;
                    mesh.geometry.hasBones = g.hasBones;
                    mesh.topology.faces.reserve(topologyData.faces.size());
                    for (const auto& f : topologyData.faces)
                        mesh.topology.faces.push_back({f.a, f.b, f.c});
                }
            }
            for (const auto& ra : modelSection.renderAtoms) {
                SceneAssetRenderAtom out;
                out.baseVertex = ra.baseVertex;
                out.triangleCount = ra.triangleCount;
                out.baseIndex = ra.baseIndex;
                out.geometrySliceLength = ra.geometrySliceLength;
                out.materialId = ra.materialId;
                mesh.renderAtoms.push_back(out);
            }
            const auto atomMats = resolveAtomMaterials(*model, modelSection, matByName);
            mesh.atomMaterials.reserve(atomMats.size());
            for (const auto& rm : atomMats) {
                SceneAssetMaterial mat;
                mat.name = Idstring(rm.nameHash);
                mat.templateHash = rm.templateHash;
                mat.textures = rm.textures;
                mat.intensity = rm.intensity;
                mat.alphaRef = rm.alphaRef;
                mat.colorPass = rm.colorPass;
                mesh.atomMaterials.push_back(std::move(mat));
            }
            if (modelSection.skinbonesId != 0) {
                const auto sit = model->skinBones.find(modelSection.skinbonesId);
                if (sit != model->skinBones.end()) {
                    const auto& sb = sit->second;
                    mesh.skin.active = true;
                    if (const auto nit = nodeNameBySection.find(sb.rootObjectId);
                        nit != nodeNameBySection.end())
                        mesh.skin.rootBoneNode = Idstring(nit->second);
                    else
                        mesh.skin.rootBoneNode = Idstring(uint64_t{0});
                    mesh.skin.boneNodes.reserve(sb.boneObjectIds.size());
                    for (const uint32_t boneId : sb.boneObjectIds) {
                        if (const auto nit = nodeNameBySection.find(boneId);
                            nit != nodeNameBySection.end())
                            mesh.skin.boneNodes.push_back(Idstring(nit->second));
                        else
                            mesh.skin.boneNodes.push_back(Idstring(uint64_t{0}));
                    }
                    mesh.skin.inverseBindPoses.reserve(sb.inverseBindPoses.size());
                    for (const auto& pose : sb.inverseBindPoses) {
                        std::array<float, 16> out{};
                        for (size_t i = 0; i < 16; ++i) out[i] = pose.m[i];
                        mesh.skin.inverseBindPoses.push_back(out);
                    }
                    for (size_t i = 0; i < 16; ++i)
                        mesh.skin.globalSkinTransform[i] = sb.globalSkinTransform.m[i];
                    mesh.skin.boneMappings = sb.boneMappings;
                    mesh.skin.skinBlend = sb.skinBlend;
                }
            }
            entity.meshes.push_back(std::move(mesh));
        }

        asset.entities.push_back(std::move(entity));
        return asset;
    }

    std::optional<SceneAsset> loadDieselSceneAsset(const Scene& scene, const std::string& path, bool b) {
        (void)scene;
        (void)b;
        printf("[World] load('%s')\n", path.c_str());
        auto pm = manager::PackageManager::instance();

        const uint64_t pathHash = math::Hash64::hashString(path, 0);
        const uint64_t extHash = math::Hash64::hashString("scene", 0);

        const auto bytes = pm->read(pathHash, extHash);
        if (!bytes) { printf("[World] load: scene not found\n"); return std::nullopt; }

        const auto reader = xml::createXmlReader();
        if (!reader->loadBuffer(*bytes)) { printf("[World] load: XML parse failed\n"); return std::nullopt; }

        const auto loadScene = reader->root().child("load_scene");
        const auto sceneFile = loadScene.attribute("file");
        printf("[World] load: sceneFile='%s'\n", sceneFile.c_str());

        std::unordered_set<uint64_t> disabledObjects;
        for (const auto &o : loadScene) {
            if (o.name() == "object" && o.attribute("enabled") == "false") {
                const std::string nm = o.attribute("name");
                if (!nm.empty()) disabledObjects.insert(math::Hash64::hashString(nm, 0));
            }
        }

        // Neutral resource-path provider first, raw Diesel bytes fallback.
        std::optional<render::model::ModelAsset> model;
        if (!sceneFile.empty())
            model = render::model::resolveModelAsset(sceneFile, "model");
        if (!model) {
            const auto sceneData = pm->read(
                math::Hash64::hashString(sceneFile, 0),
                math::Hash64::hashString("model", 0));
            if (!sceneData) { printf("[World] load: model not found\n"); return std::nullopt; }
            model = render::model::decodeModelBytes(sceneData.value());
            if (!model) { printf("[World] load: model decode failed\n"); return std::nullopt; }
        }

        printf("[World] load: models=%zu objects=%zu\n", model->models.size(), model->objects.size());

        std::unordered_map<uint64_t, ResolvedMaterial> matByName;
        std::unordered_set<uint64_t> decalMeshNodes;
        std::unordered_set<uint64_t> collisionShapeNodes;
        std::unordered_set<uint64_t> occluderNodes;
        if (const auto objData = pm->read(math::Hash64::hashString(sceneFile, 0),
                                          math::Hash64::hashString("object", 0))) {
            if (const auto r = xml::createXmlReader(); r->loadBuffer(*objData)) {
                if (const auto d = r->root().child("diesel"); d.valid())
                    if (const std::string mp = d.attribute("materials"); !mp.empty())
                        matByName = parseMaterialConfig(math::Hash64::hashString(mp, 0));
                if (const auto ds = r->root().child("decal_surfaces"); ds.valid())
                    for (const auto &dm : ds) {
                        if (dm.name() != "decal_mesh") continue;
                        const std::string nm = dm.attribute("name");
                        if (!nm.empty()) decalMeshNodes.insert(math::Hash64::hashString(nm, 0));
                    }
                if (const auto bodiesNode = r->root().child("bodies"); bodiesNode.valid())
                    for (const auto &bd : bodiesNode) {
                        if (bd.name() != "body") continue;
                        for (const auto &o : bd) {
                            if (o.name() != "object" || !o.hasAttribute("collision_type")) continue;
                            const std::string nm = o.attribute("name");
                            if (!nm.empty()) collisionShapeNodes.insert(math::Hash64::hashString(nm, 0));
                        }
                    }
                if (const auto oc = r->root().child("occluders"); oc.valid())
                    for (const auto &o : oc) {
                        if (o.name() != "occluder") continue;
                        const std::string nm = o.attribute("name");
                        if (!nm.empty()) occluderNodes.insert(math::Hash64::hashString(nm, 0));
                    }
            }
        }

        SceneAsset asset;
        asset.kind = SceneAssetKind::Scene;
        asset.sourcePath = path;

        // Scene root entity: node tree + light descriptors. The neutral apply path mirrors
        // buildObject3DTree and registers these nodes into Scene::getObject().
        SceneAssetEntity sceneEntity;
        sceneEntity.id = Idstring(uint64_t{0});
        sceneEntity.sourcePath = sceneFile;
        struct NodeSource {
            uint32_t sectionId;
            const render::model::Object3DData* object;
            const render::model::LightData* light;
        };
        std::vector<NodeSource> nodeSources;
        nodeSources.reserve(model->objects.size() + model->models.size() + model->lights.size());
        for (const auto &[sid, o] : model->objects) nodeSources.push_back({sid, &o, nullptr});
        for (const auto &[sid, m] : model->models) nodeSources.push_back({sid, &m.object3d, nullptr});
        for (const auto &[sid, l] : model->lights) nodeSources.push_back({sid, &l.object3d, &l});
        std::unordered_map<uint32_t, int32_t> nodeIndexBySection;
        for (size_t i = 0; i < nodeSources.size(); ++i)
            nodeIndexBySection[nodeSources[i].sectionId] = static_cast<int32_t>(i);

        auto nodeTransform = [](const render::model::Object3DData &o) {
            auto &t = o.transform;
            return std::pair{
                math::Vector3(o.position[0], o.position[1], o.position[2]),
                math::Quaternion(
                    math::Vector3(t[0], t[1], t[2]).normalize(),
                    math::Vector3(t[4], t[5], t[6]).normalize(),
                    math::Vector3(t[8], t[9], t[10]).normalize())
            };
        };

        for (const auto &src : nodeSources) {
            const auto &o = *src.object;
            const auto [pos, rot] = nodeTransform(o);
            SceneAssetNode node;
            node.name = Idstring(o.hashName);
            if (o.parentId != 0) {
                if (const auto it = nodeIndexBySection.find(o.parentId);
                    it != nodeIndexBySection.end())
                    node.parentIndex = it->second;
            }
            node.local.position = pos;
            node.local.rotation = rot;
            const auto &t = o.transform;
            node.local.scale = math::Vector3(
                math::Vector3(t[0], t[1], t[2]).length(),
                math::Vector3(t[4], t[5], t[6]).length(),
                math::Vector3(t[8], t[9], t[10]).length());
            node.visible = true;
            sceneEntity.nodes.push_back(node);

            if (!src.light) continue;
            const auto &ld = *src.light;
            SceneAssetLight light;
            light.node = node.name;
            light.kind = ld.kind == 2 ? SceneAssetLightKind::Spot : SceneAssetLightKind::Omni;
            light.enabled = ld.enable;
            light.color = math::Vector3(ld.color[0], ld.color[1], ld.color[2]);
            light.multiplier = ld.multiplier;
            light.nearRange = ld.nearRange;
            light.farRange = ld.farRange;
            constexpr float kRadToDeg = 57.2957795f;
            light.spotAngleStartDeg = ld.spotAngleStart * kRadToDeg;
            light.spotAngleEndDeg = ld.spotAngleEnd * kRadToDeg;
            light.specular = true;
            light.shadowCaster = false;
            sceneEntity.lights.push_back(light);
        }
        asset.entities.push_back(std::move(sceneEntity));

        for (const auto &[sectionId, modelSection] : model->models) {
            if (modelSection.boundingRadius > 200000.f) continue;
            if (disabledObjects.contains(modelSection.object3d.hashName)) continue;
            if (decalMeshNodes.contains(modelSection.object3d.hashName)) continue;
            if (collisionShapeNodes.contains(modelSection.object3d.hashName)) continue;
            if (occluderNodes.contains(modelSection.object3d.hashName)) continue;
            const auto &obj = modelSection.object3d;
            const math::Vector3 pos(obj.position[0], obj.position[1], obj.position[2]);
            const auto &t = obj.transform;
            const math::Vector3 row0(t[0], t[1], t[2]);
            const math::Vector3 row1(t[4], t[5], t[6]);
            const math::Vector3 row2(t[8], t[9], t[10]);
            const math::Vector3 scale(row0.length(), row1.length(), row2.length());
            const math::Quaternion rot(row0.normalize(), row1.normalize(), row2.normalize());

            SceneAssetEntity entity;
            entity.id = Idstring(obj.hashName);
            entity.sourcePath = sceneFile;
            entity.position = pos;
            entity.rotation = rot;

            SceneAssetMesh mesh;
            mesh.resource = sceneFile;
            mesh.sectionIndex = sectionId;
            mesh.local.scale = scale;

            if (const auto pit = model->passthroughs.find(modelSection.passthroughGPId);
                pit != model->passthroughs.end()) {
                const auto &[geometryId, topologyId] = pit->second;
                const auto git = model->geometries.find(geometryId);
                const auto tit = model->topologies.find(topologyId);
                if (git != model->geometries.end() && tit != model->topologies.end()) {
                    const auto &g = git->second;
                    const auto &topo = tit->second;
                    mesh.geometry.vertexCount = g.vertexCount;
                    mesh.geometry.positions = g.positions;
                    mesh.geometry.normals = g.normals;
                    mesh.geometry.uvs = g.uvs;
                    mesh.geometry.binormals = g.binormals;
                    mesh.geometry.tangents = g.tangents;
                    mesh.geometry.blendIndices = g.blendIndices;
                    mesh.geometry.blendWeights = g.blendWeights;
                    mesh.geometry.hasBones = g.hasBones;
                    mesh.topology.faces.reserve(topo.faces.size());
                    for (const auto &f : topo.faces)
                        mesh.topology.faces.push_back({f.a, f.b, f.c});
                }
            }
            for (const auto &ra : modelSection.renderAtoms) {
                SceneAssetRenderAtom out;
                out.baseVertex = ra.baseVertex;
                out.triangleCount = ra.triangleCount;
                out.baseIndex = ra.baseIndex;
                out.geometrySliceLength = ra.geometrySliceLength;
                out.materialId = ra.materialId;
                mesh.renderAtoms.push_back(out);
            }
            const auto atomMats = resolveAtomMaterials(*model, modelSection, matByName);
            mesh.atomMaterials.reserve(atomMats.size());
            for (const auto &rm : atomMats) {
                SceneAssetMaterial mat;
                mat.name = Idstring(rm.nameHash);
                mat.templateHash = rm.templateHash;
                mat.textures = rm.textures;
                mat.intensity = rm.intensity;
                mat.alphaRef = rm.alphaRef;
                mat.colorPass = rm.colorPass;
                mesh.atomMaterials.push_back(std::move(mat));
            }

            entity.meshes.push_back(std::move(mesh));
            asset.entities.push_back(std::move(entity));
        }

        return asset;
    }
}
