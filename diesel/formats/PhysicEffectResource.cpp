#include "diesel/formats/PhysicEffectResource.hpp"

#include "core/Math/Hash64.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>

namespace diesel::physics_effect {
    namespace {
        struct Parser {
            const std::string& s;
            size_t pos = 0;
            bool ok = true;

            void skipWs() {
                while (pos < s.size() && std::isspace(static_cast<unsigned char>(s[pos]))) ++pos;
            }
            bool accept(char c) {
                skipWs();
                if (pos < s.size() && s[pos] == c) { ++pos; return true; }
                return false;
            }
            std::shared_ptr<const ExprNode> parseExpr() {
                auto lhs = parseTerm();
                if (!lhs) return nullptr;
                while (true) {
                    skipWs();
                    if (pos >= s.size() || (s[pos] != '+' && s[pos] != '-')) break;
                    const char op = s[pos++];
                    auto rhs = parseTerm();
                    if (!rhs) return nullptr;
                    auto n = std::make_shared<ExprNode>();
                    n->kind = ExprNode::Kind::Binary;
                    n->text = std::string(1, op);
                    n->args = {lhs, rhs};
                    lhs = n;
                }
                return lhs;
            }
            std::shared_ptr<const ExprNode> parseTerm() {
                auto lhs = parseUnary();
                if (!lhs) return nullptr;
                while (true) {
                    skipWs();
                    if (pos >= s.size() || (s[pos] != '*' && s[pos] != '/')) break;
                    const char op = s[pos++];
                    auto rhs = parseUnary();
                    if (!rhs) return nullptr;
                    auto n = std::make_shared<ExprNode>();
                    n->kind = ExprNode::Kind::Binary;
                    n->text = std::string(1, op);
                    n->args = {lhs, rhs};
                    lhs = n;
                }
                return lhs;
            }
            std::shared_ptr<const ExprNode> parseUnary() {
                skipWs();
                if (pos < s.size() && s[pos] == '-') {
                    ++pos;
                    auto arg = parseUnary();
                    if (!arg) return nullptr;
                    auto n = std::make_shared<ExprNode>();
                    n->kind = ExprNode::Kind::Unary;
                    n->text = "-";
                    n->args = {arg};
                    return n;
                }
                if (pos < s.size() && s[pos] == '+') {
                    ++pos;
                    return parseUnary();
                }
                return parsePrimary();
            }
            std::shared_ptr<const ExprNode> parsePrimary() {
                skipWs();
                if (pos >= s.size()) { ok = false; return nullptr; }
                if (s[pos] == '(') {
                    ++pos;
                    auto inner = parseExpr();
                    if (!inner || !accept(')')) { ok = false; return nullptr; }
                    return inner;
                }
                if (std::isdigit(static_cast<unsigned char>(s[pos])) || s[pos] == '.') {
                    const char* start = s.c_str() + pos;
                    char* end = nullptr;
                    const float value = std::strtof(start, &end);
                    if (end == start) { ok = false; return nullptr; }
                    pos = static_cast<size_t>(end - s.c_str());
                    auto n = std::make_shared<ExprNode>();
                    n->kind = ExprNode::Kind::Number;
                    n->number = value;
                    return n;
                }
                if (std::isalpha(static_cast<unsigned char>(s[pos])) || s[pos] == '_') {
                    size_t start = pos++;
                    while (pos < s.size()
                           && (std::isalnum(static_cast<unsigned char>(s[pos])) || s[pos] == '_'))
                        ++pos;
                    std::string name = s.substr(start, pos - start);
                    skipWs();
                    if (pos < s.size() && s[pos] == '(') {
                        ++pos;
                        auto n = std::make_shared<ExprNode>();
                        n->kind = ExprNode::Kind::Call;
                        n->text = std::move(name);
                        skipWs();
                        if (pos < s.size() && s[pos] == ')') {
                            ++pos;
                            return n;
                        }
                        while (true) {
                            auto arg = parseExpr();
                            if (!arg) { ok = false; return nullptr; }
                            n->args.push_back(std::move(arg));
                            if (accept(',')) continue;
                            if (accept(')')) break;
                            ok = false;
                            return nullptr;
                        }
                        return n;
                    }
                    auto n = std::make_shared<ExprNode>();
                    n->kind = ExprNode::Kind::Var;
                    n->text = std::move(name);
                    return n;
                }
                ok = false;
                return nullptr;
            }
        };

        core::math::Vector3 scalarVec(float v) { return {v, v, v}; }

        core::math::Vector3 evalNode(const ExprNode& n, const EvalContext& c) {
            using core::math::Vector3;
            switch (n.kind) {
                case ExprNode::Kind::Number: return scalarVec(n.number);
                case ExprNode::Kind::Var: {
                    if (n.text == "source") return c.source;
                    if (n.text == "target") return c.target;
                    if (n.text == "velocity") return c.velocity;
                    if (n.text == "unit_right") return c.unitRight;
                    if (n.text == "unit_forward") return c.unitForward;
                    if (n.text == "unit_up") return c.unitUp;
                    if (n.text == "source_right") return c.sourceRight;
                    if (n.text == "source_forward") return c.sourceForward;
                    if (n.text == "source_up") return c.sourceUp;
                    if (n.text == "Z" || n.text == "z") return {0.f, 0.f, 1.f};
                    if (n.text == "t") return scalarVec(c.t);
                    if (n.text == "mass") return scalarVec(c.mass);
                    if (n.text == "volume") return scalarVec(c.volume);
                    if (n.text == "area") return scalarVec(c.area);
                    if (n.text.size() == 6 && n.text.rfind("param", 0) == 0) {
                        const int idx = n.text[5] - '1';
                        if (idx >= 0 && idx < 5) return c.params[idx];
                    }
                    return Vector3(0.f, 0.f, 0.f);
                }
                case ExprNode::Kind::Unary: {
                    const Vector3 a = n.args.empty() ? Vector3() : evalNode(*n.args[0], c);
                    return n.text == "-" ? Vector3(-a.x, -a.y, -a.z) : a;
                }
                case ExprNode::Kind::Binary: {
                    if (n.args.size() < 2) return {};
                    const Vector3 a = evalNode(*n.args[0], c);
                    const Vector3 b = evalNode(*n.args[1], c);
                    if (n.text == "+") return {a.x + b.x, a.y + b.y, a.z + b.z};
                    if (n.text == "-") return {a.x - b.x, a.y - b.y, a.z - b.z};
                    if (n.text == "*") return {a.x * b.x, a.y * b.y, a.z * b.z};
                    if (n.text == "/") {
                        auto safe = [](float x, float y) { return std::fabs(y) < 1e-12f ? 0.f : x / y; };
                        return {safe(a.x, b.x), safe(a.y, b.y), safe(a.z, b.z)};
                    }
                    return {};
                }
                case ExprNode::Kind::Call: {
                    const auto arg = [&](size_t i) {
                        return i < n.args.size() ? evalNode(*n.args[i], c) : Vector3();
                    };
                    if (n.text == "len") {
                        const Vector3 a = arg(0);
                        return scalarVec(std::sqrt(a.x * a.x + a.y * a.y + a.z * a.z));
                    }
                    if (n.text == "dir") {
                        const Vector3 a = arg(0);
                        const float len = std::sqrt(a.x * a.x + a.y * a.y + a.z * a.z);
                        if (len < 1e-9f) return {};
                        return {a.x / len, a.y / len, a.z / len};
                    }
                    if (n.text == "clamp") {
                        const Vector3 x = arg(0), lo = arg(1), hi = arg(2);
                        return {std::clamp(x.x, lo.x, hi.x), std::clamp(x.y, lo.y, hi.y),
                                std::clamp(x.z, lo.z, hi.z)};
                    }
                    if (n.text == "sin") {
                        const Vector3 x = arg(0);
                        return scalarVec(std::sin(x.x));
                    }
                    if (n.text == "cos") {
                        const Vector3 x = arg(0);
                        return scalarVec(std::cos(x.x));
                    }
                    if (n.text == "vector") {
                        return {arg(0).x, arg(1).x, arg(2).x};
                    }
                    return {};
                }
            }
            return {};
        }
    }

    core::math::Vector3 Expr::eval(const EvalContext& ctx) const {
        if (!root) return {};
        return evalNode(*root, ctx);
    }

    Expr parsePhysicEffectExpr(const std::string& source) {
        Expr out;
        if (source.empty()) return out;
        Parser p{source};
        auto root = p.parseExpr();
        p.skipWs();
        if (!p.ok || !root || p.pos != source.size()) return out;
        out.root = std::move(root);
        out.valid = true;
        return out;
    }

    Resource parsePhysicEffectXml(const core::xml::XmlNode& root, uint64_t nameHash,
                                  std::string name) {
        Resource res;
        res.name = std::move(name);
        res.nameHash = nameHash;

        struct RawBinding {
            BindingTarget target;
            std::string action;
            std::string shape;
            Expr duration;
            bool hasDuration = false;
            Expr delay;
            bool hasDelay = false;
            std::string body;
        };
        std::vector<RawBinding> rawBindings;

        auto parseSlotMask = [](const std::string& s) -> uint64_t {
            if (s.empty()) return ~0ull;
            uint64_t mask = 0;
            size_t i = 0;
            while (i < s.size()) {
                while (i < s.size() && (s[i] == ' ' || s[i] == ',' || s[i] == '\t')) ++i;
                if (i >= s.size()) break;
                size_t j = i;
                while (j < s.size() && s[j] != ' ' && s[j] != ',' && s[j] != '\t') ++j;
                try {
                    const int slot = std::stoi(s.substr(i, j - i));
                    if (slot >= 0 && slot < 64) mask |= (1ull << slot);
                } catch (const std::exception&) {}
                i = j;
            }
            return mask;
        };

        if (root.hasAttribute("duration")) {
            res.duration = parsePhysicEffectExpr(root.attribute("duration"));
            res.hasDuration = res.duration.valid;
        }

        for (const auto& c : root) {
            const std::string tag = c.name();
            if (tag == "push" || tag == "accelerate" || tag == "rot_accelerate" || tag == "damp") {
                ActionDef a;
                if (tag == "push") a.kind = ActionKind::Push;
                else if (tag == "accelerate") a.kind = ActionKind::Accelerate;
                else if (tag == "rot_accelerate") a.kind = ActionKind::RotAccelerate;
                else a.kind = ActionKind::Damp;
                a.name = c.attribute("name");
                a.nameHash = core::math::Hash64::hashString(a.name, 0);
                if (tag == "push") {
                    if (c.hasAttribute("velocity")) a.velocity = parsePhysicEffectExpr(c.attribute("velocity"));
                    if (c.hasAttribute("mass")) a.mass = parsePhysicEffectExpr(c.attribute("mass"));
                    if (c.hasAttribute("at")) {
                        a.at = parsePhysicEffectExpr(c.attribute("at"));
                        a.hasAt = a.at.valid;
                    }
                } else {
                    if (c.hasAttribute("acceleration"))
                        a.acceleration = parsePhysicEffectExpr(c.attribute("acceleration"));
                }
                if (c.hasAttribute("delay")) {
                    a.delay = parsePhysicEffectExpr(c.attribute("delay"));
                    a.hasDelay = a.delay.valid;
                }
                if (c.hasAttribute("duration")) {
                    a.duration = parsePhysicEffectExpr(c.attribute("duration"));
                    a.hasDuration = a.duration.valid;
                }
                res.actions.push_back(std::move(a));
            } else if (tag == "sphere") {
                ShapeDef sh;
                sh.name = c.attribute("name");
                sh.nameHash = core::math::Hash64::hashString(sh.name, 0);
                if (c.hasAttribute("radius"))
                    sh.radius = parsePhysicEffectExpr(c.attribute("radius"));
                if (c.hasAttribute("slots"))
                    sh.slotMask = parseSlotMask(c.attribute("slots"));
                res.shapes.push_back(std::move(sh));
            } else if (tag == "effect") {
                for (const auto& b : c) {
                    const std::string btag = b.name();
                    RawBinding rb;
                    if (btag == "unit") rb.target = BindingTarget::Unit;
                    else if (btag == "body") rb.target = BindingTarget::Body;
                    else if (btag == "world") rb.target = BindingTarget::World;
                    else continue;
                    rb.action = b.attribute("action");
                    rb.shape = b.attribute("shape");
                    rb.body = b.attribute("body");
                    if (b.hasAttribute("duration")) {
                        rb.duration = parsePhysicEffectExpr(b.attribute("duration"));
                        rb.hasDuration = rb.duration.valid;
                    }
                    if (b.hasAttribute("at") || b.hasAttribute("delay")) {
                        const std::string d = b.hasAttribute("at") ? b.attribute("at")
                                                                    : b.attribute("delay");
                        rb.delay = parsePhysicEffectExpr(d);
                        rb.hasDelay = rb.delay.valid;
                    }
                    rawBindings.push_back(std::move(rb));
                }
            }
        }

        for (const auto& rb : rawBindings) {
            BindingDef bd;
            bd.target = rb.target;
            const uint64_t ah = core::math::Hash64::hashString(rb.action, 0);
            for (size_t i = 0; i < res.actions.size(); ++i)
                if (res.actions[i].nameHash == ah) { bd.actionIndex = static_cast<int>(i); break; }
            if (bd.actionIndex < 0) continue;
            if (!rb.shape.empty()) {
                const uint64_t sh = core::math::Hash64::hashString(rb.shape, 0);
                for (size_t i = 0; i < res.shapes.size(); ++i)
                    if (res.shapes[i].nameHash == sh) { bd.shapeIndex = static_cast<int>(i); break; }
            }
            if (!rb.body.empty())
                bd.bodyNameHash = core::math::Hash64::hashString(rb.body, 0);
            bd.duration = rb.duration;
            bd.hasDuration = rb.hasDuration;
            bd.delay = rb.delay;
            bd.hasDelay = rb.hasDelay;
            res.bindings.push_back(std::move(bd));
        }
        return res;
    }

    Resource parsePhysicEffectBytes(std::span<const uint8_t> bytes, uint64_t nameHash,
                                    std::string name) {
        const auto root = core::xml::parseXmlOrBinary(bytes);
        if (!root.valid()) return {};
        return parsePhysicEffectXml(root, nameHash, std::move(name));
    }

} // namespace diesel::physics_effect
