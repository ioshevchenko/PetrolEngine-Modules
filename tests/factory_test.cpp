#include "test_main.hpp"
#include "core/Math/Hash64.hpp"
#include "diesel/mount/PackageSourceFactory.hpp"
#include "diesel/profiles/pd2/Pd2Mounts.hpp"
#include <filesystem>
#include <fstream>
namespace fs = std::filesystem;
using namespace core::package;

TEST_CASE(factory_picks_crate_when_properties_present) {
    fs::path d = fs::temp_directory_path() / "petrol_factory_crate";
    fs::create_directories(d);
    { std::ofstream f(d / "crates.properties", std::ios::binary);
      std::vector<uint8_t> p = {'Y','U','R','I',0,0,0,0,0,0,0,0}; // magic + u64 count 0
      f.write((const char*)p.data(), (std::streamsize)p.size()); }
    auto src = makePackageSource(d);
    CHECK(src != nullptr);
    CHECK(!src->exists(1, 2)); // empty crate set
    fs::remove_all(d);
}

TEST_CASE(factory_throws_when_no_index) {
    fs::path d = fs::temp_directory_path() / "petrol_factory_empty";
    fs::create_directories(d);
    bool threw = false;
    try { makePackageSource(d); } catch (const std::exception&) { threw = true; }
    CHECK(threw);
    fs::remove_all(d);
}

TEST_CASE(package_source_reports_crate_format) {
    fs::path d = fs::temp_directory_path() / "petrol_fmt_crate";
    fs::create_directories(d);
    {
        std::ofstream f(d / "crates.properties", std::ios::binary);
        const char properties[] = {'Y','U','R','I',0,0,0,0,0,0,0,0}; // magic + u64 count 0
        f.write(properties, sizeof(properties));
    }
    {
        auto src = makePackageSource(d);
        CHECK(src->format() == PackageFormat::Crate);
    }
    fs::remove_all(d);
}

TEST_CASE(factory_only_mounts_supported_payday_override_extensions) {
    const auto assets = fs::temp_directory_path() / "petrol_factory_mod_overrides";
    const auto mod = assets / "assets/mod_overrides/MyMod/lib";
    fs::create_directories(mod);
    {
        std::ofstream file(assets / "crates.properties", std::ios::binary);
        const char properties[] = {'Y','U','R','I',0,0,0,0,0,0,0,0};
        file.write(properties, sizeof(properties));
    }
    for (const auto* name : {"Item.TEXTURE", "Item.FONT", "Item.OBJECT", "Item.LUA", "Item.UNIT", "main.xml"})
        std::ofstream(mod / name, std::ios::binary).put('x');

    const auto source = makePd2Mounts(assets, 0);
    CHECK(source);
    if (source) {
        const auto hash = [](const char* key) { return core::math::Hash64::hashString(key, 0); };
        const auto path = hash("lib/item");
        for (const auto* ext : {"texture", "font", "object"}) {
            CHECK(source->exists(path, hash(ext)));
            CHECK(source->has(path, hash(ext)));
            const auto asset = source->read(path, hash(ext));
            CHECK(asset && asset->size() == 1 && (*asset)[0] == 'x');
            CHECK_EQ(source->findByExtension(hash(ext)).size(), size_t{1});
        }
        for (const auto* ext : {"lua", "unit", "xml"}) {
            CHECK(!source->exists(path, hash(ext)));
            CHECK(!source->has(path, hash(ext)));
            CHECK(!source->read(path, hash(ext)));
            CHECK(source->findByExtension(hash(ext)).empty());
        }
        CHECK(!source->exists(hash("lib/main"), hash("xml")));
    }
    fs::remove_all(assets);
}
