#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace world::navigation {

// set_nav_link_filter's installed ordered flag-name array: index = bit position,
// wholesale-replaced on every install. Backs convert_nav_link_filter's mask<->names conversion and
// convert_nav_link_flag_to_bitmask's exact-name lookup. Pure C++ -- no sol2 here; the scripting
// binding is the only place that turns a Lua flags table into the plain
// `std::vector<std::string>` install() takes (a non-string entry there becomes an empty string,
// matching the original engine's own silent substitution).
class NavLinkFilter {
public:
    // Replaces the whole filter with `names` (index = bit position), clamped to the mask's
    // natural 64-bit width -- a Lua-supplied array reporting >=64 entries would otherwise drive
    // `1ull << i` with i >= 64 (undefined behaviour) in the lookups below.
    void install(std::vector<std::string> names);

    void clear() { names_.clear(); }

    // 1 << index of the exact string match, or 0 if `name` isn't in the filter. Backs
    // convert_nav_link_flag_to_bitmask.
    [[nodiscard]] std::uint64_t bitmaskFor(const std::string& name) const;

    // Every filter name whose bit is set in `mask`, in bit order. Backs convert_nav_link_filter's
    // number-to-table direction.
    [[nodiscard]] std::vector<std::string> namesFor(std::uint64_t mask) const;

    // OR of the bits of every name in `names` that's found in the filter (an unmatched name
    // contributes 0, same as bitmaskFor). Backs convert_nav_link_filter's table-to-number direction.
    [[nodiscard]] std::uint64_t maskFor(const std::vector<std::string>& names) const;

private:
    std::vector<std::string> names_;
};

} // namespace world::navigation
