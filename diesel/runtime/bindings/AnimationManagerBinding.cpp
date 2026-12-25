#include "AnimationManagerBinding.hpp"
#include "render/Animation.hpp"
#include "render/Skeleton.hpp"
#include "core/Manager/PackageManager.hpp"
#include "core/Math/Hash64.hpp"
#include <memory>
#include <unordered_map>

namespace scripting::bindings {

    struct AnimInstance {
        std::shared_ptr<render::AnimationClip> clip;
        render::AnimationPlayer player;
        float speed = 1.f;
        bool loop = true;
    };

    static std::unordered_map<int, std::shared_ptr<AnimInstance>> s_instances;
    static int s_nextId = 1;

    void registerAnimationManager(sol::state_view& lua) {
        sol::table am = lua.create_named_table("AnimationManager");

        am["set_anim_cache_size"] = [](sol::variadic_args) {};

        am["preload_anim"] = [](sol::variadic_args) {};

        am["animation_set"] = [](sol::this_state ts, sol::variadic_args args) -> sol::table {
            sol::state_view l(ts);
            sol::table set = l.create_table();

            set["animation_total_duration"] = [args](sol::this_state ts2) -> float {
                sol::state_view l2(ts2);
                if (args.size() > 0) {
                    int id = args.get<int>(0);
                    auto it = s_instances.find(id);
                    if (it != s_instances.end() && it->second->clip)
                        return it->second->clip->duration;
                }
                return 0.f;
            };

            return set;
        };

        am["animatable_set_bones"] = [](sol::this_state ts, sol::variadic_args) -> sol::table {
            return sol::state_view(ts).create_table();
        };

        am["load"] = [](sol::this_state ts, const std::string& path) -> int {
            auto* pm = core::manager::PackageManager::instance();
            uint64_t pathHash = core::math::Hash64::hashString(path, 0);
            uint64_t extHash = core::math::Hash64::hashString("animation", 0);
            auto bytes = pm->read(pathHash, extHash);
            if (!bytes || bytes->empty()) return 0;

            auto clip = render::parseAnimation(std::span<const uint8_t>(bytes->data(), bytes->size()));
            if (!clip) return 0;

            auto inst = std::make_shared<AnimInstance>();
            inst->clip = std::make_shared<render::AnimationClip>(std::move(*clip));
            int id = s_nextId++;
            s_instances[id] = inst;
            return id;
        };

        am["play"] = [](int id, float speed) {
            auto it = s_instances.find(id);
            if (it != s_instances.end()) {
                it->second->player.play(it->second->clip.get());
                it->second->speed = speed;
            }
        };

        am["stop"] = [](int id) {
            auto it = s_instances.find(id);
            if (it != s_instances.end())
                it->second->player.stop();
        };

        am["update"] = [](int id, float dt) {
            auto it = s_instances.find(id);
            if (it != s_instances.end())
                it->second->player.update(dt * it->second->speed);
        };

        am["evaluate"] = [](sol::this_state ts, int id) -> sol::table {
            sol::state_view l(ts);
            sol::table result = l.create_table();
            auto it = s_instances.find(id);
            if (it == s_instances.end() || !it->second->clip) return result;

            auto& player = it->second->player;
            auto& clip = it->second->clip;

            for (auto& track : clip->tracks) {
                sol::table boneResult = l.create_table();
                if (!track.positionKeys.empty()) {
                    int ki = 0;
                    float time = player.currentTime;
                    for (int i = 0; i < static_cast<int>(track.positionKeys.size()) - 1; i++) {
                        if (time < track.positionKeys[i + 1].time) { ki = i; break; }
                    }
                    boneResult["x"] = track.positionKeys[ki].x;
                    boneResult["y"] = track.positionKeys[ki].y;
                    boneResult["z"] = track.positionKeys[ki].z;
                }
                if (!track.rotationKeys.empty()) {
                    int ki = 0;
                    float time = player.currentTime;
                    for (int i = 0; i < static_cast<int>(track.rotationKeys.size()) - 1; i++) {
                        if (time < track.rotationKeys[i + 1].time) { ki = i; break; }
                    }
                    boneResult["qx"] = track.rotationKeys[ki].x;
                    boneResult["qy"] = track.rotationKeys[ki].y;
                    boneResult["qz"] = track.rotationKeys[ki].z;
                    boneResult["qw"] = track.rotationKeys[ki].w;
                }
                result[std::to_string(track.boneNameHash)] = boneResult;
            }
            return result;
        };
    }
}
