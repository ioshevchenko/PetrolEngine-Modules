#include "DieselModelLoader.hpp"

#include "render/Model/ModelLoader.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <string>

namespace diesel {

    using namespace render::model;

    namespace SectionTag {
        constexpr uint32_t AnimationData       = 0x5DC011B8;
        // Model-embedded single-node animation tracks (the engine notes: the
        // <animation_group> mechanism). An SceneNode references these by section id; playing a
        // group drives the node's local position (0x26A5128C) / rotation (0x648A206C).
        constexpr uint32_t AnimPosition        = 0x26A5128C;
        constexpr uint32_t AnimRotation        = 0x648A206C;
        constexpr uint32_t Author              = 0x7623C465;
        constexpr uint32_t MaterialGroup       = 0x29276B1D;
        constexpr uint32_t Material            = 0x3C54609C;
        constexpr uint32_t Object3D            = 0x0FFCD100;
        constexpr uint32_t ModelData           = 0x62212D88;
        constexpr uint32_t Geometry            = 0x7AB072D3;
        // Geometry-family variant hashes: the engine's Geometry section class accepts these in its
        // type predicate alongside Geometry and normalizes them to 0x7AB072D3, in BOTH Diesel 2
        // and Diesel 3. They are NOT registered as separate factories/readers — same handler as
        // Geometry. Byte-layout identity is unverified; see the guarded fallthrough in
        // parseDieselModel (not seen on sampled models).
        constexpr uint32_t GeometryVariant1    = 0x2EB80DB7;
        constexpr uint32_t GeometryVariant2    = 0x63C4A093;
        constexpr uint32_t Topology            = 0x4C507A13;
        constexpr uint32_t PassthroughGP       = 0xE3A3B1CA;
        constexpr uint32_t TopologyIP          = 0x03B634BD;
        constexpr uint32_t SkinBones           = 0x65CC1825;
        constexpr uint32_t Bones               = 0x0EB43C77;
        constexpr uint32_t Light               = 0xFFA13B80;
        constexpr uint32_t LightSet            = 0x33552583;
        constexpr uint32_t Camera              = 0x46BF31A7;
    }

    enum class GeometryChannel : uint32_t {
        Position       = 1,
        Normal         = 2,
        Position1      = 3,
        Normal1        = 4,
        Color0         = 5,
        Color1         = 6,
        TexCoord0      = 7,
        TexCoord1      = 8,
        TexCoord2      = 9,
        TexCoord3      = 10,
        TexCoord4      = 11,
        TexCoord5      = 12,
        TexCoord6      = 13,
        TexCoord7      = 14,
        BlendIndices0  = 15,
        BlendIndices1  = 16,
        BlendWeight0   = 17,
        BlendWeight1   = 18,
        PointSize      = 19,
        Binormal0      = 20,
        Tangent0       = 21,
    };

    // The .model dialect. Detected from the file's own header marker PER MODEL, not from the
    // package backend: a Diesel 3.0 crate contains mostly 2.0-format models (verified against
    // the original engine Patch #03, the engine notes). The only decode rule that currently varies by
    // dialect is the geometry channel-TYPE numbering (Diesel 3.0 inserted TEXCOORD8/9, shifting
    // later semantics +2 vs 2.x). To add a new dialect: add an enum value, a detect branch in
    // detectModelFormat, and a remap branch in remapChannelType — the parse core stays put.
    enum class ModelFormat { Diesel2, Diesel3 };

    ModelFormat detectModelFormat(uint32_t headerMarker) {
        // DODB ("DODB", 0x42444F44) is the 3.0-format marker (its header carries a nonzero version
        // field -> the engine leaves channel types in 3.0 numbering). 0xFFFFFFFF or a plain section
        // count is 2.0-format. (the original engine Patch #03 the original engine/the original engine, the engine notes)
        return headerMarker == 0x42444F44u ? ModelFormat::Diesel3 : ModelFormat::Diesel2;
    }

    uint32_t remapChannelType(ModelFormat fmt, uint32_t rawType) {
        // Diesel 3.0 file numbering -> our internal 2.x GeometryChannel numbering. In 3.0, types >14
        // are +2 (TEXCOORD8/9 inserted at 15,16); 2.0 files are already in our numbering. Mirrors the
        // engine's inverse `if (isDiesel2 && type > 14) type += 2`.
        if (fmt == ModelFormat::Diesel3 && rawType > 14) return rawType - 2;
        return rawType;
    }

    namespace {
        // How a channel's raw bytes turn into floats. Mirrors the engine's DXGI format table
        // (itemSize selects a DXGI format, then the format selects a byte size).
        enum class VtxDecode { Float, Unorm8, Snorm16, Half16, Sint16, None };

        struct VtxFormat {
            uint32_t   bytes;   // bytes per vertex for this channel (== the engine's size switch)
            uint8_t    comps;   // component count actually stored
            VtxDecode  kind;
        };

        // Indexed by itemSize (the channel's vertex-format code). This ONE table covers Diesel 2 and 3:
        // 2.x content uses the unpacked float formats (1..4), 3.0 adds the packed ones (5..9).
        //
        // To support a NEW channel format: add a row here (and, if it needs a new decode rule, one
        // case in decodeComps). To support a NEW channel *type* (where the data goes): add a case in
        // the router switch below. The two axes stay independent.
        constexpr VtxFormat VTX_FORMATS[] = {
            /* 0 */ {0,  0, VtxDecode::None},     // invalid (0xFFFFFFFF in the original)
            /* 1 */ {4,  1, VtxDecode::Float},    // R32_FLOAT
            /* 2 */ {8,  2, VtxDecode::Float},    // R32G32_FLOAT        (unpacked UV)
            /* 3 */ {12, 3, VtxDecode::Float},    // R32G32B32_FLOAT     (Position)
            /* 4 */ {16, 4, VtxDecode::Float},    // R32G32B32A32_FLOAT
            /* 5 */ {4,  4, VtxDecode::Unorm8},   // R8G8B8A8_UNORM      (Color)
            /* 6 */ {4,  2, VtxDecode::Sint16},   // R16G16
            /* 7 */ {8,  4, VtxDecode::Snorm16},  // R16G16B16A16_SNORM  (Tangent/Binormal)
            /* 8 */ {4,  4, VtxDecode::Unorm8},   // R8G8B8A8_UNORM      (packed Normal, remap *2-1)
            /* 9 */ {4,  2, VtxDecode::Half16},   // R16G16_FLOAT        (packed UV)
        };

        inline VtxFormat vtxFormat(uint32_t itemSize) {
            return itemSize < std::size(VTX_FORMATS) ? VTX_FORMATS[itemSize] : VtxFormat{0, 0, VtxDecode::None};
        }

        // IEEE half (binary16) -> float, used by the R16G16_FLOAT packed UV format.
        inline float halfToFloat(uint16_t h) {
            uint32_t sign = (h & 0x8000u) << 16;
            uint32_t exp  = (h >> 10) & 0x1F;
            uint32_t man  = h & 0x3FF;
            uint32_t bits;
            if (exp == 0) {
                if (man == 0) { bits = sign; }                 // +/- zero
                else {                                          // subnormal
                    exp = 127 - 15 + 1;
                    while ((man & 0x400) == 0) { man <<= 1; --exp; }
                    man &= 0x3FF;
                    bits = sign | (exp << 23) | (man << 13);
                }
            } else if (exp == 0x1F) {                           // inf / nan
                bits = sign | 0x7F800000u | (man << 13);
            } else {
                bits = sign | ((exp - 15 + 127) << 23) | (man << 13);
            }
            float f;
            std::memcpy(&f, &bits, sizeof(f));
            return f;
        }

        class BinaryReader {
            const uint8_t* m_data;
            size_t m_size;
            size_t m_pos = 0;
        public:
            BinaryReader(const uint8_t* data, size_t size) : m_data(data), m_size(size) {}

            [[nodiscard]] size_t pos() const { return m_pos; }
            [[nodiscard]] size_t size() const { return m_size; }
            // Clamp to the buffer: 3.0 models use different section-type hashes, so a section may
            // be parsed with a mismatched layout and produce a garbage count/offset. Clamping keeps
            // a bad skip/seek from running pos to billions (the "[model] read overflow at pos=...")
            // and lets parsing fail safe (partial/empty model) instead of spamming/hanging.
            void seek(size_t p) { m_pos = (p > m_size) ? m_size : p; }
            [[nodiscard]] size_t remaining() const { return m_pos <= m_size ? m_size - m_pos : 0; }

            template<typename T>
            T read() {
                if (m_pos + sizeof(T) > m_size) {
                    std::fprintf(stderr, "[model] read overflow at pos=%zu size=%zu need=%zu\n",
                                 m_pos, m_size, sizeof(T));
                    std::fflush(stderr);
                    return T{};
                }
                T val;
                std::memcpy(&val, m_data + m_pos, sizeof(T));
                m_pos += sizeof(T);
                return val;
            }

            float readFloat() { return read<float>(); }
            uint8_t readU8() { return read<uint8_t>(); }
            uint16_t readU16() { return read<uint16_t>(); }
            int16_t readI16() { return read<int16_t>(); }
            uint32_t readU32() { return read<uint32_t>(); }
            int32_t readI32() { return read<int32_t>(); }
            uint64_t readU64() { return read<uint64_t>(); }

            void skip(size_t n) { m_pos = (m_pos + n > m_size || m_pos + n < m_pos) ? m_size : m_pos + n; }

            // A count read from a mis-parsed section can be garbage-huge; a value that would need
            // more than the remaining bytes is impossible, so treat it as 0 (skip the section body).
            [[nodiscard]] uint32_t readCount(size_t itemBytes) {
                uint32_t c = readU32();
                if (itemBytes && static_cast<size_t>(c) * itemBytes > remaining()) return 0;
                return c;
            }
        };

        // dataSize decides the layout instead of trusting the animation-ref block to be present:
        //   without it   8 (hash) + 64 (matrix) + 12 (position) + 4 (parent)            =  88
        //   with it      8 + 4 (count) + 12*N   + 64            + 12 + 4                =  92 + 12*N
        // The two never collide, so a mismatch means the count field is not there. Reading it
        // anyway shifted the cursor and the matrix/position came out as plausible-looking garbage —
        // nodes ended up kilometres from their unit, which scattered both the rendered geometry and
        // the physics bodies (both are placed from the node transform).
        Object3DData readObject3D(BinaryReader& r, uint32_t dataSize) {
            Object3DData obj;
            obj.hashName = r.readU64();

            const size_t beforeCount = r.pos();
            const uint32_t maybeCount = r.readU32();
            // dataSize == 0 means the object is embedded in a ModelData section, where its own size
            // is unknown. Fall back to what the value looks like: a count is a small integer, while
            // the alternative reading is matrix[0][0] — a float, i.e. a huge bit pattern (1.0f is
            // 0x3F800000). Anything not obviously a count is treated as the matrix.
            //
            // Tried disambiguating maybeCount==0 (collides with matrix[0][0]==0.0f exactly) by
            // scoring which reading gives unit-length-ish basis rows — REVERTED: plenty of real
            // nodes carry non-unit scale in that matrix, so the "no anim block" reading legitimately
            // fails the unit-length check too, and the scorer picked "has anim block" instead, eating
            // 4 bytes it shouldn't and cascading a growing read-offset through the rest of the file
            // (mass "[model] overread" errors, every model gone). Back to the plain heuristic.
            const bool hasAnimBlock = dataSize ? (92ull + 12ull * maybeCount == dataSize)
                                               : (maybeCount <= 8);
            if (hasAnimBlock) {
                obj.animSectionIds.reserve(maybeCount);
                for (uint32_t i = 0; i < maybeCount; i++) {
                    obj.animSectionIds.push_back(r.readU32());
                    r.readU64();  // reserved
                }
            } else {
                r.seek(beforeCount);  // no anim block — the matrix starts right away
            }

            for (float& v : obj.transform)
                v = r.readFloat();

            obj.position[0] = r.readFloat();
            obj.position[1] = r.readFloat();
            obj.position[2] = r.readFloat();

            obj.parentId = r.readU32();
            return obj;
        }

        // Section Light (0xFFA13B80). Light derives from SceneNode in the original, so the section
        // opens with the ordinary node block; see LightData for the evidence and for what is left
        // undecoded.
        //
        // readObject3D is called with dataSize 0 on purpose. Its "is there an animation block?"
        // test compares the section size against the SceneNode layout, and a Light section is
        // larger than any SceneNode — passing the real size would fail that test and silently take
        // the wrong branch. Zero selects the value-shape heuristic instead, which is what the
        // other embedded (size-unknown) node reader uses.
        LightData parseLight(BinaryReader& r, const size_t dataOffset, const uint32_t dataSize) {
            LightData light;
            light.object3d = readObject3D(r, 0);

            // Field order matches the on-disk layout; see LightData for what is and is not named.
            light.enable = r.readU8() != 0;
            light.kind = r.readU32();
            for (float& c : light.color) c = r.readFloat();
            light.multiplier = r.readFloat();
            light.nearRange = r.readFloat();
            light.farRange = r.readFloat();
            light.spotAngleStart = r.readFloat();
            light.spotAngleEnd = r.readFloat();
            light.flags = r.readU32();

            const size_t consumed = r.pos() - dataOffset;
            light.trailingBytes = consumed < dataSize
                                      ? static_cast<uint32_t>(dataSize - consumed)
                                      : 0u;
            return light;
        }

        // Embedded single-node track (sections AnimPosition/AnimRotation) decoded
        // straight into the neutral animation::Track type.
        animation::Track parseAnimTrack(BinaryReader& r, bool isRotation) {
            animation::Track t;
            t.interpolation = animation::Interpolation::Linear;
            t.boneNameHash = r.readU64(); // name (the empty Idstring in shipped data)
            const uint32_t flags = r.readU32();
            t.enabled = (flags & 1u) == 0; // bit 0: disabled
            t.loop = (flags & 2u) != 0;    // bit 1: authored loop
            t.startTime = r.readFloat();
            t.duration = r.readFloat();
            const size_t keyBytes = isRotation ? 20 : 16;
            const uint32_t count = r.readCount(keyBytes);
            if (isRotation) {
                t.rotationKeys.reserve(count);
                for (uint32_t i = 0; i < count; i++) {
                    animation::RotationKey key;
                    key.time = r.readFloat();
                    key.x = r.readFloat();
                    key.y = r.readFloat();
                    key.z = r.readFloat();
                    key.w = r.readFloat();
                    t.rotationKeys.push_back(key);
                }
            } else {
                t.positionKeys.reserve(count);
                for (uint32_t i = 0; i < count; i++) {
                    animation::TranslationKey key;
                    key.time = r.readFloat();
                    key.x = r.readFloat();
                    key.y = r.readFloat();
                    key.z = r.readFloat();
                    t.positionKeys.push_back(key);
                }
            }
            return t;
        }

        GeometryData parseGeometry(BinaryReader& r, ModelFormat fmt) {
            GeometryData geo;
            geo.vertexCount = r.readCount(4);   // >= 4 bytes per vertex across channels
            uint32_t headerCount = r.readCount(8); // each channel header: 2x u32

            struct ChannelHeader {
                uint32_t itemSize;
                GeometryChannel type;
            };
            std::vector<ChannelHeader> channels(headerCount);
            for (auto& ch : channels) {
                ch.itemSize = r.readU32();
                // Map the file's raw channel type into our internal (2.x) GeometryChannel numbering
                // per the model's dialect. Diesel 3.0 inserted TEXCOORD8/9 (types 15,16), shifting
                // later semantics +2 (BLENDINDICES0=17, BLENDWEIGHT0=19, BINORMAL0=22, TANGENT0=23);
                // remapChannelType undoes that for 3.0 files and is identity for 2.0. Without it,
                // 3.0 skinning reads indices/weights from the wrong channels and the mesh scatters.
                ch.type = static_cast<GeometryChannel>(remapChannelType(fmt, r.readU32()));
            }


            for (auto& ch : channels) {
                const VtxFormat fmt = vtxFormat(ch.itemSize);
                const uint32_t bytesPerItem = fmt.bytes;
                // Geometry is PLANAR: each channel occupies exactly bytesPerItem*vertexCount bytes.
                // Snapshot the start and hard-seek to the block end after handling, so a channel we
                // decode partially (e.g. a packed 4-byte normal) never desyncs the reader.
                const size_t chStart = r.pos();

                // Decode ONE vertex's components (up to 4) as floats, per the channel's FORMAT.
                // Unpacked (Float) covers Diesel 2; packed (Unorm8/Snorm16/Half16) covers Diesel 3.
                auto decodeComps = [&]() -> std::array<float, 4> {
                    std::array<float, 4> c{0.f, 0.f, 0.f, 0.f};
                    const uint8_t n = fmt.comps;
                    switch (fmt.kind) {
                        case VtxDecode::Float:   for (uint8_t k = 0; k < n; k++) c[k] = r.readFloat(); break;
                        case VtxDecode::Unorm8:  for (uint8_t k = 0; k < n; k++) c[k] = r.readU8() / 255.f; break;
                        case VtxDecode::Snorm16: for (uint8_t k = 0; k < n; k++) c[k] = std::max(r.readI16() / 32767.f, -1.f); break;
                        case VtxDecode::Half16:  for (uint8_t k = 0; k < n; k++) c[k] = halfToFloat(r.readU16()); break;
                        case VtxDecode::Sint16:  for (uint8_t k = 0; k < n; k++) c[k] = static_cast<float>(r.readI16()); break;
                        case VtxDecode::None:    break;
                    }
                    return c;
                };
                // Directional channels (normal/tangent/binormal) stored as UNORM hold [0,1] and the
                // shader remaps to [-1,1]; SNORM/float are already signed. Do that remap on the CPU.
                const bool unormDir = (fmt.kind == VtxDecode::Unorm8);
                auto asDir = [&](const std::array<float, 4>& c) -> std::array<float, 3> {
                    if (unormDir) return {c[0] * 2.f - 1.f, c[1] * 2.f - 1.f, c[2] * 2.f - 1.f};
                    return {c[0], c[1], c[2]};
                };

                switch (ch.type) {
                    case GeometryChannel::Position:
                        if (fmt.comps >= 3) {
                            geo.positions.reserve(geo.vertexCount);
                            for (uint32_t i = 0; i < geo.vertexCount; i++) {
                                auto c = decodeComps();
                                geo.positions.push_back({c[0], c[1], c[2]});
                            }
                        }
                        break;

                    case GeometryChannel::Normal:
                        if (fmt.comps >= 3) {
                            geo.normals.reserve(geo.vertexCount);
                            for (uint32_t i = 0; i < geo.vertexCount; i++)
                            { auto d = asDir(decodeComps()); geo.normals.push_back({d[0], d[1], d[2]}); }
                        }
                        break;

                    case GeometryChannel::TexCoord0:
                        if (fmt.comps >= 2) {
                            geo.uvs.reserve(geo.vertexCount);
                            for (uint32_t i = 0; i < geo.vertexCount; i++) {
                                // UVs are stored D3D9-style (top-left origin); Diligent uses the
                                // same convention, so read them as-is. (The original's vertex path
                                // does not flip V either — the original engine.)
                                auto c = decodeComps();
                                geo.uvs.emplace_back(c[0], c[1]);
                            }
                        }
                        break;

                    case GeometryChannel::Binormal0:
                        if (fmt.comps >= 3) {
                            geo.binormals.reserve(geo.vertexCount);
                            for (uint32_t i = 0; i < geo.vertexCount; i++)
                            { auto d = asDir(decodeComps()); geo.binormals.push_back({d[0], d[1], d[2]}); }
                        }
                        break;

                    case GeometryChannel::Tangent0:
                        if (fmt.comps >= 3) {
                            geo.tangents.reserve(geo.vertexCount);
                            for (uint32_t i = 0; i < geo.vertexCount; i++)
                            { auto d = asDir(decodeComps()); geo.tangents.push_back({d[0], d[1], d[2]}); }
                        }
                        break;

                    case GeometryChannel::BlendIndices0:
                        // PD2/Diesel stores 4 bone indices as 4x uint16 (8 bytes). The item
                        // "size" is a COMPONENT COUNT, so bytesPerItem == ITEM_SIZES[2] == 8.
                        // (Confirmed against the community model tool: GeometryWeightGroups =
                        // 4x ReadUInt16.) Older/other models may use 4x u32 (16) or packed u8 (4).
                        geo.hasBones = true;
                        geo.blendIndices.resize(geo.vertexCount, {0, 0, 0, 0});
                        if (bytesPerItem == 8) {
                            for (uint32_t i = 0; i < geo.vertexCount; i++)
                                geo.blendIndices[i] = {r.readU16(), r.readU16(), r.readU16(), r.readU16()};
                        } else if (bytesPerItem == 16) {
                            for (uint32_t i = 0; i < geo.vertexCount; i++)
                                geo.blendIndices[i] = {r.readU32(), r.readU32(), r.readU32(), r.readU32()};
                        } else if (bytesPerItem == 4) {
                            for (uint32_t i = 0; i < geo.vertexCount; i++) {
                                uint32_t packed = r.readU32();
                                geo.blendIndices[i] = {packed & 0xFF, (packed >> 8) & 0xFF,
                                                       (packed >> 16) & 0xFF, (packed >> 24) & 0xFF};
                            }
                        } else {
                            r.skip(static_cast<size_t>(bytesPerItem) * geo.vertexCount);
                        }
                        break;

                    case GeometryChannel::BlendWeight0:
                        // Weights: Float formats give the raw weights; UNORM8 gives them as
                        // bytes/255. Both are already normalized [0,1] and sum to 1; unstored
                        // components stay 0 (matches the community tool). decodeComps handles both.
                        geo.hasBones = true;
                        geo.blendWeights.resize(geo.vertexCount, {0.f, 0.f, 0.f, 0.f});
                        for (uint32_t i = 0; i < geo.vertexCount; i++)
                            geo.blendWeights[i] = decodeComps();
                        break;

                    case GeometryChannel::BlendIndices1:
                    case GeometryChannel::BlendWeight1:
                        r.skip(static_cast<size_t>(bytesPerItem) * geo.vertexCount);
                        break;

                    // Channels we don't consume (vertex colors, extra UV sets, Position1/Normal1,
                    // point size, …) are skipped by the seek-wrap below.
                    default:
                        break;
                }

                // Force this channel to occupy exactly its planar block (see Diesel the original engine,
                // offset += size*count), regardless of how many bytes the case above consumed —
                // keeps the reader in sync for packed/partially-decoded channels.
                r.seek(chStart + static_cast<size_t>(bytesPerItem) * geo.vertexCount);
            }

            geo.hashName = r.readU64();
            return geo;
        }

        TopologyData parseTopology(BinaryReader& r) {
            TopologyData topo;
            r.readU32(); // unknown1
            uint32_t indexCount = r.readCount(2); // u16 indices
            uint32_t faceCount = indexCount / 3;
            topo.faces.reserve(faceCount);
            for (uint32_t i = 0; i < faceCount; i++) {
                uint16_t a = r.readU16(), b = r.readU16(), c = r.readU16();
                topo.faces.push_back({a, b, c});
            }

            uint32_t count2 = r.readCount(1);
            r.skip(count2);
            topo.hashName = r.readU64();
            return topo;
        }

        PassthroughGPData parsePassthroughGP(BinaryReader& r) {
            PassthroughGPData pt;
            pt.geometryId = r.readU32();
            pt.topologyId = r.readU32();
            return pt;
        }

        MaterialData parseMaterial(BinaryReader& r) {
            MaterialData mat;
            mat.hashName = r.readU64();
            return mat;
        }

        MaterialGroupData parseMaterialGroup(BinaryReader& r) {
            MaterialGroupData grp;
            uint32_t count = r.readCount(sizeof(uint32_t));
            grp.materialIds.reserve(count);
            for (uint32_t i = 0; i < count; i++)
                grp.materialIds.push_back(r.readU32());
            return grp;
        }

        render::SkinBonesData parseSkinBones(BinaryReader& r) {
            // SkinBones is-a dsl::Bones; the base Bones data is serialized FIRST (
            // the original engine reads it from THIS section stream — my earlier "separate archive"
            // note was wrong). Layout (corroborated by the original engine + community tool):
            //   --- Bones base (bone_mappings, one per RenderAtom) ---
            //   u32 mappingCount; for each: { u32 boneCount; u32 boneIndices[boneCount] }
            //   --- SkinBones ---
            //   u32 rootObjectId (section id); u32 count;
            //   u32 objects[count] (SECTION IDs of bone Object3Ds);
            //   mat4 inverseBindPose[count]; mat4 globalSkinTransform
            // (Skipping the base mapping data earlier made us read those bone-index lists as
            // boneObjectIds — the bogus 0,1,2,... values.)
            render::SkinBonesData sb;

            // Bones base: per-RenderAtom bone-index mappings (skipped for now — used only for
            // the per-atom blend-index remap, which is identity in the data we've seen).
            const uint32_t mappingCount = r.readCount(4);
            sb.boneMappings.resize(mappingCount);
            for (uint32_t i = 0; i < mappingCount; i++) {
                const uint32_t boneCount = r.readCount(4);
                sb.boneMappings[i].resize(boneCount);
                for (uint32_t j = 0; j < boneCount; j++) sb.boneMappings[i][j] = r.readU32();
            }

            sb.rootObjectId = r.readU32();
            const uint32_t count = r.readCount(4);
            sb.boneObjectIds.resize(count);
            for (uint32_t i = 0; i < count; i++)
                sb.boneObjectIds[i] = r.readU32(); // section ids
            sb.inverseBindPoses.resize(count);
            for (uint32_t i = 0; i < count; i++)
                for (int j = 0; j < 16; j++)
                    sb.inverseBindPoses[i].m[j] = r.readFloat();
            for (int j = 0; j < 16; j++)
                sb.globalSkinTransform.m[j] = r.readFloat();
            return sb;
        }

        ModelSectionData parseModelSection(BinaryReader& r) {
            ModelSectionData model;
            model.object3d = readObject3D(r, 0); // embedded: size unknown, see the heuristic there
            model.version = r.readU32();

            if (model.version == 6) {
                model.boundsMin = {r.readFloat(), r.readFloat(), r.readFloat()};
                model.boundsMax = {r.readFloat(), r.readFloat(), r.readFloat()};
                r.readFloat(); // v6_unknown7
                r.readU32();   // v6_unknown8
            } else {
                model.passthroughGPId = r.readU32();
                model.topologyIPId = r.readU32();

                uint32_t atomCount = r.readCount(20);
                model.renderAtoms.reserve(atomCount);
                for (uint32_t i = 0; i < atomCount; i++) {
                    RenderAtom atom;
                    atom.baseVertex = r.readU32();
                    atom.triangleCount = r.readU32();
                    atom.baseIndex = r.readU32();
                    atom.geometrySliceLength = r.readU32();
                    atom.materialId = r.readU32();
                    model.renderAtoms.push_back(atom);
                }

                model.materialGroupId = r.readU32();
                model.lightsetId = r.readU32();
                model.propertiesBitmap = r.readU32();

                model.boundsMin = {r.readFloat(), r.readFloat(), r.readFloat()};
                model.boundsMax = {r.readFloat(), r.readFloat(), r.readFloat()};

                model.boundingRadius = r.readFloat();
                r.readU32(); // unknown13
                model.skinbonesId = r.readU32();
            }

            return model;
        }
    }

    std::optional<render::model::ModelAsset> parseDieselModel(std::span<const uint8_t> data) {
        if (data.size() < 4) return std::nullopt;

        BinaryReader r(data.data(), data.size());

        // Original header logic ( the original engine):
        //   read first 4 bytes → sectionCount
        //   if sectionCount == 0xFFFFFFFF → extended header: read filesize, then real sectionCount
        //   if sectionCount == 0x42444F44 ("DODB") → read extra u32, then filesize, then sectionCount
        //   else → those 4 bytes ARE the section count (simple header, no marker)
        // The first u32 (marker) also selects the dialect PER MODEL (DODB => 3.0, else 2.0) — a 3.0
        // crate holds mostly 2.0-format models, so this must come from the file, not the package.
        const uint32_t marker = r.readU32();
        const ModelFormat fmt = detectModelFormat(marker);
        uint32_t sectionCount = marker;
        if (sectionCount == 0xFFFFFFFF) {
            r.readU32(); // filesize (extended header)
            sectionCount = r.readU32();
        } else if (sectionCount == 0x42444F44) {
            r.readU32(); // data/version field
            r.readU32(); // filesize
            sectionCount = r.readU32();
        }
        if (sectionCount > (r.remaining() / 12) + 1) {
            std::fprintf(stderr, "[model] unreasonable section count %u (remaining=%zu)\n",
                         sectionCount, r.remaining());
            return std::nullopt;
        }

        render::model::ModelAsset model;
        model.headers.reserve(sectionCount);

        for (uint32_t i = 0; i < sectionCount; i++) {
            if (r.remaining() < 12) break;
            SectionHeader hdr;
            hdr.type = r.readU32();
            hdr.id = r.readU32();
            hdr.dataSize = r.readU32();
            hdr.dataOffset = r.pos();
            if (hdr.dataOffset + hdr.dataSize > r.size()) {
                std::fprintf(stderr, "[model] section %u overflow: type=0x%08X id=0x%08X "
                             "dataSize=%u offset=%zu fileSize=%zu\n",
                             i, hdr.type, hdr.id, hdr.dataSize, hdr.dataOffset, r.size());
                break;
            }
            model.headers.push_back(hdr);
            r.seek(hdr.dataOffset + hdr.dataSize);
        }

        for (auto& hdr : model.headers) {
            r.seek(hdr.dataOffset);

            switch (hdr.type) {
                // The engine's Geometry-class predicate (2.x the original engine / 3.0 the original engine) accepts
                // three hashes and normalizes them all to 0x7AB072D3. GeometryVariant1/2 are routed
                // here too, but their byte layout is NOT verified identical — log if one actually
                // appears so we notice a mismatch instead of silently misparsing.
                case SectionTag::GeometryVariant1:
                case SectionTag::GeometryVariant2:
                    std::fprintf(stderr, "[model] geometry-variant 0x%08X id=0x%08X -> parseGeometry (UNVERIFIED layout)\n",
                                 hdr.type, hdr.id);
                    [[fallthrough]];
                case SectionTag::Geometry:
                    model.geometries[hdr.id] = parseGeometry(r, fmt);
                    break;

                case SectionTag::Topology:
                    model.topologies[hdr.id] = parseTopology(r);
                    break;

                case SectionTag::ModelData:
                    model.models[hdr.id] = parseModelSection(r);
                    break;

                case SectionTag::PassthroughGP:
                    model.passthroughs[hdr.id] = parsePassthroughGP(r);
                    break;

                case SectionTag::Object3D:
                    model.objects[hdr.id] = readObject3D(r, hdr.dataSize);
                    break;

                case SectionTag::Light:
                    model.lights[hdr.id] = parseLight(r, hdr.dataOffset, hdr.dataSize);
                    break;

                case SectionTag::Material:
                    model.materials[hdr.id] = parseMaterial(r);
                    break;

                case SectionTag::MaterialGroup:
                    model.materialGroups[hdr.id] = parseMaterialGroup(r);
                    break;

                case SectionTag::SkinBones:
                    model.skinBones[hdr.id] = parseSkinBones(r);
                    break;

                case SectionTag::AnimPosition:
                    model.animTracks[hdr.id] = parseAnimTrack(r, false);
                    break;

                case SectionTag::AnimRotation:
                    model.animTracks[hdr.id] = parseAnimTrack(r, true);
                    break;

                default:
                    break;
            }
            if (r.pos() > hdr.dataOffset + hdr.dataSize) {
                std::fprintf(stderr, "[model] section type=0x%08X id=0x%08X overread by %zu bytes\n",
                             hdr.type, hdr.id, r.pos() - (hdr.dataOffset + hdr.dataSize));
            }
        }

        return model;
    }

    std::optional<render::model::ModelAsset> decodeDieselModel(std::span<const uint8_t> data) {
        return parseDieselModel(data);
    }

    void registerDieselModelDecoder() {
        render::model::registerModelDecoder("diesel", &decodeDieselModel);
    }
}
