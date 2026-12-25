#include "NavLinkFilter.hpp"

namespace world::navigation {

void NavLinkFilter::install(std::vector<std::string> names) {
    if (names.size() > 64) names.resize(64);
    names_ = std::move(names);
}

std::uint64_t NavLinkFilter::bitmaskFor(const std::string& name) const {
    for (std::size_t i = 0; i < names_.size(); ++i)
        if (names_[i] == name) return 1ull << i;
    return 0;
}

std::vector<std::string> NavLinkFilter::namesFor(std::uint64_t mask) const {
    std::vector<std::string> out;
    for (std::size_t i = 0; i < names_.size(); ++i)
        if ((mask & (1ull << i)) && !names_[i].empty()) out.push_back(names_[i]);
    return out;
}

std::uint64_t NavLinkFilter::maskFor(const std::vector<std::string>& names) const {
    std::uint64_t mask = 0;
    for (const auto& name : names) mask |= bitmaskFor(name);
    return mask;
}

} // namespace world::navigation
