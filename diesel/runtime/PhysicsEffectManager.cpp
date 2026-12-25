#include "diesel/runtime/PhysicsEffectManager.hpp"
#include "diesel/formats/PhysicEffectResource.hpp"

#include "core/Manager/PackageManager.hpp"
#include "core/Math/Hash64.hpp"
#include "physics/PhysicsWorld.hpp"
#include "world/OrientationTransform.hpp"
#include "world/GameObject.hpp"
#include "world/ObjectMembership.hpp"

#include <algorithm>
#include <cmath>
#include <unordered_map>

namespace diesel::physics_effect {
    namespace {
        struct ActiveAction {
            int bindingIndex = -1;
            int actionIndex = -1;
            double startTime = 0.0;
            double nextApply = 0.0;
            float duration = 0.f;
            bool hasDuration = false;
            bool finished = false;
            bool appliedOnce = false;
        };

        struct PendingBinding {
            int bindingIndex = -1;
            double activateTime = 0.0;
        };

        struct ActiveEffect {
            uint64_t id = 0;
            std::shared_ptr<const Resource> resource;
            PrimaryTarget primary;
            std::weak_ptr<GameObject> forcedUnit;
            std::vector<ParamValue> params;
            double startTime = 0.0;
            float resourceDuration = 0.f;
            bool hasResourceDuration = false;
            std::vector<PendingBinding> pending;
            std::vector<ActiveAction> active;
        };

        struct Manager {
            uint64_t nextId = 1;
            std::vector<ActiveEffect> effects;
            std::unordered_map<uint64_t, std::shared_ptr<const Resource>> resources;
        };

        Manager& manager() {
            static Manager m;
            return m;
        }

        std::weak_ptr<GameObject> unitHandle(GameObject* u) {
            return u ? u->weak_from_this() : std::weak_ptr<GameObject>{};
        }

        bool dynamicBody(uint32_t bodyId) {
            auto& phys = physics::PhysicsWorld::instance();
            if (!phys.ready() || bodyId == physics::INVALID_BODY) return false;
            if (phys.getBodyMotionType(bodyId) != physics::MotionType::Dynamic) return false;
            if (!phys.isBodyActive(bodyId)) return false;
            if (GameObject* u = GameObject::byBody(bodyId)) {
                if (!GameObject::isLive(u)) return false;
                if (!u->isEnabled()) return false;
                if (const auto* rec = u->bodyById(bodyId))
                    if (!rec->enabled || rec->keyframed) return false;
            }
            return true;
        }

        struct SourceXf {
            core::math::Vector3 position;
            core::math::Vector3 right{1.f, 0.f, 0.f};
            core::math::Vector3 forward{0.f, 1.f, 0.f};
            core::math::Vector3 up{0.f, 0.f, 1.f};
        };

        SourceXf sourceXf(const PrimaryTarget& p) {
            SourceXf s;
            if (p.kind == PrimaryTarget::Kind::Point) {
                s.position = p.position;
                return s;
            }
            if (p.kind == PrimaryTarget::Kind::Body) {
                core::math::Vector3 pos;
                core::math::Quaternion rot;
                physics::PhysicsWorld::instance().getBodyTransform(p.bodyId, pos, rot);
                s.position = pos;
                s.right = rot.xAxis();
                s.forward = rot.yAxis();
                s.up = rot.zAxis();
                return s;
            }
            if (const auto u = p.unit.lock(); u && GameObject::isLive(u.get())) {
                const core::math::Vector3 pos = u->getPosition();
                const core::math::Quaternion rot = u->getRotation();
                s.position = world::orientationWorldPosition(*u, u->orientationObject());
                const core::math::Quaternion orot = world::orientationWorldRotation(*u, u->orientationObject());
                (void)pos; (void)rot;
                s.right = orot.xAxis();
                s.forward = orot.yAxis();
                s.up = orot.zAxis();
            }
            return s;
        }

        core::math::Vector3 paramValue(const ParamValue& p) {
            switch (p.kind) {
                case ParamValue::Kind::Scalar:
                case ParamValue::Kind::Vector: return p.vector;
                case ParamValue::Kind::Body: {
                    core::math::Vector3 pos;
                    core::math::Quaternion rot;
                    if (p.bodyId != physics::INVALID_BODY)
                        physics::PhysicsWorld::instance().getBodyTransform(p.bodyId, pos, rot);
                    return pos;
                }
                case ParamValue::Kind::Unit:
                    if (const auto u = p.unitRef.lock(); u && GameObject::isLive(u.get()))
                        return world::orientationWorldPosition(*u, u->orientationObject());
                    return {};
            }
            return {};
        }

        EvalContext makeContext(const ActiveEffect& eff, const SourceXf& src,
                                const core::math::Vector3* targetPos, uint32_t bodyId,
                                float t) {
            EvalContext c;
            for (size_t i = 0; i < 5; ++i)
                c.params[i] = i < eff.params.size() ? paramValue(eff.params[i])
                                                    : core::math::Vector3();
            c.source = src.position;
            c.sourceRight = src.right;
            c.sourceForward = src.forward;
            c.sourceUp = src.up;
            c.target = targetPos ? *targetPos : src.position;
            c.unitRight = src.right;
            c.unitForward = src.forward;
            c.unitUp = src.up;
            c.t = t;
            if (bodyId != physics::INVALID_BODY) {
                auto& phys = physics::PhysicsWorld::instance();
                core::math::Vector3 p;
                core::math::Quaternion q;
                phys.getBodyTransform(bodyId, p, q);
                c.unitRight = q.xAxis();
                c.unitForward = q.yAxis();
                c.unitUp = q.zAxis();
                c.velocity = phys.getBodyLinearVelocity(bodyId);
                c.mass = phys.getBodyMass(bodyId);
            }
            return c;
        }

        std::vector<uint32_t> collectBodies(const ActiveEffect& eff, const BindingDef& b,
                                            const EvalContext& baseCtx) {
            std::vector<uint32_t> out;
            auto addUnitBodies = [&](GameObject* u) {
                if (!u || !GameObject::isLive(u) || !u->isEnabled()) return;
                for (const auto& rec : u->physicsBodies()) {
                    if (rec.bodyId == physics::INVALID_BODY) continue;
                    if (b.bodyNameHash && rec.nameHash != b.bodyNameHash) continue;
                    if (!dynamicBody(rec.bodyId)) continue;
                    out.push_back(rec.bodyId);
                }
            };

            if (b.target == BindingTarget::World) {
                if (b.shapeIndex < 0 || b.shapeIndex >= static_cast<int>(eff.resource->shapes.size()))
                    return out;
                auto& phys = physics::PhysicsWorld::instance();
                if (!phys.ready()) return out;
                const ShapeDef& sh = eff.resource->shapes[b.shapeIndex];
                const float radius = std::max(0.f, sh.radius.eval(baseCtx).x);
                const auto hits = phys.overlapSphereIds(baseCtx.source, radius);
                const uint64_t mask = sh.slotMask;
                for (uint32_t id : hits) {
                    if (!dynamicBody(id)) continue;
                    GameObject* owner = GameObject::byBody(id);
                    if (mask != ~0ull) {
                        if (!owner) continue;
                        if (!world::objectMembership().matches(owner, mask)) continue;
                    }
                    if (b.bodyNameHash) {
                        const auto* rec = owner ? owner->bodyById(id) : nullptr;
                        if (!rec || rec->nameHash != b.bodyNameHash) continue;
                    }
                    if (std::find(out.begin(), out.end(), id) == out.end()) out.push_back(id);
                }
                return out;
            }

            if (eff.primary.kind == PrimaryTarget::Kind::Body) {
                if (dynamicBody(eff.primary.bodyId)) {
                    GameObject* owner = GameObject::byBody(eff.primary.bodyId);
                    const auto* rec = owner ? owner->bodyById(eff.primary.bodyId) : nullptr;
                    if (!b.bodyNameHash || (rec && rec->nameHash == b.bodyNameHash))
                        out.push_back(eff.primary.bodyId);
                }
                return out;
            }
            if (eff.primary.kind == PrimaryTarget::Kind::Unit) {
                addUnitBodies(eff.primary.unit.lock().get());
            } else if (const auto fu = eff.forcedUnit.lock(); fu && GameObject::isLive(fu.get())) {
                addUnitBodies(fu.get());
            }
            return out;
        }

        ActiveAction makeAction(const ActiveEffect& eff, int bindingIndex, double now) {
            ActiveAction a;
            a.bindingIndex = bindingIndex;
            const BindingDef& b = eff.resource->bindings[static_cast<size_t>(bindingIndex)];
            a.actionIndex = b.actionIndex;
            a.startTime = now;
            a.nextApply = now;
            const ActionDef& ad = eff.resource->actions[static_cast<size_t>(a.actionIndex)];
            const SourceXf src = sourceXf(eff.primary);
            const EvalContext base = makeContext(eff, src, nullptr, physics::INVALID_BODY, 0.f);
            if (b.hasDuration) {
                a.duration = b.duration.eval(base).x;
                a.hasDuration = a.duration > 0.f;
            } else if (ad.hasDuration) {
                a.duration = ad.duration.eval(base).x;
                a.hasDuration = a.duration > 0.f;
            }
            return a;
        }

        void activateBinding(ActiveEffect& eff, int bindingIndex, double now) {
            eff.active.push_back(makeAction(eff, bindingIndex, now));
        }

        void applyAction(ActiveEffect& eff, ActiveAction& act, double now, float dt) {
            const BindingDef& b = eff.resource->bindings[static_cast<size_t>(act.bindingIndex)];
            const ActionDef& ad = eff.resource->actions[static_cast<size_t>(act.actionIndex)];
            const SourceXf src = sourceXf(eff.primary);
            const EvalContext base = makeContext(eff, src, nullptr, physics::INVALID_BODY,
                                                 static_cast<float>(now - act.startTime));
            auto& phys = physics::PhysicsWorld::instance();
            if (!phys.ready()) return;

            if (ad.kind == ActionKind::Push && now + 1e-6 < act.nextApply) return;

            const auto bodies = collectBodies(eff, b, base);
            float repeatDelay = 0.f;
            for (uint32_t bodyId : bodies) {
                core::math::Vector3 targetPos;
                core::math::Quaternion targetRot;
                phys.getBodyTransform(bodyId, targetPos, targetRot);
                const EvalContext c = makeContext(eff, src, &targetPos, bodyId,
                                                  static_cast<float>(now - act.startTime));
                if (ad.kind == ActionKind::Push) {
                    const core::math::Vector3 vel = ad.velocity.eval(c);
                    const float massArg = ad.mass.valid ? ad.mass.eval(c).x : 1.f;
                    if (ad.hasAt) {
                        const core::math::Vector3 at = ad.at.eval(c);
                        phys.addBodyImpulseAtPoint(bodyId, vel * massArg, at);
                    } else {
                        const float bodyMass = phys.getBodyMass(bodyId);
                        const float effMass = (bodyMass + massArg) > 1e-8f
                                                  ? (2.f * massArg * bodyMass) / (bodyMass + massArg)
                                                  : massArg;
                        phys.addBodyImpulse(bodyId, vel * effMass);
                    }
                    if (ad.hasDelay) repeatDelay = std::max(repeatDelay, ad.delay.eval(c).x);
                } else if (ad.kind == ActionKind::RotAccelerate) {
                    // Native applies PxRigidBody::addTorque(..., eACCELERATION) every tick: angular
                    // velocity gains alpha * dt (independent of mass/inertia).
                    const core::math::Vector3 alpha = ad.acceleration.eval(c);
                    phys.addBodyAngularVelocityDelta(bodyId, alpha * dt);
                } else if (ad.kind == ActionKind::Accelerate) {
                    const core::math::Vector3 accel = ad.acceleration.eval(c);
                    phys.addBodyLinearVelocityDelta(bodyId, accel * dt);
                }
            }

            if (ad.kind == ActionKind::Push) {
                act.appliedOnce = true;
                // Native one-shot push completes immediately when no repeat delay is authored;
                // an explicit delay schedules repeated applications until the binding duration.
                if (ad.hasDelay && repeatDelay > 0.f) act.nextApply = now + repeatDelay;
                else act.finished = true;
            }
            if (act.hasDuration && (now - act.startTime) > act.duration) act.finished = true;
        }

        void eraseEffect(size_t index) {
            auto& m = manager();
            if (index < m.effects.size()) m.effects.erase(m.effects.begin() + static_cast<long>(index));
        }

        bool resourceMatches(const ActiveEffect& eff, uint64_t nameOrId) {
            if (eff.id == nameOrId) return true;
            return eff.resource && eff.resource->nameHash == nameOrId;
        }

        bool sphereContains(const ActiveEffect& eff, const ActiveAction& act,
                            const core::math::Vector3& point) {
            if (eff.resource == nullptr) return false;
            const BindingDef& b = eff.resource->bindings[static_cast<size_t>(act.bindingIndex)];
            if (b.target != BindingTarget::World || b.shapeIndex < 0
                || b.shapeIndex >= static_cast<int>(eff.resource->shapes.size()))
                return false;
            const SourceXf src = sourceXf(eff.primary);
            const EvalContext c = makeContext(eff, src, nullptr, physics::INVALID_BODY,
                                              static_cast<float>(0.0));
            const ShapeDef& sh = eff.resource->shapes[b.shapeIndex];
            const float radius = std::max(0.f, sh.radius.eval(c).x);
            const core::math::Vector3 d = point - src.position;
            return (d.x * d.x + d.y * d.y + d.z * d.z) <= radius * radius;
        }
    }

    std::shared_ptr<const Resource> findResource(uint64_t nameHash) {
        auto& m = manager();
        if (const auto it = m.resources.find(nameHash); it != m.resources.end())
            return it->second;
        if (!nameHash) return nullptr;
        auto pm = core::manager::PackageManager::instance();
        if (!pm) return nullptr;
        const auto bytes = pm->read(nameHash, core::math::Hash64::hashString("physic_effect", 0));
        if (!bytes) return nullptr;
        const std::string name = core::Idstring(nameHash).tostring();
        auto res = std::make_shared<Resource>(
            parsePhysicEffectBytes(std::span<const uint8_t>(bytes->data(), bytes->size()),
                                   nameHash, name));
        if (res->bindings.empty() && res->actions.empty()) return nullptr;
        m.resources[nameHash] = res;
        return res;
    }

    uint64_t play(uint64_t effectNameHash, const PrimaryTarget& primary,
                  const std::vector<ParamValue>& params, std::weak_ptr<GameObject> forcedUnit) {
        auto res = findResource(effectNameHash);
        if (!res || res->bindings.empty()) return 0;
        auto& m = manager();
        ActiveEffect eff;
        eff.id = m.nextId++;
        eff.resource = res;
        eff.primary = primary;
        eff.forcedUnit = forcedUnit;
        eff.params = params;
        eff.startTime = 0.0;
        // Time base is supplied on the first update tick; pending delays relative to it.
        eff.startTime = -1.0;
        const SourceXf src = sourceXf(primary);
        const EvalContext base = makeContext(eff, src, nullptr, physics::INVALID_BODY, 0.f);
        if (res->hasDuration) {
            eff.resourceDuration = res->duration.eval(base).x;
            eff.hasResourceDuration = eff.resourceDuration > 0.f;
        }
        // Bindings without delay activate on the first update; delayed ones get activateAt computed
        // then against the frame clock.
        eff.pending.reserve(res->bindings.size());
        for (size_t i = 0; i < res->bindings.size(); ++i)
            eff.pending.push_back({static_cast<int>(i), 0.0});
        // Delay expressions are evaluated on the first tick once a time base exists; store them in
        // startTime = -1 sentinel and evaluate at update. For shipped resources there are no
        // binding delays except zero.
        m.effects.push_back(std::move(eff));
        return m.effects.back().id;
    }

    void stopById(uint64_t id) {
        auto& m = manager();
        m.effects.erase(std::remove_if(m.effects.begin(), m.effects.end(),
                                       [id](const ActiveEffect& e) { return e.id == id; }),
                        m.effects.end());
    }

    void stopByName(uint64_t effectNameHash) {
        auto& m = manager();
        m.effects.erase(std::remove_if(m.effects.begin(), m.effects.end(),
                                       [effectNameHash](const ActiveEffect& e) {
                                           return e.resource && e.resource->nameHash == effectNameHash;
                                       }),
                        m.effects.end());
    }

    void stopAll() { manager().effects.clear(); }

    void clearAll() {
        manager().effects.clear();
        manager().resources.clear();
    }

    bool isPlaying(uint64_t id) {
        for (const auto& e : manager().effects)
            if (e.id == id) return true;
        return false;
    }

    bool isPlayingByName(uint64_t effectNameHash) {
        for (const auto& e : manager().effects)
            if (e.resource && e.resource->nameHash == effectNameHash) return true;
        return false;
    }

    uint64_t activeIdByName(uint64_t effectNameHash) {
        for (const auto& e : manager().effects)
            if (e.resource && e.resource->nameHash == effectNameHash) return e.id;
        return 0;
    }

    bool inPhysicEffect(uint64_t nameOrIdHash, const core::math::Vector3& point) {
        for (const auto& e : manager().effects) {
            if (!resourceMatches(e, nameOrIdHash)) continue;
            for (const auto& a : e.active)
                if (!a.finished && sphereContains(e, a, point)) return true;
        }
        return false;
    }

    void setParameter(uint64_t id, int oneBasedIndex, const ParamValue& value) {
        if (oneBasedIndex < 1) return;
        for (auto& e : manager().effects) {
            if (e.id != id) continue;
            const size_t idx = static_cast<size_t>(oneBasedIndex - 1);
            if (e.params.size() <= idx) e.params.resize(idx + 1, ParamValue::scalar(0.f));
            e.params[idx] = value;
            return;
        }
    }

    void update(float timeSeconds, float dt) {
        auto& m = manager();
        const double now = static_cast<double>(timeSeconds);
        for (size_t ei = 0; ei < m.effects.size();) {
            ActiveEffect& eff = m.effects[ei];
            if (eff.startTime < 0.0) {
                eff.startTime = now;
                const SourceXf src = sourceXf(eff.primary);
                const EvalContext base = makeContext(eff, src, nullptr, physics::INVALID_BODY, 0.f);
                for (auto& p : eff.pending) {
                    const BindingDef& b = eff.resource->bindings[static_cast<size_t>(p.bindingIndex)];
                    if (b.hasDelay) {
                        const float delay = std::max(0.f, b.delay.eval(base).x);
                        p.activateTime = now + delay;
                    } else {
                        p.activateTime = now;
                    }
                }
                if (eff.resource->hasDuration) {
                    eff.resourceDuration = eff.resource->duration.eval(base).x;
                    eff.hasResourceDuration = eff.resourceDuration > 0.f;
                }
            }
            // Activate due pending bindings.
            for (size_t pi = 0; pi < eff.pending.size();) {
                if (now >= eff.pending[pi].activateTime) {
                    const int bi = eff.pending[pi].bindingIndex;
                    eff.pending.erase(eff.pending.begin() + static_cast<long>(pi));
                    activateBinding(eff, bi, now);
                } else {
                    ++pi;
                }
            }
            // Apply active actions (push handles its own one-shot/nextApply scheduling).
            for (size_t ai = 0; ai < eff.active.size();) {
                ActiveAction& act = eff.active[ai];
                applyAction(eff, act, now, dt);
                if (act.hasDuration && (now - act.startTime) > act.duration) act.finished = true;
                if (act.finished) eff.active.erase(eff.active.begin() + static_cast<long>(ai));
                else ++ai;
            }
            bool expired = eff.hasResourceDuration
                           && (now - eff.startTime) > eff.resourceDuration;
            if (expired || (eff.pending.empty() && eff.active.empty())) {
                eraseEffect(ei);
            } else {
                ++ei;
            }
        }
    }
}
