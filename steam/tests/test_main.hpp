#pragma once
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

namespace petroltest {
    struct Case { std::string name; std::function<void()> fn; };
    inline std::vector<Case>& registry() { static std::vector<Case> r; return r; }
    inline int& failures() { static int f = 0; return f; }
    struct Reg { Reg(std::string n, std::function<void()> f) { registry().push_back({std::move(n), std::move(f)}); } };
}

#define TEST_CASE(name) \
    static void name(); \
    static ::petroltest::Reg reg_##name(#name, name); \
    static void name()

#define CHECK(expr) do { if(!(expr)){ ++::petroltest::failures(); \
    std::printf("  CHECK failed: %s (%s:%d)\n", #expr, __FILE__, __LINE__);} } while(0)

#define CHECK_EQ(a,b) do { auto _va=(a); auto _vb=(b); if(!(_va==_vb)){ ++::petroltest::failures(); \
    std::printf("  CHECK_EQ failed: %s == %s (%s:%d)\n", #a, #b, __FILE__, __LINE__);} } while(0)
