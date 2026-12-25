#include "DieselAnimExpression.hpp"

#include "animation/AnimationExpression.hpp"
#include "core/Math/Hash64.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace diesel {

namespace {

using animation::AnimExpression;
using namespace animation::expr;

struct OpInfo { uint8_t prec; uint8_t arity; };
constexpr OpInfo kInfo[] = {
    {0, 0}, {1, 0}, {4, 2}, {5, 2}, {9, 2}, {9, 2}, {10, 2}, {10, 2}, {10, 2}, {10, 2},
    {12, 2}, {12, 2}, {13, 2}, {13, 2}, {16, 1}, {16, 1}, {16, 1},
    {17, 1}, {17, 1}, {17, 1}, {17, 3}, {17, 3}, {17, 4}, {17, 0}, {17, 3}, {17, 1}, {17, 1},
    {17, 1}, {17, 1}, {17, 1}, {17, 2}, {17, 2},
};

bool functionByName(std::string_view n, uint8_t& op) {
    struct F { const char* name; uint8_t op; };
    static constexpr F table[] = {
        {"sin", FnSin}, {"cos", FnCos}, {"abs", FnAbs}, {"test", FnTest}, {"clamp", FnClamp},
        {"range", FnRange}, {"rnd", FnRnd}, {"vector", FnVector}, {"x", FnX}, {"y", FnY},
        {"z", FnZ}, {"length", FnLength}, {"len", FnLength}, {"normal", FnNormal},
        {"dir", FnNormal}, {"dot", FnDot}, {"cross", FnCross},
        {"or", OpOr}, {"and", OpAnd}, {"not", OpNot},
    };
    for (const F& f : table) if (n == f.name) { op = f.op; return true; }
    return false;
}

// Diesel's built-in constant variables. `pi` is Diesel's typo (bits 0x404956DC), reproduced.
bool builtinConst(std::string_view n, V3& out) {
    if (n == "pi") { out = splat(3.1459265f); return true; }
    if (n == "X") { out = {1, 0, 0}; return true; }
    if (n == "Y") { out = {0, 1, 0}; return true; }
    if (n == "Z") { out = {0, 0, 1}; return true; }
    return false;
}

bool isDigit(char c) { return c >= '0' && c <= '9'; }
bool isIdStart(char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_'; }
bool isIdChar(char c) { return isIdStart(c) || isDigit(c); }

AnimExpression compileDieselExpression(std::string_view s,
                                       const std::unordered_set<uint64_t>* declared) {
    std::vector<AnimExpression::Item> items;
    struct Pending { uint8_t op; uint8_t prec; int depth; };
    std::vector<Pending> stack;
    int depth = 0;
    bool prevOperand = false;
    bool usesVar = false;

    auto emitOp = [&](uint8_t op) {
        AnimExpression::Item it{AnimExpression::Item::Op};
        it.op = op;
        items.push_back(it);
    };
    // Shunting-yard with a depth counter instead of paren tokens. Pop while the top is deeper, or
    // equally deep with prec >= new: every operator (unary and functions too) is LEFT-associative,
    // so `- -x`, `!!x`, `not not x` mis-compile (the second unary pops the first before its operand).
    auto pushOp = [&](uint8_t op) {
        const uint8_t prec = kInfo[op].prec;
        while (!stack.empty() && (stack.back().depth > depth ||
                                  (stack.back().depth == depth && stack.back().prec >= prec))) {
            emitOp(stack.back().op);
            stack.pop_back();
        }
        stack.push_back({op, prec, depth});
    };

    size_t i = 0;
    while (i < s.size()) {
        const char c = s[i];
        if (c == '\t' || c == '\n' || c == '\r' || c == ' ') { ++i; continue; }

        if (isDigit(c)) {   // numbers must start with a digit: ".5" drops the '.' and reads 5
            size_t j = i;
            bool exp = false;
            while (j < s.size()) {
                const char d = s[j];
                if (isDigit(d) || d == '.') ++j;
                else if (!exp && (d == 'e' || d == 'E')) {
                    exp = true; ++j;
                    if (j < s.size() && (s[j] == '+' || s[j] == '-')) ++j;
                } else break;
            }
            float v = 0.f;   // atof semantics: longest numeric prefix ("1.2.3" -> 1.2)
            std::from_chars(s.data() + i, s.data() + j, v);
            AnimExpression::Item it{AnimExpression::Item::Const};
            it.v[0] = it.v[1] = it.v[2] = v;
            items.push_back(it);
            prevOperand = true;
            i = j;
            continue;
        }

        if (isIdStart(c)) {
            size_t j = i + 1;
            while (j < s.size() && isIdChar(s[j])) ++j;
            const std::string_view name = s.substr(i, j - i);
            i = j;
            prevOperand = true;   // ANY identifier (even `and`, `not`, a function name) is an operand
            const uint64_t h = core::math::Hash64::hashString(std::string(name), 0);
            V3 cv;
            uint8_t fop;
            const bool isDecl = !declared || declared->count(h);
            // Lookup order: variables first (so a declared `x` hides the function x()), then functions.
            if (name == "speed") {
                AnimExpression::Item it{AnimExpression::Item::VarSpeed};
                items.push_back(it);
                usesVar = true;
            } else if (builtinConst(name, cv)) {
                AnimExpression::Item it{AnimExpression::Item::Const};
                it.v[0] = cv.x; it.v[1] = cv.y; it.v[2] = cv.z;
                items.push_back(it);
            } else if (declared && declared->count(h)) {
                AnimExpression::Item it{AnimExpression::Item::VarParam};
                it.hash = h;
                items.push_back(it);
                usesVar = true;
            } else if (functionByName(name, fop)) {
                pushOp(fop);
            } else if (isDecl) {   // no declared-name set: every other identifier is a variable
                AnimExpression::Item it{AnimExpression::Item::VarParam};
                it.hash = h;
                items.push_back(it);
                usesVar = true;
            }
            // else: unknown identifier. Diesel builds an "Unknown identifier" message, throws it
            // away and drops the token (no error, no log).
            continue;
        }

        const char n = i + 1 < s.size() ? s[i + 1] : '\0';
        int two = -1;
        if (c == '=' && n == '=') two = OpEq;
        else if (c == '!' && n == '=') two = OpNe;
        else if (c == '<' && n == '>') two = OpNe;
        else if (c == '<' && n == '=') two = OpLe;
        else if (c == '>' && n == '=') two = OpGe;
        else if (c == '&' && n == '&') two = OpAnd;
        else if (c == '|' && n == '|') two = OpOr;
        if (two >= 0) { pushOp(static_cast<uint8_t>(two)); prevOperand = false; i += 2; continue; }

        ++i;
        switch (c) {
            case '(': ++depth; prevOperand = false; break;
            case ')': --depth; prevOperand = true; break;
            case '+': pushOp(prevOperand ? OpAdd : OpPlus); prevOperand = false; break;
            case '-': pushOp(prevOperand ? OpSub : OpNeg); prevOperand = false; break;
            case '*': pushOp(OpMul); prevOperand = false; break;
            case '/': pushOp(OpDiv); prevOperand = false; break;
            case '<': pushOp(OpLt); prevOperand = false; break;
            case '>': pushOp(OpGt); prevOperand = false; break;
            case '!': pushOp(OpNot); prevOperand = false; break;
            case ',': pushOp(OpComma); prevOperand = false; break;
            case ';': pushOp(OpSemi); prevOperand = false; break;
            default: break;   // unknown character: dropped
        }
    }
    while (!stack.empty()) { emitOp(stack.back().op); stack.pop_back(); }

    // Validate by simulating stack depth (the original engine reads below the buffer here, UB).
    int sp = 0, maxSp = 0;
    bool rnd = false;
    for (const AnimExpression::Item& it : items) {
        if (it.kind != AnimExpression::Item::Op) { ++sp; maxSp = std::max(maxSp, sp); continue; }
        if (it.op == OpSemi) { sp = 0; continue; }
        if (it.op == FnRnd) rnd = true;
        const int ar = kInfo[it.op].arity;
        if (sp < ar) return AnimExpression::fromCompiled({}, 0.f, true, false);
        sp -= ar;
        if (it.op != OpComma) ++sp;   // every other op pushes one result
        maxSp = std::max(maxSp, sp);
    }
    if (sp < 1 || maxSp > 64) return AnimExpression::fromCompiled({}, 0.f, true, false);

    // Constant folding: no live variable and no rnd -> evaluate once at compile time.
    if (!usesVar && !rnd) {
        AnimExpression candidate = AnimExpression::fromCompiled(std::move(items), 0.f, false, true);
        const float result = candidate.eval({}, 1.f);
        return AnimExpression::fromCompiled({}, result, true, true);
    }
    return AnimExpression::fromCompiled(std::move(items), 0.f, false, true);
}

} // namespace

void registerDieselAnimExpressionCompiler() {
    animation::AnimExpression::setCompiler(&compileDieselExpression);
}

} // namespace diesel
