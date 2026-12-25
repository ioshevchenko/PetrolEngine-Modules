#include "test_main.hpp"

#ifdef PETROL_ENABLE_DIESEL

#include "animation/AnimationLoader.hpp"
#include "core/Math/Hash64.hpp"
#include "diesel/formats/DieselAnimationDecoder.hpp"
#include "render/Animation.hpp"

#include <cmath>
#include <cstring>
#include <vector>
#include <zlib.h>

namespace {
template <typename T>
void writeAt(std::vector<uint8_t>& bytes, size_t offset, T value) {
    std::memcpy(bytes.data() + offset, &value, sizeof(value));
}

std::vector<uint8_t> zlibOnly(const std::vector<uint8_t>& body, bool trailer) {
    uLongf compressedSize = compressBound(static_cast<uLong>(body.size()));
    std::vector<uint8_t> compressed(compressedSize);
    const int result = compress2(compressed.data(), &compressedSize, body.data(),
                                 static_cast<uLong>(body.size()), Z_BEST_SPEED);
    if (result != Z_OK) return {};
    compressed.resize(compressedSize);
    if (trailer) {
        const uint32_t n = static_cast<uint32_t>(body.size());
        const auto* p = reinterpret_cast<const uint8_t*>(&n);
        compressed.insert(compressed.end(), p, p + 4);
    }
    return compressed;
}

// x64 raw body: one root_point position track with keys at 0 and duration, plus a trigger.
std::vector<uint8_t> x64RootClip(uint64_t hash) {
    std::vector<uint8_t> bytes(0x110, 0);
    writeAt<uint32_t>(bytes, 0x00, 0x0883CC85u);
    writeAt<uint64_t>(bytes, 0x10, bytes.size());
    writeAt<float>(bytes, 0x20, 2.5f);
    writeAt<uint32_t>(bytes, 0x28, 1u);
    writeAt<uint64_t>(bytes, 0x30, 0x78u);
    writeAt<uint32_t>(bytes, 0x58, 1u);
    writeAt<uint64_t>(bytes, 0x60, 0x90u);
    writeAt<uint32_t>(bytes, 0x68, 0u);
    writeAt<uint64_t>(bytes, 0x70, 0u);
    writeAt<uint64_t>(bytes, 0x78, 0xF0u);
    std::memcpy(bytes.data() + 0xF0, "root_point", 11);
    writeAt<uint64_t>(bytes, 0x90, 0x9D3DE40Du);
    writeAt<uint64_t>(bytes, 0x98, 0xA0u);
    writeAt<uint32_t>(bytes, 0xA8, 2u);
    writeAt<uint64_t>(bytes, 0xB0, 0x100u); // keys start at 0x100? too small; use below
    // Use a larger file so two 16-byte keys fit.
    bytes.resize(0x140, 0);
    writeAt<uint64_t>(bytes, 0x10, bytes.size());
    writeAt<uint64_t>(bytes, 0xB0, 0x100u);
    writeAt<float>(bytes, 0x100, 0.f);
    writeAt<float>(bytes, 0x104, 0.f);
    writeAt<float>(bytes, 0x108, 0.f);
    writeAt<float>(bytes, 0x10C, 0.f);
    writeAt<float>(bytes, 0x110, 2.5f);
    writeAt<float>(bytes, 0x114, 10.f);
    writeAt<float>(bytes, 0x118, 0.f);
    writeAt<float>(bytes, 0x11C, 0.f);

    writeAt<uint32_t>(bytes, 0x48, 1u);
    writeAt<uint64_t>(bytes, 0x50, 0x120u);
    writeAt<float>(bytes, 0x120, 0.25f);
    writeAt<uint64_t>(bytes, 0x128, 0x130u);
    std::memcpy(bytes.data() + 0x130, "mag_grab", 9);
    (void)hash;
    return bytes;
}

std::vector<uint8_t> x86RawClip() {
    std::vector<uint8_t> b(0x80, 0);
    writeAt<uint32_t>(b, 0x00, 0x0883CC85u);
    writeAt<uint32_t>(b, 0x0C, static_cast<uint32_t>(b.size()));
    writeAt<float>(b, 0x10, 2.5f);
    writeAt<uint32_t>(b, 0x14, 1u);
    writeAt<uint32_t>(b, 0x18, 0x3Cu);
    writeAt<uint32_t>(b, 0x2C, 1u);
    writeAt<uint32_t>(b, 0x30, 0x44u);
    writeAt<uint32_t>(b, 0x3C, 0x4Cu);
    writeAt<uint32_t>(b, 0x44, 0x9D3DE40Du);
    writeAt<uint32_t>(b, 0x48, 0x54u);
    std::memcpy(b.data() + 0x4C, "Bone", 5);
    writeAt<uint32_t>(b, 0x58, 1u);
    writeAt<uint32_t>(b, 0x5C, 0x60u);
    writeAt<float>(b, 0x60, 0.f);
    writeAt<float>(b, 0x64, 7.f);
    writeAt<float>(b, 0x68, 8.f);
    writeAt<float>(b, 0x6C, 9.f);
    return b;
}
} // namespace

TEST_CASE(diesel_animation_imports_x64_into_neutral_types) {
    diesel::registerDieselAnimationDecoder();
    const auto bytes = x64RootClip(0);
    const auto decoded = animation::decodeAnimationBytes(bytes);
    CHECK(decoded.ok());
    CHECK(decoded.clip.duration == 2.5f);
    CHECK(decoded.clip.tracks.size() == 1);
    CHECK(decoded.clip.tracks[0].targetName == "root_point");
    CHECK(decoded.clip.tracks[0].boneNameHash ==
          core::math::Hash64::hashString("root_point", 0));
    CHECK(decoded.clip.tracks[0].positionKeys.size() == 2);
    CHECK(decoded.clip.triggers.size() == 1);
    CHECK(decoded.clip.triggers[0].name == "mag_grab");
    CHECK(decoded.clip.triggers[0].nameHash ==
          core::math::Hash64::hashString("mag_grab", 0));
    CHECK(decoded.clip.rootMotion.enabled);
    CHECK(decoded.clip.rootMotion.targetName == "root_point");

    // Sampling and cycle transform behave exactly as before.
    const auto sample = render::sampleTrack(decoded.clip.tracks[0], 1.25f);
    CHECK(sample.hasPos);
    CHECK(std::fabs(sample.px - 5.f) < 1e-4f);
    const render::RigidXf cycle = render::clipCycleTransform(decoded.clip);
    CHECK(std::fabs(cycle.px - 10.0) < 1e-5);
    CHECK(std::fabs(cycle.qw - 1.0) < 1e-5);

    // Legacy parse wrapper still returns the same clip.
    const auto legacy = render::parseAnimation(bytes);
    CHECK(legacy.has_value());
    CHECK(legacy && legacy->tracks[0].targetName == "root_point");
}

TEST_CASE(diesel_animation_imports_x86_zlib_into_neutral_types) {
    diesel::registerDieselAnimationDecoder();
    const auto raw = x86RawClip();
    const auto bytes = zlibOnly(raw, true);
    const auto decoded = animation::decodeAnimationBytes(bytes);
    CHECK(decoded.ok());
    CHECK(decoded.clip.duration == 2.5f);
    CHECK(decoded.clip.tracks.size() == 1);
    CHECK(decoded.clip.tracks[0].targetName == "Bone");
    CHECK(decoded.clip.tracks[0].boneNameHash ==
          core::math::Hash64::hashString("Bone", 0));
    const auto sample = render::sampleTrack(decoded.clip.tracks[0], 0.f);
    CHECK(sample.hasPos);
    CHECK(sample.px == 7.f && sample.py == 8.f && sample.pz == 9.f);
}

TEST_CASE(diesel_animation_decoder_rejects_malformed_and_non_diesel) {
    diesel::registerDieselAnimationDecoder();
    const uint8_t garbage[] = {0, 1, 2, 3};
    const auto unknown = animation::decodeAnimationBytes(garbage);
    CHECK(unknown.status == animation::DecodeStatus::NotRecognized);

    auto bad = x64RootClip(0);
    writeAt<uint64_t>(bad, 0x10, 0x1234u); // wrong body size
    const auto corrupt = animation::decodeAnimationBytes(bad);
    CHECK(!corrupt.ok());
    CHECK(corrupt.status == animation::DecodeStatus::Corrupt);
}

#endif // PETROL_ENABLE_DIESEL
