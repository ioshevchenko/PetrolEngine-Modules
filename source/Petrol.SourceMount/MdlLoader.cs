using System.Buffers.Binary;
using System.Text;

namespace Petrol.SourceMount;

public sealed class MdlTextureRecord
{
    public string Name { get; init; } = string.Empty;
    public int Flags { get; init; }
    public int Used { get; init; }
}

public sealed class MdlPart
{
    public required string MaterialPath { get; init; }
    public required ModelBuilder Geometry { get; init; }
    public int TriangleCount { get; init; }
}

// Parses Source studio models (.mdl + .vvd + .dx90.vtx). Model geometry is converted from
// Source inches to PetrolEngine centimetres while preserving clockwise winding and normals.
public sealed class MdlModel
{
    private readonly Vec3[] _positions;
    private readonly Vec3[] _normals;
    private readonly Vec2[] _uvs;
    private readonly Vec3[]? _tangents;
    private readonly Vec3[]? _binormals;
    private readonly BlendIndex4[]? _blendIndices;
    private readonly BlendWeight4[]? _blendWeights;
    private readonly bool _hasBones;
    private readonly List<MdlTriangle> _triangles;
    private readonly string[] _materialPaths;
    private readonly int[] _skinRefs;
    private readonly List<int[]> _skinFamilies;

    internal MdlModel(string sourcePath, string name, int version, int checksum,
        IReadOnlyList<string> cdMaterials, IReadOnlyList<MdlTextureRecord> textures,
        IReadOnlyList<IReadOnlyList<int>> skinFamilies, Vec3[] positions, Vec3[] normals,
        Vec2[] uvs, Vec3[]? tangents, Vec3[]? binormals, BlendIndex4[]? blendIndices,
        BlendWeight4[]? blendWeights, bool hasBones, List<MdlTriangle> triangles,
        string[] materialPaths, int[] skinRefs)
    {
        SourcePath = sourcePath;
        Name = name;
        Version = version;
        Checksum = checksum;
        CdMaterials = cdMaterials;
        Textures = textures;
        SkinFamilies = skinFamilies;
        _positions = positions;
        _normals = normals;
        _uvs = uvs;
        _tangents = tangents;
        _binormals = binormals;
        _blendIndices = blendIndices;
        _blendWeights = blendWeights;
        _hasBones = hasBones;
        _triangles = triangles;
        _materialPaths = materialPaths;
        _skinRefs = skinRefs;
        _skinFamilies = skinFamilies.Select(family => family.ToArray()).ToList();
    }

    public string SourcePath { get; }
    public string Name { get; }
    public int Version { get; }
    public int Checksum { get; }
    public IReadOnlyList<string> CdMaterials { get; }
    public IReadOnlyList<MdlTextureRecord> Textures { get; }
    public IReadOnlyList<IReadOnlyList<int>> SkinFamilies { get; }
    public int VertexCount => _positions.Length;
    public int TriangleCount => _triangles.Count;
    // Resolved material resource paths indexed like Textures.
    public IReadOnlyList<string> MaterialPaths => _materialPaths;

    public string? ResolveMaterialPath(int materialSlot, int skin = 0)
    {
        var textureIndex = materialSlot;
        if (_skinFamilies.Count > 0)
        {
            var family = _skinFamilies[skin >= 0 && skin < _skinFamilies.Count ? skin : 0];
            if (materialSlot >= 0 && materialSlot < family.Length)
                textureIndex = family[materialSlot];
        }
        if (textureIndex < 0 || textureIndex >= _materialPaths.Length) return null;
        return _materialPaths[textureIndex];
    }

    // Builds scene-ready geometry parts grouped by material and chunked to obey
    // ModelBuilder.MaxVertices.
    public IReadOnlyList<MdlPart> BuildParts(int skin = 0)
    {
        var groups = new List<(string Material, List<MdlTriangle> Triangles)>();
        var groupByMaterial = new Dictionary<string, int>(StringComparer.OrdinalIgnoreCase);
        foreach (var triangle in _triangles)
        {
            var material = ResolveMaterialPath(triangle.MaterialIndex, skin) ?? "materials/default";
            if (!groupByMaterial.TryGetValue(material, out var groupIndex))
            {
                groupIndex = groups.Count;
                groupByMaterial[material] = groupIndex;
                groups.Add((material, new List<MdlTriangle>()));
            }
            groups[groupIndex].Triangles.Add(triangle);
        }

        var parts = new List<MdlPart>();
        foreach (var (material, triangles) in groups)
        {
            if (triangles.Count == 0) continue;
            var geometry = new ModelBuilder { Name = material };
            var map = new Dictionary<int, uint>();
            var chunkTriangleCount = 0;
            void Flush()
            {
                if (chunkTriangleCount == 0) return;
                geometry.AddMaterial(material, 0u, (uint)chunkTriangleCount);
                parts.Add(new MdlPart
                {
                    MaterialPath = material,
                    Geometry = geometry,
                    TriangleCount = chunkTriangleCount,
                });
                geometry = new ModelBuilder { Name = material };
                map.Clear();
                chunkTriangleCount = 0;
            }

            foreach (var triangle in triangles)
            {
                // At most three new vertices can be introduced by one triangle.
                var newVertices = 0;
                foreach (var index in new[] { triangle.A, triangle.B, triangle.C })
                    if (!map.ContainsKey(index)) newVertices++;
                if (geometry.Positions.Count + newVertices > ModelBuilder.MaxVertices)
                    Flush();

                uint Local(int globalIndex)
                {
                    if (map.TryGetValue(globalIndex, out var local)) return local;
                    local = (uint)geometry.Positions.Count;
                    map[globalIndex] = local;
                    AddVertex(geometry, globalIndex);
                    return local;
                }

                var a = Local(triangle.A);
                var b = Local(triangle.B);
                var c = Local(triangle.C);
                geometry.AddTriangle(a, b, c);
                chunkTriangleCount++;
            }
            Flush();
        }
        return parts;
    }

    // Builds one catalog ModelBuilder. Throws when the referenced unique vertices exceed
    // ModelBuilder.MaxVertices; scene prop emission uses BuildParts so large models split.
    public ModelBuilder BuildModelBuilder(int skin = 0)
    {
        var builder = new ModelBuilder { Name = Name };
        var map = new Dictionary<int, uint>();
        var groups = new List<(string Material, List<MdlTriangle> Triangles)>();
        var groupIndexByMaterial = new Dictionary<string, int>(StringComparer.OrdinalIgnoreCase);

        foreach (var triangle in _triangles)
        {
            var material = ResolveMaterialPath(triangle.MaterialIndex, skin) ?? "materials/default";
            if (!groupIndexByMaterial.TryGetValue(material, out var groupIndex))
            {
                groupIndex = groups.Count;
                groupIndexByMaterial[material] = groupIndex;
                groups.Add((material, new List<MdlTriangle>()));
            }
            groups[groupIndex].Triangles.Add(triangle);
        }

        if (_triangles.Count == 0)
            throw new InvalidDataException($"MDL '{SourcePath}' contains no renderable triangles.");
        var triangleCount = 0u;
        foreach (var (material, triangles) in groups)
        {
            var firstTriangle = triangleCount;
            foreach (var triangle in triangles)
            {
                uint Local(int globalIndex)
                {
                    if (map.TryGetValue(globalIndex, out var local)) return local;
                    if (builder.Positions.Count >= ModelBuilder.MaxVertices)
                        throw new InvalidOperationException(
                            $"MDL '{SourcePath}' exceeds {ModelBuilder.MaxVertices} vertices.");
                    local = (uint)builder.Positions.Count;
                    map[globalIndex] = local;
                    AddVertex(builder, globalIndex);
                    return local;
                }

                var a = Local(triangle.A);
                var b = Local(triangle.B);
                var c = Local(triangle.C);
                builder.AddTriangle(a, b, c);
                triangleCount++;
            }
            builder.AddMaterial(material, firstTriangle, triangleCount - firstTriangle);
        }
        return builder;
    }

    internal void AddVertex(ModelBuilder builder, int globalIndex)
    {
        if (globalIndex < 0 || globalIndex >= _positions.Length)
            throw new InvalidDataException($"MDL '{SourcePath}' index {globalIndex} is out of range.");
        builder.Positions.Add(_positions[globalIndex]);
        builder.Normals.Add(_normals[globalIndex]);
        builder.Uvs.Add(_uvs[globalIndex]);
        if (_tangents is not null && _binormals is not null)
        {
            builder.Tangents.Add(_tangents[globalIndex]);
            builder.Binormals.Add(_binormals[globalIndex]);
        }
        if (_hasBones && _blendIndices is not null && _blendWeights is not null)
        {
            builder.BlendIndices.Add(_blendIndices[globalIndex]);
            builder.BlendWeights.Add(_blendWeights[globalIndex]);
            builder.HasBones = true;
        }
    }

    internal readonly record struct MdlTriangle(int MaterialIndex, int A, int B, int C);
}

public static class MdlLoader
{
    public const float SourceUnitsToEngine = 2.54f;
    private const int MdlHeaderSize = 244;
    private const int TextureRecordSize = 64;
    private const int BodyPartRecordSize = 16;
    private const int ModelRecordSize = 148;
    private const int MeshRecordSize = 116;
    private const int VvdHeaderSize = 64;
    private const int VvdVertexSize = 48;
    private const int VvdFixupSize = 12;
    private const int VvdTangentSize = 16;
    private const int VtxHeaderSize = 36;
    private const int VtxBodyPartSize = 8;
    private const int VtxModelSize = 8;
    private const int VtxModelLodSize = 12;
    private const int VtxMeshSize = 9;
    private const int VtxStripGroupSize = 25;
    private const int VtxStripSize = 27;
    private const int VtxVertexSize = 9;

    public static ModelBuilder LoadModel(SourceFileSystem fileSystem, string mdlResourcePath,
        int skin = 0) => Load(fileSystem, mdlResourcePath).BuildModelBuilder(skin);

    public static IReadOnlyList<MdlPart> LoadParts(SourceFileSystem fileSystem,
        string mdlResourcePath, int skin = 0) =>
        Load(fileSystem, mdlResourcePath).BuildParts(skin);

    public static MdlModel Load(SourceFileSystem fileSystem, string mdlResourcePath)
    {
        ArgumentNullException.ThrowIfNull(fileSystem);
        ArgumentException.ThrowIfNullOrWhiteSpace(mdlResourcePath);

        var normalized = mdlResourcePath.Replace('\\', '/').Trim().TrimStart('/').ToLowerInvariant();
        if (!normalized.EndsWith(".mdl", StringComparison.Ordinal))
            normalized += ".mdl";
        var basePath = normalized[..^4];
        var mdlBytes = fileSystem.ReadAllBytes(normalized)
            ?? throw new FileNotFoundException($"MDL '{normalized}' was not found.");
        var vvdBytes = fileSystem.ReadAllBytes(basePath + ".vvd")
            ?? throw new FileNotFoundException($"VVD '{basePath}.vvd' was not found.");
        var vtxPath = basePath + ".dx90.vtx";
        var vtxBytes = fileSystem.ReadAllBytes(vtxPath);
        if (vtxBytes is null)
        {
            vtxPath = basePath + ".vtx";
            vtxBytes = fileSystem.ReadAllBytes(vtxPath)
                ?? throw new FileNotFoundException($"VTX '{basePath}.dx90.vtx' was not found.");
        }

        var mdl = ParseMdl(mdlBytes, basePath);
        var rotateNonStaticPropZ90 = (mdl.Flags & StudioHdrFlagsStaticProp) == 0 && mdl.NumBones > 0;
        var vvd = ParseVvd(vvdBytes, mdl.Checksum, rotateNonStaticPropZ90);
        var triangles = ParseVtx(vtxBytes, mdl, vvd.VertexCount);
        var materialPaths = ResolveMaterialPaths(mdl.Textures, mdl.CdMaterials, fileSystem);
        var skinFamilies = ParseSkinFamilies(mdl.SkinFamilies);
        return new MdlModel(basePath, mdl.Name, mdl.Version, mdl.Checksum, mdl.CdMaterials,
            mdl.Textures, skinFamilies, vvd.Positions, vvd.Normals, vvd.Uvs,
            vvd.Tangents, vvd.Binormals, vvd.BlendIndices, vvd.BlendWeights, vvd.HasBones,
            triangles, materialPaths, mdl.SkinRef);
    }

    private const int StudioHdrFlagsStaticProp = 0x10;

    private sealed class ParsedMdl
    {
        public string Name = string.Empty;
        public int Version;
        public int Checksum;
        public int Flags;
        public int NumBones;
        public List<string> CdMaterials = new();
        public List<MdlTextureRecord> Textures = new();
        public int[] SkinRef = Array.Empty<int>();
        public List<List<int>> SkinFamilies = new();
        public List<ParsedBodyPart> BodyParts = new();
    }

    private sealed class ParsedBodyPart
    {
        public int Index;
        public List<ParsedModel> Models = new();
    }

    private sealed class ParsedModel
    {
        public int BodyPartIndex;
        public int ModelIndex;
        public int BaseVertex;
        public int TangentBase;
        public List<ParsedMesh> Meshes = new();
    }

    private sealed class ParsedMesh
    {
        public int MaterialIndex;
        public int VertexOffset;
        public int VertexCount;
    }

    private static ParsedMdl ParseMdl(byte[] data, string sourcePath)
    {
        if (data.Length < MdlHeaderSize)
            throw new InvalidDataException($"MDL '{sourcePath}' is too short.");
        if (data[0] != (byte)'I' || data[1] != (byte)'D' || data[2] != (byte)'S' || data[3] != (byte)'T')
            throw new InvalidDataException($"MDL '{sourcePath}' has a bad IDST signature.");
        var version = BinaryPrimitives.ReadInt32LittleEndian(data.AsSpan(4, 4));
        if (version is < 44 or > 49)
            throw new NotSupportedException($"Unsupported MDL version {version} in '{sourcePath}'.");

        var mdl = new ParsedMdl
        {
            Name = ReadFixedString(data, 12, 64),
            Version = version,
            Checksum = BinaryPrimitives.ReadInt32LittleEndian(data.AsSpan(8, 4)),
            Flags = BinaryPrimitives.ReadInt32LittleEndian(data.AsSpan(152, 4)),
            NumBones = BinaryPrimitives.ReadInt32LittleEndian(data.AsSpan(156, 4)),
        };

        var numTextures = BinaryPrimitives.ReadInt32LittleEndian(data.AsSpan(204, 4));
        var textureIndex = BinaryPrimitives.ReadInt32LittleEndian(data.AsSpan(208, 4));
        if (numTextures < 0 || textureIndex < 0 ||
            (long)numTextures * TextureRecordSize > data.Length - textureIndex)
            throw new InvalidDataException($"MDL '{sourcePath}' has an invalid texture table.");
        for (var i = 0; i < numTextures; i++)
        {
            var recordOffset = textureIndex + i * TextureRecordSize;
            var nameOffset = BinaryPrimitives.ReadInt32LittleEndian(data.AsSpan(recordOffset, 4));
            var name = string.Empty;
            if (nameOffset >= 0 && recordOffset + nameOffset < data.Length)
                name = ReadCString(data, recordOffset + nameOffset);
            mdl.Textures.Add(new MdlTextureRecord
            {
                Name = name,
                Flags = BinaryPrimitives.ReadInt32LittleEndian(data.AsSpan(recordOffset + 4, 4)),
                Used = BinaryPrimitives.ReadInt32LittleEndian(data.AsSpan(recordOffset + 8, 4)),
            });
        }

        var numCdTextures = BinaryPrimitives.ReadInt32LittleEndian(data.AsSpan(212, 4));
        var cdTextureIndex = BinaryPrimitives.ReadInt32LittleEndian(data.AsSpan(216, 4));
        if (numCdTextures < 0 || cdTextureIndex < 0 ||
            (long)numCdTextures * 4 > data.Length - cdTextureIndex)
            throw new InvalidDataException($"MDL '{sourcePath}' has an invalid cdmaterials table.");
        for (var i = 0; i < numCdTextures; i++)
        {
            var offset = BinaryPrimitives.ReadInt32LittleEndian(
                data.AsSpan(cdTextureIndex + i * 4, 4));
            if (offset < 0 || offset >= data.Length) continue;
            var cd = ReadCString(data, offset).Replace('\\', '/').Trim().Trim('/');
            if (cd.Length > 0) mdl.CdMaterials.Add(cd);
        }

        var numSkinRef = BinaryPrimitives.ReadInt32LittleEndian(data.AsSpan(220, 4));
        var numSkinFamilies = BinaryPrimitives.ReadInt32LittleEndian(data.AsSpan(224, 4));
        var skinIndex = BinaryPrimitives.ReadInt32LittleEndian(data.AsSpan(228, 4));
        if (numSkinRef < 0 || numSkinFamilies < 0)
            throw new InvalidDataException($"MDL '{sourcePath}' has invalid skin counts.");
        var skinRefCount = numSkinRef;
        if (numSkinFamilies == 0)
        {
            skinRefCount = Math.Max(numTextures, 0);
            mdl.SkinRef = Enumerable.Range(0, skinRefCount).ToArray();
        }
        else
        {
            if (skinIndex < 0 || (long)skinRefCount * numSkinFamilies * 2 > data.Length - skinIndex)
                throw new InvalidDataException($"MDL '{sourcePath}' has an invalid skin table.");
            mdl.SkinRef = new int[skinRefCount];
            for (var r = 0; r < skinRefCount; r++)
                mdl.SkinRef[r] = BinaryPrimitives.ReadInt16LittleEndian(
                    data.AsSpan(skinIndex + r * 2, 2));
            for (var family = 0; family < numSkinFamilies; family++)
            {
                var refs = new int[skinRefCount];
                for (var r = 0; r < skinRefCount; r++)
                    refs[r] = BinaryPrimitives.ReadInt16LittleEndian(
                        data.AsSpan(skinIndex + (family * skinRefCount + r) * 2, 2));
                mdl.SkinFamilies.Add(refs.ToList());
            }
        }

        var numBodyParts = BinaryPrimitives.ReadInt32LittleEndian(data.AsSpan(232, 4));
        var bodyPartIndex = BinaryPrimitives.ReadInt32LittleEndian(data.AsSpan(236, 4));
        if (numBodyParts < 0 || bodyPartIndex < 0 ||
            (long)numBodyParts * BodyPartRecordSize > data.Length - bodyPartIndex)
            throw new InvalidDataException($"MDL '{sourcePath}' has an invalid bodypart table.");
        for (var bp = 0; bp < numBodyParts; bp++)
        {
            var bpOffset = bodyPartIndex + bp * BodyPartRecordSize;
            var numModels = BinaryPrimitives.ReadInt32LittleEndian(data.AsSpan(bpOffset + 4, 4));
            var modelIndex = BinaryPrimitives.ReadInt32LittleEndian(data.AsSpan(bpOffset + 12, 4));
            var parsesBodyPart = new ParsedBodyPart { Index = bp };
            if (numModels <= 0) continue;
            // Studio bodyparts expose model variants; render the first/default variant.
            var modelOffset = bpOffset + modelIndex;
            if (modelOffset < 0 || modelOffset + ModelRecordSize > data.Length)
                throw new InvalidDataException($"MDL '{sourcePath}' bodypart {bp} model is out of bounds.");
            parsesBodyPart.Models.Add(ParseModel(data, sourcePath, bp, 0, modelOffset));
            mdl.BodyParts.Add(parsesBodyPart);
        }
        return mdl;
    }

    private static ParsedModel ParseModel(byte[] data, string sourcePath, int bodyPartIndex,
        int modelIndex, int modelOffset)
    {
        var numMeshes = BinaryPrimitives.ReadInt32LittleEndian(data.AsSpan(modelOffset + 72, 4));
        var meshIndex = BinaryPrimitives.ReadInt32LittleEndian(data.AsSpan(modelOffset + 76, 4));
        var numVertices = BinaryPrimitives.ReadInt32LittleEndian(data.AsSpan(modelOffset + 80, 4));
        var vertexIndex = BinaryPrimitives.ReadInt32LittleEndian(data.AsSpan(modelOffset + 84, 4));
        var tangentsIndex = BinaryPrimitives.ReadInt32LittleEndian(data.AsSpan(modelOffset + 88, 4));
        if (numMeshes < 0 || meshIndex < 0 || numVertices < 0 || vertexIndex < 0 ||
            tangentsIndex < 0 || vertexIndex % VvdVertexSize != 0 ||
            (long)numMeshes * MeshRecordSize > data.Length - (modelOffset + meshIndex))
            throw new InvalidDataException($"MDL '{sourcePath}' has an invalid model/mesh table.");
        var parsed = new ParsedModel
        {
            BodyPartIndex = bodyPartIndex,
            ModelIndex = modelIndex,
            BaseVertex = vertexIndex / VvdVertexSize,
            TangentBase = tangentsIndex / VvdTangentSize,
        };
        for (var m = 0; m < numMeshes; m++)
        {
            var meshOffset = modelOffset + meshIndex + m * MeshRecordSize;
            parsed.Meshes.Add(new ParsedMesh
            {
                MaterialIndex = BinaryPrimitives.ReadInt32LittleEndian(data.AsSpan(meshOffset, 4)),
                VertexCount = BinaryPrimitives.ReadInt32LittleEndian(data.AsSpan(meshOffset + 8, 4)),
                VertexOffset = BinaryPrimitives.ReadInt32LittleEndian(data.AsSpan(meshOffset + 12, 4)),
            });
        }
        return parsed;
    }

    private sealed class ParsedVvd
    {
        public Vec3[] Positions = Array.Empty<Vec3>();
        public Vec3[] Normals = Array.Empty<Vec3>();
        public Vec2[] Uvs = Array.Empty<Vec2>();
        public Vec3[]? Tangents;
        public Vec3[]? Binormals;
        public BlendIndex4[]? BlendIndices;
        public BlendWeight4[]? BlendWeights;
        public bool HasBones;
        public int VertexCount => Positions.Length;
    }

    private readonly record struct VvdFixup(int Lod, int SourceVertexId, int NumVertexes);

    private static ParsedVvd ParseVvd(byte[] data, int expectedChecksum,
        bool rotateZ90 = false)
    {
        if (data.Length < VvdHeaderSize)
            throw new InvalidDataException("VVD file is too short.");
        if (data[0] != (byte)'I' || data[1] != (byte)'D' || data[2] != (byte)'S' || data[3] != (byte)'V')
            throw new InvalidDataException("VVD file has a bad IDSV signature.");
        var version = BinaryPrimitives.ReadInt32LittleEndian(data.AsSpan(4, 4));
        if (version != 4)
            throw new NotSupportedException($"Unsupported VVD version {version}.");
        var checksum = BinaryPrimitives.ReadInt32LittleEndian(data.AsSpan(8, 4));
        if (expectedChecksum != 0 && checksum != 0 && checksum != expectedChecksum)
            throw new InvalidDataException("VVD checksum does not match the MDL checksum.");

        var numLods = BinaryPrimitives.ReadInt32LittleEndian(data.AsSpan(12, 4));
        if (numLods <= 0)
            throw new InvalidDataException("VVD has no LODs.");
        var numLodVertices0 = BinaryPrimitives.ReadInt32LittleEndian(data.AsSpan(16, 4));
        var numFixups = BinaryPrimitives.ReadInt32LittleEndian(data.AsSpan(48, 4));
        var fixupTableStart = BinaryPrimitives.ReadInt32LittleEndian(data.AsSpan(52, 4));
        var vertexDataStart = BinaryPrimitives.ReadInt32LittleEndian(data.AsSpan(56, 4));
        var tangentDataStart = BinaryPrimitives.ReadInt32LittleEndian(data.AsSpan(60, 4));

        if (numFixups < 0 || vertexDataStart < 0 || vertexDataStart > data.Length)
            throw new InvalidDataException("VVD vertex data is out of bounds.");
        var rawVertexCount = (data.Length - vertexDataStart) / VvdVertexSize;
        if (tangentDataStart > vertexDataStart && tangentDataStart <= data.Length &&
            (tangentDataStart - vertexDataStart) % VvdVertexSize == 0)
            rawVertexCount = (tangentDataStart - vertexDataStart) / VvdVertexSize;
        if (rawVertexCount == 0)
            throw new InvalidDataException("VVD has no raw vertex data.");
        var fixups = new List<VvdFixup>();
        if (numFixups > 0)
        {
            if (fixupTableStart < 0 || (long)numFixups * VvdFixupSize > data.Length - fixupTableStart)
                throw new InvalidDataException("VVD fixup table is out of bounds.");
            for (var i = 0; i < numFixups; i++)
            {
                var offset = fixupTableStart + i * VvdFixupSize;
                fixups.Add(new VvdFixup(
                    BinaryPrimitives.ReadInt32LittleEndian(data.AsSpan(offset, 4)),
                    BinaryPrimitives.ReadInt32LittleEndian(data.AsSpan(offset + 4, 4)),
                    BinaryPrimitives.ReadInt32LittleEndian(data.AsSpan(offset + 8, 4))));
            }
        }

        var hasTangentData = tangentDataStart > 0 && tangentDataStart <= data.Length &&
                             (long)rawVertexCount * VvdTangentSize <= data.Length - tangentDataStart;
        var targetIndices = new List<int>();
        if (fixups.Count == 0)
        {
            var targetCount = numLodVertices0 > 0 ? numLodVertices0 : rawVertexCount;
            if (targetCount > rawVertexCount)
                throw new InvalidDataException("VVD LOD0 vertex count exceeds raw vertex data.");
            for (var i = 0; i < targetCount; i++) targetIndices.Add(i);
        }
        else
        {
            foreach (var fixup in fixups)
            {
                if (fixup.Lod < 0) continue;
                if (fixup.SourceVertexId < 0 || fixup.NumVertexes < 0 ||
                    fixup.SourceVertexId + fixup.NumVertexes > rawVertexCount)
                    throw new InvalidDataException("VVD fixup range is out of bounds.");
                for (var j = 0; j < fixup.NumVertexes; j++)
                    targetIndices.Add(fixup.SourceVertexId + j);
            }
            if (targetIndices.Count == 0)
                throw new InvalidDataException("VVD has no LOD0 vertices.");
        }

        var vertexCount = targetIndices.Count;
        var positions = new Vec3[vertexCount];
        var normals = new Vec3[vertexCount];
        var uvs = new Vec2[vertexCount];
        Vec3[]? tangents = hasTangentData ? new Vec3[vertexCount] : null;
        Vec3[]? binormals = hasTangentData ? new Vec3[vertexCount] : null;
        BlendIndex4[]? blendIndices = null;
        BlendWeight4[]? blendWeights = null;
        var hasBones = false;
        for (var i = 0; i < vertexCount; i++)
        {
            var src = targetIndices[i];
            var vertexOffset = vertexDataStart + src * VvdVertexSize;
            var span = data.AsSpan(vertexOffset, VvdVertexSize);
            var w0 = BinaryPrimitives.ReadSingleLittleEndian(span.Slice(0, 4));
            var w1 = BinaryPrimitives.ReadSingleLittleEndian(span.Slice(4, 4));
            var w2 = BinaryPrimitives.ReadSingleLittleEndian(span.Slice(8, 4));
            var b0 = unchecked((sbyte)span[12]);
            var b1 = unchecked((sbyte)span[13]);
            var b2 = unchecked((sbyte)span[14]);
            var numBones = span[15];
            hasBones |= numBones > 0;
            if (blendIndices is null)
            {
                blendIndices = new BlendIndex4[vertexCount];
                blendWeights = new BlendWeight4[vertexCount];
            }
            blendIndices[i] = new BlendIndex4(
                ClampBone(b0), ClampBone(b1), ClampBone(b2), 0u);
            blendWeights![i] = new BlendWeight4(
                SafeFloat(w0), SafeFloat(w1), SafeFloat(w2), 0f);

            var position = new Vec3(
                BinaryPrimitives.ReadSingleLittleEndian(span.Slice(16, 4)),
                BinaryPrimitives.ReadSingleLittleEndian(span.Slice(20, 4)),
                BinaryPrimitives.ReadSingleLittleEndian(span.Slice(24, 4)));
            var normal = new Vec3(
                BinaryPrimitives.ReadSingleLittleEndian(span.Slice(28, 4)),
                BinaryPrimitives.ReadSingleLittleEndian(span.Slice(32, 4)),
                BinaryPrimitives.ReadSingleLittleEndian(span.Slice(36, 4)));
            var uv = new Vec2(
                BinaryPrimitives.ReadSingleLittleEndian(span.Slice(40, 4)),
                BinaryPrimitives.ReadSingleLittleEndian(span.Slice(44, 4)));
            if (rotateZ90)
            {
                position = new Vec3(-position.Y, position.X, position.Z);
                normal = new Vec3(-normal.Y, normal.X, normal.Z);
            }
            positions[i] = new Vec3(position.X * SourceUnitsToEngine,
                position.Y * SourceUnitsToEngine, position.Z * SourceUnitsToEngine);
            normals[i] = normal;
            uvs[i] = uv;

            if (hasTangentData && tangents is not null && binormals is not null)
            {
                var tangentOffset = tangentDataStart + src * VvdTangentSize;
                var ts = data.AsSpan(tangentOffset, VvdTangentSize);
                var tx = BinaryPrimitives.ReadSingleLittleEndian(ts.Slice(0, 4));
                var ty = BinaryPrimitives.ReadSingleLittleEndian(ts.Slice(4, 4));
                var tz = BinaryPrimitives.ReadSingleLittleEndian(ts.Slice(8, 4));
                var tw = BinaryPrimitives.ReadSingleLittleEndian(ts.Slice(12, 4));
                var tangent = new Vec3(SafeFloat(tx), SafeFloat(ty), SafeFloat(tz));
                if (rotateZ90)
                    tangent = new Vec3(-tangent.Y, tangent.X, tangent.Z);
                tangents[i] = tangent;
                // Source VVD stores tangent xyz and handedness w in a Vector4D.
                var cross = Cross(normal, tangent);
                var sign = SafeFloat(tw) < 0f ? -1f : 1f;
                binormals[i] = new Vec3(cross.X * sign, cross.Y * sign, cross.Z * sign);
            }
        }

        if (!hasBones)
        {
            blendIndices = null;
            blendWeights = null;
        }
        return new ParsedVvd
        {
            Positions = positions,
            Normals = normals,
            Uvs = uvs,
            Tangents = tangents,
            Binormals = binormals,
            BlendIndices = blendIndices,
            BlendWeights = blendWeights,
            HasBones = hasBones,
        };
    }

    private static List<MdlModel.MdlTriangle> ParseVtx(byte[] data, ParsedMdl mdl, int vertexCount)
    {
        if (data.Length < VtxHeaderSize)
            throw new InvalidDataException("VTX file is too short.");
        var version = BinaryPrimitives.ReadInt32LittleEndian(data.AsSpan(0, 4));
        if (version != 7)
            throw new NotSupportedException($"Unsupported VTX version {version}.");
        var checksum = BinaryPrimitives.ReadInt32LittleEndian(data.AsSpan(16, 4));
        if (mdl.Checksum != 0 && checksum != 0 && checksum != mdl.Checksum)
            throw new InvalidDataException("VTX checksum does not match the MDL checksum.");
        var numBodyParts = BinaryPrimitives.ReadInt32LittleEndian(data.AsSpan(28, 4));
        var bodyPartOffset = BinaryPrimitives.ReadInt32LittleEndian(data.AsSpan(32, 4));
        if (numBodyParts < 0 || bodyPartOffset < 0 ||
            (long)numBodyParts * VtxBodyPartSize > data.Length - bodyPartOffset)
            throw new InvalidDataException("VTX bodypart table is out of bounds.");

        var triangles = new List<MdlModel.MdlTriangle>();
        foreach (var bodyPart in mdl.BodyParts)
        {
            if (bodyPart.Index >= numBodyParts) continue;
            var bpOffset = bodyPartOffset + bodyPart.Index * VtxBodyPartSize;
            var vtxNumModels = BinaryPrimitives.ReadInt32LittleEndian(data.AsSpan(bpOffset, 4));
            var vtxModelOffset = BinaryPrimitives.ReadInt32LittleEndian(data.AsSpan(bpOffset + 4, 4));
            foreach (var model in bodyPart.Models)
            {
                if (model.ModelIndex >= vtxNumModels || vtxModelOffset < 0) continue;
                var modelOffset = bpOffset + vtxModelOffset + model.ModelIndex * VtxModelSize;
                if (modelOffset < 0 || modelOffset + VtxModelSize > data.Length)
                    throw new InvalidDataException("VTX model header is out of bounds.");
                var numLods = BinaryPrimitives.ReadInt32LittleEndian(data.AsSpan(modelOffset, 4));
                var lodOffset = BinaryPrimitives.ReadInt32LittleEndian(data.AsSpan(modelOffset + 4, 4));
                if (numLods <= 0 || lodOffset < 0) continue;
                var lod0Offset = modelOffset + lodOffset;
                if (lod0Offset + VtxModelLodSize > data.Length)
                    throw new InvalidDataException("VTX LOD header is out of bounds.");
                var numMeshes = BinaryPrimitives.ReadInt32LittleEndian(data.AsSpan(lod0Offset, 4));
                var meshOffset = BinaryPrimitives.ReadInt32LittleEndian(data.AsSpan(lod0Offset + 4, 4));
                if (numMeshes < 0 || meshOffset < 0) continue;
                for (var meshIndex = 0; meshIndex < model.Meshes.Count; meshIndex++)
                {
                    if (meshIndex >= numMeshes) break;
                    var mdlMesh = model.Meshes[meshIndex];
                    var meshOffsetAbs = lod0Offset + meshOffset + meshIndex * VtxMeshSize;
                    if (meshOffsetAbs < 0 || meshOffsetAbs + VtxMeshSize > data.Length)
                        throw new InvalidDataException("VTX mesh header is out of bounds.");
                    var numStripGroups = BinaryPrimitives.ReadInt32LittleEndian(
                        data.AsSpan(meshOffsetAbs, 4));
                    var stripGroupOffset = BinaryPrimitives.ReadInt32LittleEndian(
                        data.AsSpan(meshOffsetAbs + 4, 4));
                    if (numStripGroups < 0 || stripGroupOffset < 0) continue;
                    for (var sgIndex = 0; sgIndex < numStripGroups; sgIndex++)
                    {
                        var sgOffset = meshOffsetAbs + stripGroupOffset + sgIndex * VtxStripGroupSize;
                        if (sgOffset < 0 || sgOffset + VtxStripGroupSize > data.Length)
                            throw new InvalidDataException("VTX strip group is out of bounds.");
                        var numVerts = BinaryPrimitives.ReadInt32LittleEndian(data.AsSpan(sgOffset, 4));
                        var vertOffset = BinaryPrimitives.ReadInt32LittleEndian(data.AsSpan(sgOffset + 4, 4));
                        var numIndices = BinaryPrimitives.ReadInt32LittleEndian(data.AsSpan(sgOffset + 8, 4));
                        var indexOffset = BinaryPrimitives.ReadInt32LittleEndian(data.AsSpan(sgOffset + 12, 4));
                        var numStrips = BinaryPrimitives.ReadInt32LittleEndian(data.AsSpan(sgOffset + 16, 4));
                        var stripOffset = BinaryPrimitives.ReadInt32LittleEndian(data.AsSpan(sgOffset + 20, 4));
                        if (numVerts < 0 || vertOffset < 0 || numIndices < 0 || indexOffset < 0 ||
                            numStrips < 0 || stripOffset < 0)
                            throw new InvalidDataException("VTX strip group has invalid counts.");
                        var vertexBase = sgOffset + vertOffset;
                        var indexBase = sgOffset + indexOffset;
                        if (vertexBase > data.Length ||
                            (long)numVerts * VtxVertexSize > data.Length - vertexBase ||
                            indexBase > data.Length ||
                            (long)numIndices * 2 > data.Length - indexBase)
                            throw new InvalidDataException("VTX strip group arrays are out of bounds.");
                        var stripBase = sgOffset + stripOffset;
                        if (stripBase > data.Length ||
                            (long)numStrips * VtxStripSize > data.Length - stripBase)
                            throw new InvalidDataException("VTX strips are out of bounds.");

                        int GroupVertexToModelVertex(int groupVertex)
                        {
                            if (groupVertex < 0 || groupVertex >= numVerts) return -1;
                            var orig = BinaryPrimitives.ReadUInt16LittleEndian(
                                data.AsSpan(vertexBase + groupVertex * VtxVertexSize + 4, 2));
                            var index = model.BaseVertex + mdlMesh.VertexOffset + orig;
                            return index >= 0 && index < vertexCount ? index : -1;
                        }

                        int GroupIndex(int indexPos)
                        {
                            if (indexPos < 0 || indexPos >= numIndices) return -1;
                            return BinaryPrimitives.ReadUInt16LittleEndian(
                                data.AsSpan(indexBase + indexPos * 2, 2));
                        }

                        for (var stripIndex = 0; stripIndex < numStrips; stripIndex++)
                        {
                            var strip = stripBase + stripIndex * VtxStripSize;
                            var stripNumIndices = BinaryPrimitives.ReadInt32LittleEndian(
                                data.AsSpan(strip, 4));
                            var stripIndexOffset = BinaryPrimitives.ReadInt32LittleEndian(
                                data.AsSpan(strip + 4, 4));
                            var flags = data[strip + 18];
                            if (stripNumIndices <= 0) continue;
                            if (stripIndexOffset < 0 ||
                                (long)stripIndexOffset + stripNumIndices > numIndices)
                                throw new InvalidDataException("VTX strip indices are out of bounds.");

                            if ((flags & 0x02) != 0 && (flags & 0x01) == 0)
                            {
                                // Triangle strip with primitive restart; alternate winding to keep
                                // the strip's front-face orientation consistent.
                                var stripVertices = new List<int>(stripNumIndices);
                                for (var i = 0; i < stripNumIndices; i++)
                                {
                                    var groupIndex = GroupIndex(stripIndexOffset + i);
                                    if (groupIndex == 0xFFFF)
                                    {
                                        stripVertices.Clear();
                                        continue;
                                    }
                                    var modelVertex = GroupVertexToModelVertex(groupIndex);
                                    if (modelVertex < 0)
                                    {
                                        stripVertices.Clear();
                                        continue;
                                    }
                                    stripVertices.Add(modelVertex);
                                    if (stripVertices.Count < 3) continue;
                                    var n = stripVertices.Count - 1;
                                    var k = n - 2;
                                    var a = stripVertices[k];
                                    var b = stripVertices[k + 1];
                                    var c = stripVertices[k + 2];
                                    if ((k & 1) == 0) AddTriangle(a, b, c);
                                    else AddTriangle(b, a, c);
                                }
                            }
                            else if ((flags & 0x01) != 0)
                            {
                                for (var i = 0; i + 2 < stripNumIndices; i += 3)
                                {
                                    var g0 = GroupIndex(stripIndexOffset + i);
                                    var g1 = GroupIndex(stripIndexOffset + i + 1);
                                    var g2 = GroupIndex(stripIndexOffset + i + 2);
                                    var v0 = GroupVertexToModelVertex(g0);
                                    var v1 = GroupVertexToModelVertex(g1);
                                    var v2 = GroupVertexToModelVertex(g2);
                                    if (v0 < 0 || v1 < 0 || v2 < 0)
                                        throw new InvalidDataException("VTX triangle references an invalid vertex.");
                                    AddTriangle(v0, v1, v2);
                                }
                            }

                            void AddTriangle(int a, int b, int c)
                            {
                                triangles.Add(new MdlModel.MdlTriangle(mdlMesh.MaterialIndex, a, b, c));
                            }
                        }
                    }
                }
            }
        }
        if (triangles.Count == 0)
            throw new InvalidDataException("VTX file contains no renderable triangles.");
        return triangles;
    }

    private static string[] ResolveMaterialPaths(IReadOnlyList<MdlTextureRecord> textures,
        IReadOnlyList<string> cdMaterials, SourceFileSystem fileSystem)
    {
        var result = new string[textures.Count];
        for (var i = 0; i < textures.Count; i++)
        {
            var raw = textures[i].Name.Replace('\\', '/').Trim().TrimStart('/');
            if (raw.StartsWith("materials/", StringComparison.OrdinalIgnoreCase))
                raw = raw["materials/".Length..];
            if (raw.EndsWith(".vmt", StringComparison.OrdinalIgnoreCase))
                raw = raw[..^4];
            var candidates = new List<string>();
            foreach (var cd in cdMaterials)
            {
                var prefix = cd.Replace('\\', '/').Trim().Trim('/');
                if (prefix.StartsWith("materials/", StringComparison.OrdinalIgnoreCase))
                    prefix = prefix["materials/".Length..];
                if (prefix.Length == 0)
                {
                    if (!candidates.Contains(raw, StringComparer.OrdinalIgnoreCase))
                        candidates.Add(raw);
                    continue;
                }
                if (raw.StartsWith(prefix + "/", StringComparison.OrdinalIgnoreCase))
                {
                    if (!candidates.Contains(raw, StringComparer.OrdinalIgnoreCase))
                        candidates.Add(raw);
                }
                else
                {
                    var combined = prefix + "/" + raw;
                    if (!candidates.Contains(combined, StringComparer.OrdinalIgnoreCase))
                        candidates.Add(combined);
                }
            }
            if (!candidates.Contains(raw, StringComparer.OrdinalIgnoreCase))
                candidates.Add(raw);

            var chosen = candidates[0];
            foreach (var candidate in candidates)
            {
                if (fileSystem.Exists("materials/" + candidate + ".vmt"))
                {
                    chosen = candidate;
                    break;
                }
            }
            result[i] = "materials/" + chosen.Trim('/').ToLowerInvariant();
        }
        return result;
    }

    private static List<IReadOnlyList<int>> ParseSkinFamilies(List<List<int>> parsed)
    {
        var result = new List<IReadOnlyList<int>>(parsed.Count);
        foreach (var family in parsed) result.Add(family);
        return result;
    }

    private static uint ClampBone(sbyte bone) =>
        bone < 0 ? 0u : (uint)Math.Min((int)bone, (int)ModelBuilder.MaxBlendBoneIndex);

    private static float SafeFloat(float value) => float.IsFinite(value) ? value : 0f;

    private static Vec3 Cross(Vec3 a, Vec3 b) => new(
        a.Y * b.Z - a.Z * b.Y,
        a.Z * b.X - a.X * b.Z,
        a.X * b.Y - a.Y * b.X);

    private static string ReadCString(byte[] data, int offset)
    {
        if (offset < 0 || offset >= data.Length) return string.Empty;
        var end = offset;
        while (end < data.Length && data[end] != 0) end++;
        return Encoding.UTF8.GetString(data, offset, end - offset);
    }

    private static string ReadFixedString(byte[] data, int offset, int length)
    {
        if (offset < 0 || offset >= data.Length) return string.Empty;
        var max = Math.Min(length, data.Length - offset);
        var end = 0;
        while (end < max && data[offset + end] != 0) end++;
        return Encoding.UTF8.GetString(data, offset, end);
    }
}
