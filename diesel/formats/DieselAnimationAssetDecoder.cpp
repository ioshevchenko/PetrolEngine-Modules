#include "DieselAnimationAssetDecoder.hpp"

#include "animation/AnimationAssets.hpp"
#include "animation/AnimationExpression.hpp"
#include "core/Math/Hash64.hpp"
#include "core/XmlReader.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <functional>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace diesel {

namespace {

using core::math::Hash64;
using namespace animation;

uint64_t H(std::string_view s) { return Hash64::hashString(std::string(s), 0); }

float parseFloatStrict(std::string_view s, float fallback) {
    float v{};
    const auto* end = s.data() + s.size();
    const auto r = std::from_chars(s.data(), end, v);
    return (r.ec == std::errc{} && r.ptr == end) ? v : fallback;
}

// C atof semantics (leading whitespace, longest numeric prefix, 0 when none), locale-free.
float atofLike(const std::string& s) {
    size_t i = 0;
    while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
    for (size_t end = s.size(); end > i; --end) {
        float v{};
        const auto r = std::from_chars(s.data() + i, s.data() + end, v);
        if (r.ec == std::errc{} && r.ptr == s.data() + end) return v;
    }
    return 0.f;
}

KeyTimebase parseTimebase(const std::string& value, KeyTimebase fallback) {
    if (value == "frames") return KeyTimebase::Frames;
    if (value == "relative") return KeyTimebase::Relative;
    if (value == "seconds") return KeyTimebase::Seconds;
    return fallback;
}

// First <anim name=> hash anywhere under a node (states nest the anim inside blends).
uint64_t firstAnimNameHash(const core::xml::XmlNode& n) {
    if (n.name() == "anim") {
        const std::string an = n.attribute("name");
        if (!an.empty()) return H(an);
    }
    for (const auto& c : n)
        if (const uint64_t h = firstAnimNameHash(c)) return h;
    return 0;
}

// The machine definition's variable table while parsing: names in registration order.
// Expressions are compiled against `declared` as it stands at that moment, so an identifier used
// before its name is registered is dropped from the token stream, exactly like Diesel.
struct VarScope {
    StateParseContext& ctx;
    void registerName(uint64_t h, float def) {
        if (!ctx.declared || !ctx.defaults) return;
        if (ctx.declared->insert(h).second) (*ctx.defaults)[h] = def;
    }
    [[nodiscard]] std::shared_ptr<const AnimExpression> compile(const std::string& text) const {
        return std::make_shared<const AnimExpression>(
            AnimExpression::compile(text, ctx.declared));
    }
};

// Collect every <anim name= weight=> under a state (they can sit inside nested <blend> nodes),
// in document order so the first stays the natural fallback.
// Also registers the state's direct <param> children as they are met, so the document order of
// <param> and <anim weight=> decides what a weight expression can see. `depth` 0 = the state.
void collectAnims(const core::xml::XmlNode& n, StateAsset& d, VarScope& scope, int depth = 0) {
    if (depth == 1 && n.name() == "param") {
        if (const std::string pn = n.attribute("name"); !pn.empty()) {
            const std::string pv = n.attribute("value");
            float v = 0.f;   // no `value` attribute -> default 0
            if (!pv.empty()) { try { v = std::stof(pv); } catch (...) { v = 0.f; } }
            scope.registerName(H(pn), v);
        }
    }
    if (n.name() == "anim") {
        const std::string an = n.attribute("name");
        if (!an.empty()) {
            const std::string w = n.attribute("weight");
            const std::string bs = n.attribute("blend_set");
            StateAnimAsset sa;
            sa.name = H(an);
            sa.weight = w.empty() ? 0 : H(w);
            sa.weightExpression = w;
            if (!w.empty()) sa.weightProgram = scope.compile(w);
            sa.excludesRoot = bs.find("no_root") != std::string::npos;
            sa.fullBodyRoot = (bs == "all");
            sa.blendSet = bs.empty() ? 0 : H(bs);
            // <anim time="N">: fixed sample time in seconds. Guard it the same way <state
            // speed> is: stof throws -> skip the attribute; a non-positive
            // result (locale-comma "0,5" -> 0, NaN, negative) is dropped rather than pinning
            // the member to frame 0.
            if (const std::string tm = n.attribute("time"); d.kind == StateKind::TimeBlend) {
                // TimeBlendState: `time` is a compiled expression (fraction of the clip, default
                // "0"), never a fixed sample time.
                if (!tm.empty()) sa.timeProgram = scope.compile(tm);
            } else if (!tm.empty()) {
                try {
                    const float t = std::stof(tm);
                    if (t > 0.f) sa.fixedTime = t;
                } catch (...) {}
            }
            if (n.attribute("state_length_contrib") == "false") sa.contributesToLength = false;
            d.anims.push_back(std::move(sa));
        }
    }
    for (const auto& c : n) collectAnims(c, d, scope, depth + 1);
}

// Parse the <param>/<exit>/<to>/<keys> children of a <state> into `d`.
void parseStateChildren(const core::xml::XmlNode& state, StateAsset& d,
                        KeyTimebase inheritedTimebase, VarScope& scope) {
    for (const auto& c : state) {
        if (c.name() == "param") {
            const std::string pn = c.attribute("name");
            if (pn.empty()) continue;
            const std::string pv = c.attribute("value");
            float v = 0.f;
            if (!pv.empty()) { try { v = std::stof(pv); } catch (...) { v = 0.f; } }
            d.paramDefaults.emplace_back(H(pn), v);
            scope.registerName(H(pn), v);   // no-op: collectAnims did it in order
        } else if (c.name() == "block") {
            // <block name="X"/> - suppress redirect X while this state is current.
            const std::string bn = c.attribute("name");
            if (!bn.empty()) d.blocks.push_back(H(bn));
        } else if (c.name() == "exit") {
            const std::string en = c.attribute("name");
            if (!en.empty()) {
                float w = 1.f;
                if (const std::string ws = c.attribute("weight"); !ws.empty())
                    w = parseFloatStrict(ws, 1.f);   // locale-safe
                d.exits.emplace_back(H(en), w);
                if (!d.exitState) d.exitState = d.exits.front().first;
            }
        } else if (c.name() == "to") {
            const std::string tn = c.attribute("name"), td = c.attribute("redirect");
            if (!tn.empty() && !td.empty()) {
                // <to weight> is an expression evaluated at redirect; compiled here.
                const std::string tw = c.attribute("weight");
                d.transitions[H(tn)].push_back(
                    {H(td), tw, tw.empty() ? nullptr : scope.compile(tw)});
            }
        } else if (c.name() == "from") {
            // <from name="prev/state" blend="N"> - exact per-previous-state crossfade, N frames.
            const std::string fn = c.attribute("name"), bl = c.attribute("blend");
            if (!fn.empty() && !bl.empty()) {
                float b = 0.f;
                try { b = std::stof(bl); } catch (...) { b = 0.f; }
                d.blendFrom.exact[H(fn)] =
                    std::max(0.f, b) / kAuthoredFramesPerSecond;
            }
        } else if (c.name() == "default") {
            // <default blend=N blend_out=M> (frames, like <from>): state-level fallbacks.
            if (const std::string bl = c.attribute("blend"); !bl.empty()) {
                const float b = parseFloatStrict(bl, 0.f);
                d.defaultBlend = std::max(0.f, b) / kAuthoredFramesPerSecond;
                d.hasDefaultBlend = true;
            }
            if (const std::string bo = c.attribute("blend_out"); !bo.empty()) {
                const float b = parseFloatStrict(bo, 0.f);
                if (b > 0.f) d.defaultBlendOut = b / kAuthoredFramesPerSecond;
            }
        } else if (c.name() == "from_group") {
            const std::string gn = c.attribute("name"), bl = c.attribute("blend");
            if (!gn.empty() && !bl.empty()) {
                float b = 0.f;
                try { b = std::stof(bl); } catch (...) { b = 0.f; }
                d.blendFrom.groups.emplace_back(
                    H(gn), std::max(0.f, b) / kAuthoredFramesPerSecond);
            }
        } else if (c.name() == "keys") {
            const KeyTimebase keyTimebase =
                parseTimebase(c.attribute("timebase"), inheritedTimebase);
            for (const auto& k : c) {
                if (k.name() != "key") continue;
                AnimStateKeyAsset key;
                const std::string at = k.attribute("at");
                if (at == "exit")         key.at = KeyAt::Exit;
                else if (at == "trigger") key.at = KeyAt::Trigger;
                else if (at == "loop")    key.at = KeyAt::Loop;
                else if (at == "full_blend") key.at = KeyAt::FullBlend;
                else if (at == "enter" || at.empty()) key.at = KeyAt::Enter;
                else {
                    const float numericTime = parseFloatStrict(at, -1.f);
                    if (numericTime >= 0.f) {
                        key.at = KeyAt::Time;
                        key.time = numericTime;
                    } else {
                        key.at = KeyAt::Enter;
                    }
                }
                key.callback  = k.attribute("callback");
                key.className = k.attribute("class_name");
                key.timebase  = keyTimebase;
                key.param1    = k.attribute("param1");
                key.param2    = k.attribute("param2");
                key.param3    = k.attribute("param3");
                key.trigger   = k.attribute("trigger");
                // set_extension="anim_data" keys carry no callback at all; keep them too.
                if (!k.attribute("set_extension").empty()) {
                    key.extKey   = k.attribute("extension_key");
                    key.extValue = k.attribute("extension_value");
                }
                if (!key.callback.empty() || !key.extKey.empty()) d.keys.push_back(std::move(key));
            }
        }
    }
}

} // namespace

bool decodeDieselAnimationSubset(std::span<const uint8_t> bytes,
                                 AnimationSubsetAsset& out) {
    out = {};
    const auto reader = core::xml::createXmlReader();
    if (!reader->loadBuffer(bytes)) return false;
    for (const auto& anim : reader->root()) {
        if (anim.name() != "anim") continue;
        const std::string name = anim.attribute("name"), file = anim.attribute("file");
        if (name.empty() || file.empty()) continue;
        AnimationSubsetEntry entry;
        entry.nameHash = H(name);
        entry.pathHash = H(file);
        const std::string blendSet = anim.attribute("blend_set");
        entry.excludesRootPoint = blendSet.find("no_root") != std::string::npos;
        entry.hasBlendSetName = !blendSet.empty();
        if (entry.hasBlendSetName) entry.blendSetNameHash = H(blendSet);
        out.entries.push_back(entry);
    }
    return true;
}

bool decodeDieselAnimationDefinition(std::span<const uint8_t> bytes,
                                     AnimationDefinitionAsset& out) {
    out = {};
    const auto reader = core::xml::createXmlReader();
    if (!reader->loadBuffer(bytes)) return false;

    std::unordered_map<uint64_t, std::unordered_map<uint64_t, std::vector<uint64_t>>>
        aliasesByAnimatableSet;
    uint64_t currentSetHash = 0;
    std::shared_ptr<RootGroup> rootGroup;

    for (const auto& c : reader->root()) {
        if (c.name() == "animation_set") {
            AnimationAnimationSetAsset set;
            const std::string name = c.attribute("name");
            set.nameHash = H(name);
            for (const auto& subset : c) {
                if (subset.name() != "subset") continue;
                const std::string file = subset.attribute("file");
                if (file.empty()) continue;
                const uint64_t path = H(file);
                if (std::find(set.subsetPaths.begin(), set.subsetPaths.end(), path) ==
                    set.subsetPaths.end())
                    set.subsetPaths.push_back(path);
            }
            out.animationSets.push_back(std::move(set));
            continue;
        }
        if (c.name() == "animatable_set") {
            const uint64_t setHash = H(c.attribute("name"));
            currentSetHash = setHash;
            rootGroup = std::make_shared<RootGroup>();
            auto& boneAliases = aliasesByAnimatableSet[setHash];
            for (const auto& b : c) {
                if (b.name() != "bone") continue;
                const std::string bn = b.attribute("name");
                if (bn.empty()) continue;
                // Group flags: root="true" flags the group (not exclusive); the last
                // alignment="true" bone is the root group.
                const auto boolAttr = [&b](const char* key) {
                    const std::string v = b.attribute(key);
                    return v == "true" || v == "1";
                };
                if (boolAttr("root")) rootGroup->flagged.insert(H(bn));
                if (boolAttr("alignment")) rootGroup->alignmentHash = H(bn);
                std::vector<uint64_t> aliases;
                const std::string aliasAttr = b.attribute("alias");
                for (size_t i = 0; i < aliasAttr.size();) {
                    while (i < aliasAttr.size() && std::isspace((unsigned char)aliasAttr[i])) ++i;
                    const size_t start = i;
                    while (i < aliasAttr.size() && !std::isspace((unsigned char)aliasAttr[i])) ++i;
                    if (i > start) aliases.push_back(H(aliasAttr.substr(start, i - start)));
                }
                boneAliases[H(bn)] = std::move(aliases);
            }
            continue;
        }
        if (c.name() == "blend_set") {
            const std::string bsName = c.attribute("name");
            if (bsName.empty()) continue;
            std::vector<BlendSetEntry> rows;
            for (const auto& e : c) {
                if (e.name() != "blend") continue;
                // A row's weight = atof (default 1, no clamp); the alias string is split on spaces
                // and every token gets the weight, then `name` of the SAME row sets its own group.
                const std::string al = e.attribute("alias");
                const std::string nm = e.attribute("name");
                const std::string w = e.attribute("weight");
                const float weight = w.empty() ? 1.f : atofLike(w);
                for (size_t i = 0; i < al.size();) {
                    while (i < al.size() && std::isspace((unsigned char)al[i])) ++i;
                    const size_t start = i;
                    while (i < al.size() && !std::isspace((unsigned char)al[i])) ++i;
                    if (i > start) {
                        BlendSetEntry row;
                        row.byAlias = true;
                        row.key = H(al.substr(start, i - start));
                        row.weight = weight;
                        rows.push_back(row);
                    }
                }
                if (!nm.empty()) {
                    BlendSetEntry row;
                    row.byAlias = false;
                    row.key = H(nm);
                    row.weight = weight;
                    rows.push_back(row);
                }
            }
            const auto aliases = aliasesByAnimatableSet.find(currentSetHash);
            const std::unordered_map<uint64_t, std::vector<uint64_t>> emptyAliases;
            BoneMask mask = resolveBlendSet(
                rows, aliases != aliasesByAnimatableSet.end() ? aliases->second : emptyAliases);
            out.blendSets.emplace_back(H(bsName), std::move(mask));
            continue;
        }
        if (c.name() == "modifier" && c.attribute("type") == "mirror") {
            // Mirror: pairs only for config="biped"; names that are missing skip the pair;
            // transform root|inverse, anything else plain.
            IkModifier mod;
            mod.kind = IkModifier::Kind::Mirror;
            mod.name = H(c.attribute("name"));
            const std::string bi = c.attribute("blend_in");
            const std::string bo = c.attribute("blend_out");
            if (!bi.empty()) { try { mod.blendIn = std::stof(bi); } catch (...) {} }
            if (!bo.empty()) { try { mod.blendOut = std::stof(bo); } catch (...) {} }
            if (c.attribute("config") == "biped") {
                for (const auto& mc : c) {
                    if (mc.name() != "mirror") continue;
                    const std::string f = mc.attribute("first"), sc = mc.attribute("second");
                    if (f.empty() || sc.empty()) continue;
                    MirrorPair pair;
                    pair.first = H(f);
                    pair.second = H(sc);
                    const std::string t = mc.attribute("transform");
                    pair.transform = t == "root" ? MirrorPair::Transform::Root
                                   : t == "inverse" ? MirrorPair::Transform::Inverse
                                   : MirrorPair::Transform::Plain;
                    mod.mirrorPairs.push_back(pair);
                }
            }
            out.modifiers.push_back(std::move(mod));
            continue;
        }
        if (c.name() != "modifier" || c.attribute("type") != "ik") continue;
        IkModifier mod;
        mod.name = H(c.attribute("name"));
        const std::string bi = c.attribute("blend_in");
        const std::string bo = c.attribute("blend_out");
        const std::string iters = c.attribute("iterations");
        if (!bi.empty()) { try { mod.blendIn = std::stof(bi); } catch (...) {} }
        if (!bo.empty()) { try { mod.blendOut = std::stof(bo); } catch (...) {} }
        if (!iters.empty()) { try { mod.iterations = std::max(1, std::stoi(iters)); } catch (...) {} }
        constexpr float kDegToRad = 3.14159265358979323846f / 180.f;
        for (const auto& mc : c) {
            if (mc.name() == "target") {
                mod.targetName = H(mc.attribute("name"));
            } else if (mc.name() == "position") {
                // Only the script positioner is implemented (lock/animation: unused).
                const std::string pt = mc.attribute("type");
                mod.hasPositioner = pt.empty() || pt == "script";
            } else if (mc.name() == "rotation") {
                mod.hasRotator = true;
            } else if (mc.name() == "bone") {
                const std::string bn = mc.attribute("name");
                if (bn.empty()) continue;
                IkBoneWeight bw;
                bw.boneHash = H(bn);
                const auto readF = [&](const char* key, float& out, float scale) {
                    const std::string v = mc.attribute(key);
                    if (!v.empty()) { try { out = std::stof(v) * scale; } catch (...) {} }
                };
                readF("rotate", bw.rotate, 1.f);
                readF("translate", bw.translate, 1.f);
                readF("max_rotate", bw.maxRotate, kDegToRad);   // degrees -> radians
                readF("max_translate", bw.maxTranslate, 1.f);
                const std::string axis = mc.attribute("axis");
                if (!axis.empty()) {
                    bw.hasAxis = true;   // "x" -> X, "y" -> Y, anything else -> Z
                    bw.axisX = axis == "x" ? 1.f : 0.f;
                    bw.axisY = axis == "y" ? 1.f : 0.f;
                    bw.axisZ = (axis == "x" || axis == "y") ? 0.f : 1.f;
                }
                mod.bones.push_back(bw);
            }
        }
        out.modifiers.push_back(std::move(mod));
    }
    out.rootGroup = rootGroup;
    return true;
}

bool decodeDieselAnimationStates(std::span<const uint8_t> bytes,
                                 StateParseContext& context,
                                 const KeyTimebase* inheritedTimebase,
                                 ParsedStatesAsset& out) {
    out = {};
    const auto reader = core::xml::createXmlReader();
    if (!reader->loadBuffer(bytes)) return false;
    const auto root = reader->root();

    const KeyTimebase timebase =
        inheritedTimebase ? *inheritedTimebase
                          : parseTimebase(root.attribute("timebase"), KeyTimebase::Relative);
    out.timebase = timebase;
    const std::string rootName = root.attribute("name");
    if (!rootName.empty()) out.rootNameHash = H(rootName);

    // Direct root declarations used by machine files; callers decoding states files ignore them.
    for (const auto& c : root) {
        if (c.name() == "segment") {
            const std::string sn = c.attribute("name");
            if (sn.empty()) continue;
            const std::string pn = c.attribute("parent");
            out.segments.emplace_back(H(sn), pn.empty() ? 0 : H(pn));
        } else if (c.name() == "states") {
            const std::string file = c.attribute("file");
            if (!file.empty()) out.statesFileHashes.push_back(H(file));
        }
    }
    if (const auto def = root.child("default"); def.valid()) {
        const std::string stateName = def.attribute("state");
        if (!stateName.empty()) out.defaultStateHash = H(stateName);
    }

    std::unordered_set<uint64_t> seenStates;
    if (context.existingStates) seenStates = *context.existingStates;

    std::function<void(const core::xml::XmlNode&)> parseTree =
        [&](const core::xml::XmlNode& n) {
        if (n.name() == "state") {
            const std::string sn = n.attribute("name");
            if (!sn.empty()) {
                const uint64_t sh = H(sn);
                if (const uint64_t a = firstAnimNameHash(n))
                    out.stateToAnimName.emplace_back(sh, a);
                if (!seenStates.contains(sh)) {
                    StateAsset d;
                    d.name = sn;
                    // `type` is the loop flag. Most authored states are "once".
                    const std::string ty = n.attribute("type");
                    d.loop = (ty == "loop" || ty == "mixloop" || ty == "emptyloop");
                    if (ty == "once" || ty == "loop" || ty.empty()) d.kind = StateKind::Single;
                    else if (ty == "mix" || ty == "mixloop") d.kind = StateKind::Mix;
                    else if (ty == "empty" || ty == "emptyloop") d.kind = StateKind::Empty;
                    else if (ty == "timeblend") d.kind = StateKind::TimeBlend;
                    else if (ty == "snapshot") d.kind = StateKind::Snapshot;
                    else if (ty == "template_state") d.kind = StateKind::Template;
                    else d.kind = StateKind::Unknown;
                    d.isTemplate = (ty == "template_state");
                    VarScope scope{context};
                    if (d.kind == StateKind::TimeBlend) {
                        if (const std::string len = n.attribute("length"); !len.empty()) {
                            // fixedLength = value * timebase; Frames -> seconds.
                            const float v = parseFloatStrict(
                                len, std::numeric_limits<float>::quiet_NaN());
                            if (!std::isnan(v))
                                d.fixedLength = timebase == KeyTimebase::Frames
                                                    ? v / kAuthoredFramesPerSecond : v;
                        }
                    }
                    if (const std::string sp = n.attribute("speed"); !sp.empty()) {
                        // Attributes are compiled before the children, so this state's own <param>
                        // names are not yet visible. Re-evaluated every frame; a constant program
                        // is folded to d.speed.
                        const auto prog = scope.compile(sp);
                        if (prog->valid()) {
                            d.speed = prog->eval({}, 1.f, context.defaults);
                            if (!prog->isConstant()) d.speedProgram = prog;
                        }
                    }
                    const std::string seg = n.attribute("segment");
                    d.segment = seg.empty() ? H("base") : H(seg);
                    d.animName = firstAnimNameHash(n);
                    collectAnims(n, d, scope);
                    parseStateChildren(n, d, timebase, scope);
                    out.states.emplace_back(sh, std::move(d));
                    seenStates.insert(sh);
                }
            }
        } else if (n.name() == "to") {
            const std::string rn = n.attribute("name"), rd = n.attribute("redirect");
            if (!rn.empty() && !rd.empty())
                out.redirectToState.emplace_back(H(rn), H(rd));
        } else if (n.name() == "anim") {
            const std::string an = n.attribute("name"), w = n.attribute("weight");
            if (!an.empty() && !w.empty())
                out.paramToAnim.emplace_back(H(w), H(an));
        } else if (n.name() == "global") {
            const std::string gn = n.attribute("name"), gv = n.attribute("value");
            if (!gn.empty()) {
                const float v = parseFloatStrict(gv, std::numeric_limits<float>::quiet_NaN());
                const float def = std::isnan(v) ? 0.f : v;
                VarScope{context}.registerName(H(gn), def);
                out.globals.emplace_back(H(gn), def);
            }
        }
        for (const auto& c : n) parseTree(c);
    };
    parseTree(root);
    return true;
}

void registerDieselAnimationAssetDecoders() {
    animation::registerAnimationAssetDecoders({
        &decodeDieselAnimationSubset,
        &decodeDieselAnimationDefinition,
        &decodeDieselAnimationStates,
    });
}

} // namespace diesel
