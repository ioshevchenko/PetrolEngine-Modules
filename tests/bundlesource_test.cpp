#include "test_main.hpp"
#include "core/Math/Hash64.hpp"
#include "diesel/mount/BundleDatabaseFormat.hpp"
#include "diesel/mount/BundlePackageSource.hpp"
#include <algorithm>
#include <array>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <random>
#include <stdexcept>
#include <thread>
using namespace core::package;

namespace {
    namespace fs = std::filesystem;

    struct BundleFixture {
        static constexpr uint64_t package = 1;
        static constexpr uint64_t path = 2;
        static constexpr uint64_t fallbackPath = 3;
        static constexpr uint64_t extension = 4;
        static constexpr uint32_t fileId = 5;
        static constexpr uint32_t fallbackId = 6;
        static constexpr std::array<uint8_t, 4> payload{0x42, 0x00, 0xff, 0x17};
        static constexpr std::array<uint8_t, 3> fallbackPayload{0xff, 0x28, 0x00};

        fs::path dir = fs::temp_directory_path() /
            ("petrol_bundle_test_" + std::to_string(std::random_device{}()));

        BundleFixture() {
            if (!fs::create_directory(dir))
                throw std::runtime_error("Bundle fixture directory already exists");

            {
                auto db = open("bundle_db.blb");
                DatabaseHeader header{};
                header.languages_offset = sizeof(header);
                header.file_entries_count = 2;
                header.file_entries_count_dup = header.file_entries_count;
                header.file_entries_offset = sizeof(header);
                write(db, header);
                write(db, FileEntry{extension, path, 0, 0, fileId, 0});
                write(db, FileEntry{extension, fallbackPath, 0, 0, fallbackId, 0});
            }

            // Bundle header, followed by the entry table tag and (id, offset).
            writeFile("0000000000000001_h.bundle",
                      std::array<uint32_t, 7>{28, 1, 1, 16, 0, fileId, 0});
            writeFile("0000000000000001.bundle", payload);

            // Multi-bundle header, table of contents for all_0, then its entry table.
            writeFile("all_h.bundle", std::array<uint32_t, 17>{
                68, 1, 0, 20, 0,
                0, 0, 0, 1, 1, 52, 0, 1,
                0, fallbackId, 0, static_cast<uint32_t>(fallbackPayload.size())
            });
            writeFile("all_0.bundle", fallbackPayload);
        }

        ~BundleFixture() {
            std::error_code ec;
            fs::remove_all(dir, ec);
        }

    private:
        std::ofstream open(const char* name) const {
            std::ofstream file;
            file.exceptions(std::ios::badbit | std::ios::failbit);
            file.open(dir / name, std::ios::binary);
            return file;
        }

        template<class T>
        static void write(std::ostream& file, const T& value) {
            file.write(reinterpret_cast<const char*>(&value), sizeof(value));
        }

        template<class T>
        void writeFile(const char* name, const T& value) const {
            auto file = open(name);
            write(file, value);
        }
    };
}

struct LegacyPdthFixture {
    static constexpr uint64_t extension = 4;
    static constexpr uint64_t pathAll0 = 2;
    static constexpr uint64_t pathAll1 = 3;
    static constexpr uint64_t pathHash = 5;
    static constexpr uint32_t idAll0 = 7;
    static constexpr uint32_t idAll1 = 8;
    static constexpr uint32_t idHash = 9;

    fs::path dir = fs::temp_directory_path() /
        ("petrol_pdth_bundle_test_" + std::to_string(std::random_device{}()));

    LegacyPdthFixture() {
        if (!fs::create_directory(dir))
            throw std::runtime_error("Legacy PDTH fixture directory already exists");

        {
            std::ofstream db(dir / "all.blb", std::ios::binary);
            DatabaseHeader header{};
            header.languages_count = 0;
            header.languages_count_dup = 0;
            header.languages_offset = sizeof(header);
            header.file_entries_count = 3;
            header.file_entries_count_dup = 3;
            header.file_entries_offset = sizeof(header);
            write(db, header);
            write(db, FileEntry{extension, pathAll0, 0, 0, idAll0, 0});
            write(db, FileEntry{extension, pathAll1, 0, 0, idAll1, 0});
            write(db, FileEntry{extension, pathHash, 0, 0, idHash, 0});
        }

        {
            // Legacy all_X header: section_size, tag=0, count, dup, offset (plus 4), tag, pad.
            const uint32_t header[] = {
                52, 0, 2, 2, 24, 0x19ede8, 1,
                idAll0, 0, 4,
                idAll1, 4, 3
            };
            std::ofstream file(dir / "all_0_h.bundle", std::ios::binary);
            file.write(reinterpret_cast<const char*>(header), sizeof(header));
            std::ofstream data(dir / "all_0.bundle", std::ios::binary);
            data.write("abcdefg", 7);
        }

        {
            const uint32_t header[] = {28, 1, 1, 16, 0, idHash, 0};
            std::ofstream file(dir / "00000000000000aa_h.bundle", std::ios::binary);
            file.write(reinterpret_cast<const char*>(header), sizeof(header));
            std::ofstream data(dir / "00000000000000aa.bundle", std::ios::binary);
            data.write("xyz", 3);
        }
    }

    ~LegacyPdthFixture() {
        std::error_code ec;
        fs::remove_all(dir, ec);
    }

private:
    template<class T>
    static void write(std::ostream& file, const T& value) {
        file.write(reinterpret_cast<const char*>(&value), sizeof(value));
    }
};

TEST_CASE(bundle_source_reads_legacy_pdth_database) {
    LegacyPdthFixture fixture;
    BundlePackageSource src(fixture.dir, BundleLoadPolicy::OnDemand);

    const auto all0 = src.read(LegacyPdthFixture::pathAll0, LegacyPdthFixture::extension);
    CHECK(all0 && std::string(reinterpret_cast<const char*>(all0->data()), all0->size()) == "abcd");
    const auto all1 = src.read(LegacyPdthFixture::pathAll1, LegacyPdthFixture::extension);
    CHECK(all1 && std::string(reinterpret_cast<const char*>(all1->data()), all1->size()) == "efg");
    const auto hash = src.read(LegacyPdthFixture::pathHash, LegacyPdthFixture::extension);
    CHECK(hash && std::string(reinterpret_cast<const char*>(hash->data()), hash->size()) == "xyz");
    CHECK(src.has(LegacyPdthFixture::pathAll0, LegacyPdthFixture::extension));
    CHECK(src.has(LegacyPdthFixture::pathHash, LegacyPdthFixture::extension));
}

TEST_CASE(bundle_source_reads_real_pdth_install) {
    const char* assets = std::getenv("PETROL_PDTH_ASSETS");
    if (!assets || !std::filesystem::exists(std::filesystem::path(assets) / "all.blb")) {
        std::printf("  [skip] set PETROL_PDTH_ASSETS to a PAYDAY: The Heist assets dir to run\n");
        return;
    }
    BundlePackageSource src(assets, BundleLoadPolicy::OnDemand);
    CHECK(src.package_exists(0x07b62b9fbaa2ff46ull));
    const auto extension = core::math::Hash64::hashString("unit", 0);
    const auto refs = src.findByExtension(extension);
    CHECK(!refs.empty());
    std::optional<AssetData> data;
    for (const auto& ref : refs) {
        data = src.read(ref.path_hash, ref.ext_hash);
        if (data) break;
    }
    CHECK(data.has_value());
}

TEST_CASE(bundle_source_missing_asset_is_nullopt) {
    const char* assets = std::getenv("PETROL_ASSETS");
    if (!assets || !std::filesystem::exists(std::filesystem::path(assets) / "bundle_db.blb")) {
        std::printf("  [skip] set PETROL_ASSETS to a bundle install to run\n");
        return;
    }
    BundlePackageSource src(assets);
    CHECK(!src.read(0xdeadbeef12345678ull, 0x1122334455667788ull).has_value());
    CHECK(!src.has(0xdeadbeef12345678ull, 0x1122334455667788ull));
}

TEST_CASE(bundle_source_asset_survives_unload) {
    BundleFixture fixture;
    BundlePackageSource src(fixture.dir);
    src.load(fixture.package);
    auto asset = src.read(fixture.path, fixture.extension);
    CHECK(asset.has_value());

    src.unload(fixture.package);
    CHECK(!src.loaded(fixture.package));
    CHECK(!src.has(fixture.path, fixture.extension));
    CHECK(!src.read(fixture.path, fixture.extension));
    CHECK(asset && std::ranges::equal(asset->bytes(), fixture.payload));
}

TEST_CASE(bundle_source_on_demand_reads_without_explicit_load) {
    BundleFixture fixture;
    BundlePackageSource src(fixture.dir, BundleLoadPolicy::OnDemand);
    CHECK(!src.loaded(fixture.package));
    CHECK(src.has(fixture.path, fixture.extension));
    const auto asset = src.read(fixture.path, fixture.extension);
    CHECK(asset && std::ranges::equal(asset->bytes(), fixture.payload));
    const auto fallback = src.read(fixture.fallbackPath, fixture.extension);
    CHECK(fallback && std::ranges::equal(fallback->bytes(), fixture.fallbackPayload));
}

TEST_CASE(bundle_source_explicit_policy_requires_load) {
    BundleFixture fixture;
    BundlePackageSource src(fixture.dir, BundleLoadPolicy::ExplicitPackages);
    CHECK(!src.has(fixture.path, fixture.extension));
    CHECK(!src.read(fixture.path, fixture.extension));
    src.load(fixture.package);
    const auto asset = src.read(fixture.path, fixture.extension);
    CHECK(asset && std::ranges::equal(asset->bytes(), fixture.payload));
}

TEST_CASE(bundle_source_fallback_asset_survives_source_destruction) {
    BundleFixture fixture;
    std::optional<AssetData> asset;
    {
        BundlePackageSource src(fixture.dir);
        asset = src.read(fixture.fallbackPath, fixture.extension);
    }
    CHECK(asset && std::ranges::equal(asset->bytes(), fixture.fallbackPayload));
}

TEST_CASE(bundle_source_reads_from_multiple_threads) {
    BundleFixture fixture;
    BundlePackageSource src(fixture.dir);
    src.load(fixture.package);

    constexpr std::size_t readerCount = 8;
    std::array<bool, readerCount> correct{};
    std::array<std::jthread, readerCount> readers;
    std::promise<void> start;
    const auto ready = start.get_future().share();
    for (std::size_t i = 0; i < readers.size(); ++i) {
        readers[i] = std::jthread([&, i, ready] {
            ready.wait();
            for (int attempt = 0; attempt < 100; ++attempt) {
                const auto asset = src.read(fixture.path, fixture.extension);
                const auto fallback = src.read(fixture.fallbackPath, fixture.extension);
                if (!asset || !std::ranges::equal(asset->bytes(), fixture.payload) ||
                    !fallback || !std::ranges::equal(fallback->bytes(), fixture.fallbackPayload))
                    return;
            }
            correct[i] = true;
        });
    }
    start.set_value();
    for (auto& reader : readers)
        reader.join();
    CHECK(std::ranges::all_of(correct, [](bool passed) { return passed; }));
}
