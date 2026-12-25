#include "DieselAnimationDecoder.hpp"

#include "core/Math/Hash64.hpp"

#include <cmath>
#include <cstring>
#include <functional>
#include <limits>
#include <string>
#include <vector>
#include <zlib.h>

namespace diesel {

namespace {
using core::math::Hash64;

// Diesel curve-value type hashes (32-bit).
constexpr uint32_t TYPE_POS_FLOAT   = 0x9D3DE40D; // HermitePositionData: time + 3x f32 (16B)
constexpr uint32_t TYPE_POS_COMP    = 0x1DC686E0; // PackedHermitePositionData: time + 3x u16 +2pad (12B)
constexpr uint32_t TYPE_POS_SAMPLED = 0x1196CFB2; // SampledPositionData: time + 3x f32 + 1 pad f32 (20B)
constexpr uint32_t TYPE_ROT_COMP    = 0x96ECB85C; // rotation: smallest-three quaternion (8B)
constexpr uint32_t TYPE_ROT_FLOAT   = 0x9DFB92B6; // HermiteRotationData: time + 4x f32 quat (20B)
constexpr uint32_t TYPE_ROT_SAMPLED = 0xE91A69BA; // SampledRotationData: time + 4x f32 quat + 1 pad (24B)

bool decompressZlib(const uint8_t* src, size_t srcLen, std::vector<uint8_t>& dst) {
    if (srcLen > std::numeric_limits<uInt>::max()) return false;
    z_stream strm{};
    strm.next_in = const_cast<Bytef*>(src);
    strm.avail_in = static_cast<uInt>(srcLen);
    if (inflateInit(&strm) != Z_OK) return false;

    dst.resize(srcLen * 4 + 64);
    int ret;
    do {
        strm.next_out = dst.data() + strm.total_out;
        strm.avail_out = static_cast<uInt>(dst.size() - strm.total_out);
        ret = inflate(&strm, Z_FINISH);
        if (ret == Z_BUF_ERROR) dst.resize(dst.size() * 2);
    } while (ret == Z_BUF_ERROR || ret == Z_OK);

    inflateEnd(&strm);
    if (ret != Z_STREAM_END && ret != Z_OK) return false;
    dst.resize(strm.total_out);
    return true;
}

// Decode a "smallest three" packed quaternion (exact engine decode).
void decodeSmallestThree(uint32_t p, float& x, float& y, float& z, float& w) {
    const uint32_t idx = p & 3u;
    constexpr float scale = 1.5f / 1024.f;
    const float a = static_cast<float>((p >> 2) & 0x3FFu) * scale - 0.75f;
    const float b = static_cast<float>((p >> 12) & 0x3FFu) * scale - 0.75f;
    const float c = static_cast<float>((p >> 22) & 0x3FFu) * scale - 0.75f;
    const float d2 = 1.0f - (a * a + b * b + c * c);
    float q[4];
    q[idx] = d2 > 0.f ? std::sqrt(d2) : 0.f;
    q[(idx + 1) & 3] = a;
    q[(idx + 2) & 3] = b;
    q[(idx + 3) & 3] = c;
    x = q[0]; y = q[1]; z = q[2]; w = q[3];
}

bool isX86Layout(const std::vector<uint8_t>& buf) {
    const size_t n = buf.size();
    if (n < 0x3C) return false;
    uint32_t base, size, count, namesPtr;
    std::memcpy(&base, buf.data() + 0x08, 4);
    std::memcpy(&size, buf.data() + 0x0C, 4);
    std::memcpy(&count, buf.data() + 0x14, 4);
    std::memcpy(&namesPtr, buf.data() + 0x18, 4);
    return base == 0 && size == n && count != 0 && namesPtr == 0x3C;
}

bool isX64Layout(const std::vector<uint8_t>& buf) {
    const size_t n = buf.size();
    if (n < 0x78) return false;
    uint64_t base, size, namesPtr;
    uint32_t pad;
    std::memcpy(&base, buf.data() + 0x08, 8);
    std::memcpy(&size, buf.data() + 0x10, 8);
    std::memcpy(&pad, buf.data() + 0x2C, 4);
    std::memcpy(&namesPtr, buf.data() + 0x30, 8);
    return base == 0 && size == n && pad == 0 && namesPtr == 0x78;
}

std::optional<animation::AnimationClip> parseAnimation30(const std::vector<uint8_t>& buf);
std::optional<animation::AnimationClip> parseAnimation86(const std::vector<uint8_t>& buf);

std::optional<animation::AnimationClip> parseAnimationBody(const std::vector<uint8_t>& buf) {
    if (buf.size() < 4) return std::nullopt;
    uint32_t magic;
    std::memcpy(&magic, buf.data(), 4);
    if (magic != 0x0883CC85u) return std::nullopt;
    if (isX64Layout(buf)) return parseAnimation30(buf);
    if (isX86Layout(buf)) return parseAnimation86(buf);
    return std::nullopt;
}

// 32-bit (x86) body reader: clip at +0x10, 8-byte curve entries, 12-byte curve headers.
std::optional<animation::AnimationClip> parseAnimation86(const std::vector<uint8_t>& buf) {
    const uint8_t* b = buf.data();
    const size_t n = buf.size();
    auto u32 = [&](size_t o) -> uint32_t {
        uint32_t v; std::memcpy(&v, b + o, 4); return v;
    };
    auto u16 = [&](size_t o) -> uint16_t {
        uint16_t v; std::memcpy(&v, b + o, 2); return v;
    };
    auto f32 = [&](size_t o) -> float {
        float v; std::memcpy(&v, b + o, 4); return v;
    };
    auto unpackQ = [](uint16_t q) -> float {
        return (static_cast<float>(q) / 65535.0f) * 2000.0f - 1000.0f;
    };

    animation::AnimationClip clip;
    clip.duration = f32(0x10);
    const uint32_t boneCount = u32(0x14);
    if (boneCount == 0 || boneCount > 4096) return std::nullopt;

    const uint32_t triggerCount = u32(0x24);
    const uint32_t triggerOff = u32(0x28);
    if (triggerCount) {
        constexpr size_t stride = 8;
        if (!triggerOff || triggerOff > n
            || static_cast<size_t>(triggerCount) > (n - triggerOff) / stride)
            return std::nullopt;
        clip.triggers.reserve(triggerCount);
        for (uint32_t i = 0; i < triggerCount; ++i) {
            const size_t record = static_cast<size_t>(triggerOff) + static_cast<size_t>(i) * stride;
            const float phase = f32(record);
            const uint32_t nameOff = u32(record + 4);
            if (!std::isfinite(phase) || phase < 0.f || phase > 1.f || nameOff >= n)
                return std::nullopt;
            size_t end = nameOff;
            while (end < n && b[end] != 0) ++end;
            if (end == nameOff || end == n) return std::nullopt;
            const std::string name(reinterpret_cast<const char*>(b + nameOff), end - nameOff);
            const uint64_t hash = Hash64::hashString(name, 0);
            if (!hash) return std::nullopt;
            animation::Event event;
            event.time = phase;
            event.nameHash = hash;
            event.name = name;
            clip.triggers.push_back(std::move(event));
        }
    }

    const uint32_t posCount = u32(0x1C + 2 * 8);
    const uint32_t posOff = u32(0x20 + 2 * 8);
    const uint32_t rotCount = u32(0x1C + 3 * 8);
    const uint32_t rotOff = u32(0x20 + 3 * 8);
    const size_t declaredCurveCount = static_cast<size_t>(posCount) + rotCount;
    size_t decodedCurveCount = 0;

    if (0x3C + static_cast<size_t>(boneCount) * 4 > n) return std::nullopt;
    clip.tracks.resize(boneCount);
    for (uint32_t i = 0; i < boneCount; i++) {
        const uint32_t off = u32(0x3C + i * 4);
        if (off >= n) continue;
        size_t e = off;
        while (e < n && b[e] != 0) e++;
        std::string name(reinterpret_cast<const char*>(b + off), e - off);
        clip.tracks[i].targetName = name;
        clip.tracks[i].boneNameHash = Hash64::hashString(name, 0);
    }

    auto readCurve = [&](uint32_t entryTableOff, uint32_t boneIdx,
                         const std::function<void(uint32_t typeHash, uint32_t keyCount,
                                                  size_t keysOff)>& emit) {
        const size_t eoff = static_cast<size_t>(entryTableOff) + static_cast<size_t>(boneIdx) * 8;
        if (eoff + 8 > n) return;
        const uint32_t typeHash = u32(eoff);
        const uint32_t curveOff = u32(eoff + 4);
        if (static_cast<size_t>(curveOff) + 12 > n) return;
        const uint32_t keyCount = u32(curveOff + 4);
        emit(typeHash, keyCount, static_cast<size_t>(curveOff) + 12);
    };

    if (posOff) {
        for (uint32_t i = 0; i < posCount && i < boneCount; i++) {
            readCurve(posOff, i, [&](uint32_t th, uint32_t kc, size_t keys) {
                const bool packed = (th == TYPE_POS_COMP);
                const size_t stride = packed ? 12 : (th == TYPE_POS_SAMPLED) ? 20 : 16;
                if (th != TYPE_POS_COMP && th != TYPE_POS_FLOAT && th != TYPE_POS_SAMPLED)
                    return;
                if (kc == 0 || keys > n || static_cast<size_t>(kc) > (n - keys) / stride) return;
                auto& track = clip.tracks[i];
                track.positionKeys.reserve(kc);
                for (uint32_t k = 0; k < kc; k++) {
                    const size_t ko = keys + static_cast<size_t>(k) * stride;
                    if (ko + stride > n) break;
                    animation::TranslationKey pk{};
                    pk.time = f32(ko);
                    if (packed) {
                        pk.x = unpackQ(u16(ko + 4)); pk.y = unpackQ(u16(ko + 6)); pk.z = unpackQ(u16(ko + 8));
                    } else {
                        pk.x = f32(ko + 4); pk.y = f32(ko + 8); pk.z = f32(ko + 12);
                    }
                    track.positionKeys.push_back(pk);
                }
                ++decodedCurveCount;
            });
        }
    }

    if (rotOff) {
        for (uint32_t i = 0; i < rotCount && i < boneCount; i++) {
            readCurve(rotOff, i, [&](uint32_t th, uint32_t kc, size_t keys) {
                const bool packed = (th == TYPE_ROT_COMP);
                const size_t stride = packed ? 8 : (th == TYPE_ROT_SAMPLED) ? 24 : 20;
                if (th != TYPE_ROT_COMP && th != TYPE_ROT_FLOAT && th != TYPE_ROT_SAMPLED)
                    return;
                if (kc == 0 || keys > n || static_cast<size_t>(kc) > (n - keys) / stride) return;
                auto& track = clip.tracks[i];
                track.rotationKeys.reserve(kc);
                for (uint32_t k = 0; k < kc; k++) {
                    const size_t ko = keys + static_cast<size_t>(k) * stride;
                    if (ko + stride > n) break;
                    animation::RotationKey rk{};
                    rk.time = f32(ko);
                    if (packed) {
                        decodeSmallestThree(u32(ko + 4), rk.x, rk.y, rk.z, rk.w);
                    } else {
                        rk.x = f32(ko + 4); rk.y = f32(ko + 8); rk.z = f32(ko + 12); rk.w = f32(ko + 16);
                    }
                    track.rotationKeys.push_back(rk);
                }
                ++decodedCurveCount;
            });
        }
    }

    if (declaredCurveCount != 0 && decodedCurveCount == 0) return std::nullopt;
    clip.rootMotion.enabled = true;
    clip.rootMotion.targetName = "root_point";
    clip.rootMotion.targetHash = Hash64::hashString("root_point", 0);
    return clip;
}

// Diesel 3.0 (64-bit).animation body reader.
std::optional<animation::AnimationClip> parseAnimation30(const std::vector<uint8_t>& buf) {
    const uint8_t* b = buf.data();
    const size_t n = buf.size();
    if (n < 0x80) return std::nullopt;
    auto u16 = [&](size_t o) -> uint16_t { uint16_t v; std::memcpy(&v, b + o, 2); return v; };
    auto u32 = [&](size_t o) -> uint32_t { uint32_t v; std::memcpy(&v, b + o, 4); return v; };
    auto u64 = [&](size_t o) -> uint64_t { uint64_t v; std::memcpy(&v, b + o, 8); return v; };
    auto f32 = [&](size_t o) -> float { float v; std::memcpy(&v, b + o, 4); return v; };
    auto unpackQ = [](uint16_t q) -> float { return (static_cast<float>(q) / 65535.0f) * 2000.0f - 1000.0f; };

    animation::AnimationClip clip;
    clip.duration = f32(0x20);
    const uint32_t boneCount = u32(0x28);
    if (boneCount == 0 || boneCount > 4096) return std::nullopt;

    const uint32_t triggerCount = u32(0x48);
    const uint64_t triggerOff = u64(0x50);
    if (triggerCount) {
        constexpr uint64_t stride = 16;
        if (!triggerOff || triggerOff > n
            || static_cast<uint64_t>(triggerCount) > (static_cast<uint64_t>(n) - triggerOff) / stride)
            return std::nullopt;
        clip.triggers.reserve(triggerCount);
        for (uint32_t i = 0; i < triggerCount; ++i) {
            const uint64_t record = triggerOff + static_cast<uint64_t>(i) * stride;
            const float phase = f32(static_cast<size_t>(record));
            const uint64_t nameOff = u64(static_cast<size_t>(record + 8));
            if (!std::isfinite(phase) || phase < 0.f || phase > 1.f || nameOff >= n)
                return std::nullopt;
            size_t end = static_cast<size_t>(nameOff);
            while (end < n && b[end] != 0) ++end;
            if (end == nameOff || end == n) return std::nullopt;
            const std::string name(reinterpret_cast<const char*>(b + nameOff), end - nameOff);
            const uint64_t hash = Hash64::hashString(name, 0);
            if (!hash) return std::nullopt;
            animation::Event event;
            event.time = phase;
            event.nameHash = hash;
            event.name = name;
            clip.triggers.push_back(std::move(event));
        }
    }

    const uint64_t nameTableOff = u64(0x30);
    if (nameTableOff > n || static_cast<size_t>(boneCount) > (n - nameTableOff) / 8)
        return std::nullopt;

    clip.tracks.resize(boneCount);
    for (uint32_t i = 0; i < boneCount; i++) {
        const uint64_t off = u64(nameTableOff + i * 8);
        if (off >= n) continue;
        size_t e = off;
        while (e < n && b[e] != 0) e++;
        std::string name(reinterpret_cast<const char*>(b + off), e - off);
        clip.tracks[i].targetName = name;
        clip.tracks[i].boneNameHash = Hash64::hashString(name, 0);
    }

    uint64_t posOff = u64(0x60);
    uint64_t rotOff = u64(0x70);
    const uint32_t posCount = u32(0x58);
    const uint32_t rotCount = u32(0x68);
    const size_t declaredCurveCount = static_cast<size_t>(posCount) + rotCount;
    size_t decodedCurveCount = 0;
    auto firstIsKind = [&](uint64_t off, bool wantPos) -> bool {
        if (off == 0 || off + 16 > n) return false;
        const uint32_t th = static_cast<uint32_t>(u64(off));
        return wantPos ? (th == TYPE_POS_COMP || th == TYPE_POS_FLOAT || th == TYPE_POS_SAMPLED)
                       : (th == TYPE_ROT_COMP || th == TYPE_ROT_FLOAT || th == TYPE_ROT_SAMPLED);
    };
    if (!firstIsKind(posOff, true))  posOff = 0;
    if (!firstIsKind(rotOff, false)) rotOff = 0;

    auto readEntry = [&](uint64_t entryTableOff, uint32_t boneIdx,
                         uint32_t& typeHash, uint32_t& keyCount, size_t& keysOff) -> bool {
        const size_t eoff = entryTableOff + static_cast<size_t>(boneIdx) * 16;
        if (eoff + 16 > n) return false;
        typeHash = static_cast<uint32_t>(u64(eoff));
        const uint64_t curveOff = u64(eoff + 8);
        if (curveOff == 0 || curveOff + 0x18 > n) return false;
        keyCount = u32(curveOff + 8);
        keysOff = static_cast<size_t>(u64(curveOff + 0x10));
        return true;
    };

    if (posOff) {
        for (uint32_t i = 0; i < posCount && i < boneCount; i++) {
            uint32_t th, kc; size_t keys;
            if (!readEntry(posOff, i, th, kc, keys)) continue;
            const size_t stride = (th == TYPE_POS_COMP) ? 12 : (th == TYPE_POS_SAMPLED) ? 20 : 16;
            if (th != TYPE_POS_COMP && th != TYPE_POS_FLOAT && th != TYPE_POS_SAMPLED) continue;
            if (kc == 0 || keys > n || static_cast<size_t>(kc) > (n - keys) / stride) continue;
            auto& track = clip.tracks[i];
            track.positionKeys.reserve(kc);
            for (uint32_t k = 0; k < kc; k++) {
                const size_t ko = keys + static_cast<size_t>(k) * stride;
                if (ko + stride > n) break;
                animation::TranslationKey pk{};
                pk.time = f32(ko);
                if (th == TYPE_POS_COMP) {
                    pk.x = unpackQ(u16(ko + 4)); pk.y = unpackQ(u16(ko + 6)); pk.z = unpackQ(u16(ko + 8));
                } else {
                    pk.x = f32(ko + 4); pk.y = f32(ko + 8); pk.z = f32(ko + 12);
                }
                track.positionKeys.push_back(pk);
            }
            ++decodedCurveCount;
        }
    }

    if (rotOff) {
        for (uint32_t i = 0; i < rotCount && i < boneCount; i++) {
            uint32_t th, kc; size_t keys;
            if (!readEntry(rotOff, i, th, kc, keys)) continue;
            const size_t stride = (th == TYPE_ROT_COMP) ? 8 : (th == TYPE_ROT_SAMPLED) ? 24 : 20;
            if (th != TYPE_ROT_COMP && th != TYPE_ROT_FLOAT && th != TYPE_ROT_SAMPLED) continue;
            if (kc == 0 || keys > n || static_cast<size_t>(kc) > (n - keys) / stride) continue;
            auto& track = clip.tracks[i];
            track.rotationKeys.reserve(kc);
            for (uint32_t k = 0; k < kc; k++) {
                const size_t ko = keys + static_cast<size_t>(k) * stride;
                if (ko + stride > n) break;
                animation::RotationKey rk{};
                rk.time = f32(ko);
                if (th == TYPE_ROT_COMP) {
                    decodeSmallestThree(u32(ko + 4), rk.x, rk.y, rk.z, rk.w);
                } else {
                    rk.x = f32(ko + 4); rk.y = f32(ko + 8); rk.z = f32(ko + 12); rk.w = f32(ko + 16);
                }
                track.rotationKeys.push_back(rk);
            }
            ++decodedCurveCount;
        }
    }

    if (declaredCurveCount != 0 && decodedCurveCount == 0) return std::nullopt;
    clip.rootMotion.enabled = true;
    clip.rootMotion.targetName = "root_point";
    clip.rootMotion.targetHash = Hash64::hashString("root_point", 0);
    return clip;
}

} // namespace

animation::DecodeResult decodeDieselAnimation(std::span<const uint8_t> data) {
    animation::DecodeResult result;
    if (data.size() < 4) {
        result.status = animation::DecodeStatus::NotRecognized;
        result.error = "too short for a Diesel animation";
        return result;
    }

    uint32_t head;
    std::memcpy(&head, data.data(), 4);
    if (head == 0x0883CC85u) {
        std::vector<uint8_t> body(data.begin(), data.end());
        if (auto parsed = parseAnimationBody(body)) {
            result.status = animation::DecodeStatus::Ok;
            result.clip = std::move(*parsed);
        } else {
            result.status = animation::DecodeStatus::Corrupt;
            result.error = "invalid Diesel animation body";
        }
        return result;
    }

    const bool zlibOk = (data[0] & 0x0F) == 8 &&
                        ((static_cast<uint32_t>(data[0]) << 8 | data[1]) % 31) == 0;
    if (!zlibOk) {
        result.status = animation::DecodeStatus::NotRecognized;
        result.error = "not a Diesel animation";
        return result;
    }

    std::vector<uint8_t> body;
    if (!decompressZlib(data.data(), data.size(), body)) {
        result.status = animation::DecodeStatus::Corrupt;
        result.error = "invalid zlib stream";
        return result;
    }
    if (body.size() < 4) {
        result.status = animation::DecodeStatus::Corrupt;
        result.error = "decompressed Diesel animation too short";
        return result;
    }
    uint32_t bodyMagic;
    std::memcpy(&bodyMagic, body.data(), 4);
    if (bodyMagic != 0x0883CC85u) {
        result.status = animation::DecodeStatus::NotRecognized;
        result.error = "decompressed stream is not a Diesel animation";
        return result;
    }
    if (auto parsed = parseAnimationBody(body)) {
        result.status = animation::DecodeStatus::Ok;
        result.clip = std::move(*parsed);
    } else {
        result.status = animation::DecodeStatus::Corrupt;
        result.error = "invalid Diesel animation body";
    }
    return result;
}

void registerDieselAnimationDecoder() {
    animation::registerAnimationDecoder("diesel", &decodeDieselAnimation);
}

} // namespace diesel
