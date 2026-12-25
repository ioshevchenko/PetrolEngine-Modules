// NavLinkFilter: the installed ordered flag-name array and the mask<->name conversions built
// on it (convert_nav_link_filter, convert_nav_link_flag_to_bitmask).
#include "test_main.hpp"
#include "diesel/navigation/NavLinkFilter.hpp"

using world::navigation::NavLinkFilter;

TEST_CASE(navlinkfilter_bitmask_for_installed_name_is_1_shifted_by_its_index) {
    NavLinkFilter f;
    f.install({"door", "ladder", "vent"});
    CHECK_EQ(f.bitmaskFor("door"), 1ull << 0);
    CHECK_EQ(f.bitmaskFor("ladder"), 1ull << 1);
    CHECK_EQ(f.bitmaskFor("vent"), 1ull << 2);
}

TEST_CASE(navlinkfilter_bitmask_for_unknown_name_is_zero) {
    NavLinkFilter f;
    f.install({"door"});
    CHECK_EQ(f.bitmaskFor("nope"), 0ull);
}

TEST_CASE(navlinkfilter_non_string_entries_become_empty_and_are_skipped_by_names_for) {
    // The binding substitutes an empty string for a non-string entry rather than skipping it
    // (so later indices don't shift). bitmaskFor("") matches an empty slot like any other exact
    // string — it deliberately doesn't special-case that. What must never happen is an empty slot
    // surfacing as a real flag NAME out of namesFor() (covered separately below).
    NavLinkFilter f;
    f.install({"door", "", "vent"});
    CHECK_EQ(f.bitmaskFor("vent"), 1ull << 2);
    CHECK(f.namesFor(~0ull).size() == 2);  // "door" and "vent" only -- the empty slot never surfaces
}

TEST_CASE(navlinkfilter_names_for_mask_returns_only_set_bits_in_order_and_skips_empties) {
    NavLinkFilter f;
    f.install({"door", "", "vent"});
    const auto names = f.namesFor((1ull << 0) | (1ull << 1) | (1ull << 2));
    // Bit 1 ("") is set in the mask but must not appear -- an empty filter slot never surfaces.
    CHECK_EQ(names.size(), 2u);
    if (names.size() == 2u) {
        CHECK_EQ(names[0], "door");
        CHECK_EQ(names[1], "vent");
    }
}

TEST_CASE(navlinkfilter_mask_for_names_ors_together_only_the_matched_ones) {
    NavLinkFilter f;
    f.install({"door", "ladder", "vent"});
    const auto mask = f.maskFor({"vent", "nope", "door"});
    CHECK_EQ(mask, (1ull << 0) | (1ull << 2));
}

TEST_CASE(navlinkfilter_install_clamps_to_64_entries) {
    // A Lua-supplied flags array reporting >=64 entries must never drive `1ull << i` with i >= 64
    // (undefined behaviour) -- install() clamps rather than trusting the caller.
    std::vector<std::string> names;
    for (int i = 0; i < 70; ++i) names.push_back("flag" + std::to_string(i));
    NavLinkFilter f;
    f.install(names);
    CHECK_EQ(f.bitmaskFor("flag63"), 1ull << 63);
    CHECK_EQ(f.bitmaskFor("flag64"), 0ull);  // beyond the clamp: never installed
    CHECK_EQ(f.bitmaskFor("flag69"), 0ull);
}

TEST_CASE(navlinkfilter_install_wholesale_replaces_the_previous_filter) {
    NavLinkFilter f;
    f.install({"door", "ladder"});
    CHECK_EQ(f.bitmaskFor("door"), 1ull << 0);
    f.install({"vent"});
    CHECK_EQ(f.bitmaskFor("door"), 0ull);    // gone -- not merged with the new array
    CHECK_EQ(f.bitmaskFor("vent"), 1ull << 0);
}

TEST_CASE(navlinkfilter_clear_drops_every_entry) {
    NavLinkFilter f;
    f.install({"door"});
    f.clear();
    CHECK_EQ(f.bitmaskFor("door"), 0ull);
    CHECK(f.namesFor(~0ull).empty());
}
