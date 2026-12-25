#include "test_main.hpp"
#include "diesel/mount/CratePackageSource.hpp"
#include <zlib.h>
#include <filesystem>
#include <fstream>
#include <vector>
#include <string>
using namespace core::package;
namespace fs = std::filesystem;

static void put64(std::vector<uint8_t>& v, uint64_t x){ for(int i=0;i<8;i++) v.push_back(uint8_t(x>>(8*i))); }

TEST_CASE(crate_source_reads_a_zlib_asset) {
    fs::path dir = fs::temp_directory_path() / "petrol_crate_test";
    fs::create_directories(dir);

    std::string payload = "hello crate payload";
    // zlib-compress payload (windowBits 15, like the game)
    std::vector<uint8_t> comp(compressBound((uLong)payload.size()));
    uLongf clen = (uLongf)comp.size();
    compress2(comp.data(), &clen, (const Bytef*)payload.data(), (uLong)payload.size(), 6);
    comp.resize(clen);

    const uint64_t type_id = 0xAAAA, name_id = 0xBBBB;
    const uint64_t base = 1000000;

    std::vector<uint8_t> crate;
    crate.insert(crate.end(), {'Y','A','O','I'});
    crate.insert(crate.end(), {0,0,1,0});          // version
    put64(crate, 1);                                // count
    put64(crate, type_id); put64(crate, name_id);
    put64(crate, base);                             // offset (file offset of blob)
    put64(crate, payload.size());                   // decomp_size
    put64(crate, comp.size());                      // comp_size
    put64(crate, 0);                                // flags
    crate.resize(base, 0);                          // pad to data base
    crate.insert(crate.end(), comp.begin(), comp.end());

    { std::ofstream f(dir / "engine.crate", std::ios::binary);
      f.write((const char*)crate.data(), (std::streamsize)crate.size()); }
    // minimal crates.properties (magic + count 0)
    { std::ofstream f(dir / "crates.properties", std::ios::binary);
      std::vector<uint8_t> p = {'Y','U','R','I'}; put64(p, 0);
      f.write((const char*)p.data(), (std::streamsize)p.size()); }

    bool ok_exists, ok_has; std::optional<std::span<const uint8_t>> data; std::string got;
    {
        CratePackageSource src(dir);
        ok_exists = src.exists(name_id, type_id);
        ok_has = src.has(name_id, type_id);
        data = src.read(name_id, type_id);
        if (data) got.assign((const char*)data->data(), data->size());
        CHECK(!src.read(0xDEAD, 0xBEEF).has_value());
    } // src destroyed here -> mmap released
    CHECK(ok_exists); CHECK(ok_has); CHECK(data.has_value()); CHECK_EQ(got, payload);
    fs::remove_all(dir);
}
