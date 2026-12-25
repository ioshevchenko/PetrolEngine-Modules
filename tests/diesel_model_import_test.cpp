#include "test_main.hpp"

#ifdef PETROL_ENABLE_DIESEL

#include "diesel/formats/DieselModelLoader.hpp"
#include "render/Model/ModelLoader.hpp"

#include <cstring>
#include <vector>

namespace {

// Minimal .model: one Material section (tag 0x3C54609C) with an 8-byte name hash.
std::vector<uint8_t> minimalModel(uint64_t materialHash) {
    constexpr uint32_t kMaterialTag = 0x3C54609C;
    std::vector<uint8_t> bytes(4 + 12 + 8, 0);
    const uint32_t sectionCount = 1;
    const uint32_t id = 7;
    const uint32_t dataSize = 8;
    std::memcpy(bytes.data() + 0, &sectionCount, 4);
    std::memcpy(bytes.data() + 4, &kMaterialTag, 4);
    std::memcpy(bytes.data() + 8, &id, 4);
    std::memcpy(bytes.data() + 12, &dataSize, 4);
    std::memcpy(bytes.data() + 16, &materialHash, 8);
    return bytes;
}

} // namespace

TEST_CASE(model_decoder_seam_requires_registration) {
    const auto bytes = minimalModel(0x1122334455667788ull);

    // With no decoder registered the neutral seam rejects the bytes.
    render::model::unregisterModelDecoder("diesel");
    CHECK(!render::model::decodeModelBytes(bytes).has_value());

    // Registration via the Diesel module makes the seam decode the same bytes.
    diesel::registerDieselModelDecoder();
    const auto decoded = render::model::decodeModelBytes(bytes);
    CHECK(decoded.has_value());
    if (decoded) {
        const auto it = decoded->materials.find(7);
        CHECK(it != decoded->materials.end());
        if (it != decoded->materials.end())
            CHECK(it->second.hashName == 0x1122334455667788ull);
        CHECK(decoded->headers.size() == 1);
    }

    // Remove the process-wide registration.
    CHECK(render::model::unregisterModelDecoder("diesel"));
}

TEST_CASE(diesel_model_decoder_rejects_malformed_input) {
    const uint8_t tooShort[] = {0, 1, 2};
    CHECK(!diesel::decodeDieselModel(tooShort).has_value());

    // An unreasonable section count is rejected rather than parsed out of bounds.
    const uint8_t bogus[] = {0xFF, 0xFF, 0xFF, 0x7F};
    CHECK(!diesel::decodeDieselModel(bogus).has_value());
}

#endif // PETROL_ENABLE_DIESEL
