#include "test_main.hpp"
#include "core/Manager/PackageManager.hpp"
#include "diesel/mount/PackageSourceFactory.hpp"
#include <cstdlib>

TEST_CASE(package_manager_reads_through_source_if_assets_present) {
    const char* assets = std::getenv("PETROL_ASSETS");
    if (!assets) { std::printf("  [skip] set PETROL_ASSETS\n"); return; }
    // Just prove construction + a miss returns nullopt through the delegated source.
    core::manager::PackageManager pm(core::package::makePackageSource(assets));
    CHECK(!pm.read(0x1ull, 0x2ull).has_value());
}
