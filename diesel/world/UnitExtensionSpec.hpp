#ifndef PETROLENGINE_DIESEL_UNITEXTENSIONSPEC_HPP
#define PETROLENGINE_DIESEL_UNITEXTENSIONSPEC_HPP

#include <string>
#include <vector>

// A single <var> entry of a unit extension. Scalars carry `value`; tables
// (type="table") carry nested entries in `children` and have isTable set.
struct UnitVar {
    std::string name;            // attribute name; empty for table array elements
    std::string value;
    bool isTable = false;
    std::vector<UnitVar> children;
};

// One <extension name=".." class=".."> declared in a .unit file. The class is
// a Lua class instantiated at spawn time; vars are applied before init(unit).
struct UnitExtensionSpec {
    std::string name;
    std::string className;
    std::vector<UnitVar> vars;
};

#endif
