#include "test_main.hpp"
#include "diesel/mount/CrateFormat.hpp"
#include <cstring>
#include <vector>
using namespace core::package;

static void put64(std::vector<uint8_t>& v, uint64_t x){ for(int i=0;i<8;i++) v.push_back(uint8_t(x>>(8*i))); }

TEST_CASE(parse_crate_table_reads_one_entry) {
    std::vector<uint8_t> b;
    b.insert(b.end(), {'Y','A','O','I'});          // +0 magic
    put64(b, 0);                                    // +4 version(4)+... treat as filler; count is at +8
    // Layout: magic[4], version(4), count(u64)@+8, entries@+16
    b.resize(4); b.insert(b.end(), {0,0,1,0});      // +4 version 0x00010000
    put64(b, 1);                                    // +8 count = 1
    // entry: type,name,offset,decomp,comp,flags
    put64(b, 0x1111); put64(b, 0x2222); put64(b, 1000000); put64(b, 150); put64(b, 105); put64(b, 0);

    auto t = parseCrateTable(b);
    CHECK(t.has_value());
    CHECK_EQ(t->size(), size_t(1));
    CHECK_EQ((*t)[0].name_id, uint64_t(0x2222));
    CHECK_EQ((*t)[0].offset, uint64_t(1000000));
    CHECK_EQ((*t)[0].comp_size, uint64_t(105));
}

TEST_CASE(parse_crate_table_rejects_bad_magic) {
    std::vector<uint8_t> b(64, 0);
    CHECK(!parseCrateTable(b).has_value());
}
