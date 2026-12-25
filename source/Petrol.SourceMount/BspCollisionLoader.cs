using System.Buffers.Binary;
using System.Text;

namespace Petrol.SourceMount;

// Extracts static world collision from a Source VBSP as neutral SceneColliderBuilder descriptors.
// Visible worldspawn brush surfaces and clip brushes (toolsclip/toolsplayerclip) become static
// TriangleMesh shapes with the same Source-units -> engine-centimetre conversion as the visual
// meshes. Non-solid tool surfaces, sky, water and hint/skip/trigger helpers are excluded.
public static class BspCollisionLoader
{
    private const int LumpVertexes = 3;
    private const int LumpTexData = 2;
    private const int LumpTexInfo = 6;
    private const int LumpFaces = 7;
    private const int LumpEdges = 12;
    private const int LumpSurfEdges = 13;
    private const int LumpModels = 14;
    private const int LumpTexDataStringData = 43;
    private const int LumpTexDataStringTable = 44;
    private const int LumpCount = 64;
    private const int FaceSize = 56;
    private const int TexInfoSize = 72;
    private const int TexDataSize = 32;
    private const int ModelSize = 48;
    private const int MaxVerticesPerShape = 60000;
    private const int MaxTrianglesPerShape = 500000;

    // Source BSP surface flags.
    private const int SurfSky = 0x0004;
    private const int SurfWarp = 0x0008;      // water / warped surfaces
    private const int SurfHint = 0x0040;
    private const int SurfSkip = 0x0080;

    private static readonly HashSet<string> ClipMaterials = new(StringComparer.OrdinalIgnoreCase)
    {
        "tools/toolsclip",
        "tools/toolsplayerclip",
    };

    private static readonly HashSet<string> ExcludedMaterials = new(StringComparer.OrdinalIgnoreCase)
    {
        "tools/toolstrigger",
        "tools/toolshint",
        "tools/toolsskip",
        "tools/toolsskybox",
        "tools/toolsnodraw",
        "tools/toolsinvisible",
        "tools/toolsareaportal",
        "tools/toolsblocklight",
        "tools/toolsblocklos",
        "tools/toolsoccluder",
        "tools/toolsfog",
    };

    public static bool IsSolidMaterial(string normalizedMaterialName, int surfaceFlags = 0)
    {
        if (string.IsNullOrWhiteSpace(normalizedMaterialName)) return false;
        var name = normalizedMaterialName.Replace('\\', '/').Trim().TrimStart('/').ToLowerInvariant();
        if (ExcludedMaterials.Contains(name)) return false;
        if (ClipMaterials.Contains(name)) return true;
        if ((surfaceFlags & (SurfSky | SurfWarp | SurfHint | SurfSkip)) != 0) return false;
        // All remaining tools/* helpers are non-solid (nodraw, invisible, areaportal, ...).
        if (name.StartsWith("tools/", StringComparison.Ordinal)) return false;
        // Water/slime material naming used by Source maps; also caught by SURF_WARP above.
        if (name.StartsWith("water/", StringComparison.Ordinal) ||
            name.Contains("/water", StringComparison.Ordinal) ||
            name.StartsWith("water_", StringComparison.Ordinal) ||
            name.Contains("water_", StringComparison.Ordinal))
            return false;
        if (name.StartsWith("skybox/", StringComparison.Ordinal)) return false;
        return true;
    }

    public static IReadOnlyList<SceneColliderBuilder> LoadWorldColliders(byte[] data,
        string mapResourcePath = "maps/map")
    {
        return LoadModelColliders(data, mapResourcePath, 0, isTrigger: false, kinematic: false,
            "worldspawn_collision");
    }

    // Extracts one BSP model's collision faces. Model 0 is worldspawn; *N brush entities use
    // model index N. Trigger models include toolstrigger faces and emit a trigger collider.
    public static IReadOnlyList<SceneColliderBuilder> LoadModelColliders(byte[] data,
        string mapResourcePath = "maps/map", int modelIndex = 0, bool isTrigger = false,
        bool kinematic = false, string? colliderName = null)
    {
        ArgumentNullException.ThrowIfNull(data);
        var lumps = ReadLumps(data);

        ReadOnlySpan<byte> Lump(int index)
        {
            var (offset, length, _) = lumps[index];
            return length == 0 ? ReadOnlySpan<byte>.Empty : data.AsSpan(offset, length);
        }

        var stringData = Lump(LumpTexDataStringData);
        var stringTable = Lump(LumpTexDataStringTable);
        var materialNames = ParseTexDataNames(Lump(LumpTexData), stringData, stringTable);
        var texInfos = ParseTexInfos(Lump(LumpTexInfo));
        var vertices = ParseVertices(Lump(LumpVertexes));
        var edges = ParseEdges(Lump(LumpEdges));
        var surfEdges = ParseSurfEdges(Lump(LumpSurfEdges));
        var facesLump = Lump(LumpFaces);
        var totalFaceCount = facesLump.Length / FaceSize;
        ResolveModelFaceRange(Lump(LumpModels), modelIndex, totalFaceCount, out var firstFace,
            out var faceCount);

        var collector = new Collector(mapResourcePath, isTrigger, kinematic,
            colliderName ?? (isTrigger ? "trigger_collision" : "brush_collision"));
        for (var faceIndex = firstFace; faceIndex < firstFace + faceCount; faceIndex++)
        {
            var faceBase = faceIndex * FaceSize;
            var firstEdge = BinaryPrimitives.ReadInt32LittleEndian(facesLump.Slice(faceBase + 4, 4));
            var numEdges = BinaryPrimitives.ReadInt16LittleEndian(facesLump.Slice(faceBase + 8, 2));
            var texInfoIndex = BinaryPrimitives.ReadInt16LittleEndian(facesLump.Slice(faceBase + 10, 2));
            if (numEdges < 3 || texInfoIndex < 0 || texInfoIndex >= texInfos.Length) continue;
            if (firstEdge < 0 || firstEdge + numEdges > surfEdges.Length) continue;
            var texInfo = texInfos[texInfoIndex];
            if (texInfo.TexData < 0 || texInfo.TexData >= materialNames.Length) continue;
            var material = materialNames[texInfo.TexData];
            var include = isTrigger
                ? IsTriggerMaterial(material, texInfo.Flags) ||
                  IsSolidMaterial(material, texInfo.Flags)
                : kinematic
                    ? IsKinematicBrushMaterial(material, texInfo.Flags)
                    : IsSolidMaterial(material, texInfo.Flags);
            if (!include) continue;

            var polygon = new List<int>(numEdges);
            var valid = true;
            for (var e = 0; e < numEdges; e++)
            {
                var surfEdge = surfEdges[firstEdge + e];
                var edgeIndex = Math.Abs(surfEdge);
                if (edgeIndex >= edges.Length)
                {
                    valid = false;
                    break;
                }
                var edge = edges[edgeIndex];
                var vertexIndex = surfEdge >= 0 ? edge.V0 : edge.V1;
                if (vertexIndex < 0 || vertexIndex >= vertices.Length)
                {
                    valid = false;
                    break;
                }
                polygon.Add(vertexIndex);
            }
            if (!valid || polygon.Count < 3) continue;
            collector.AddPolygon(vertices, polygon);
        }
        if (kinematic || (isTrigger && faceCount <= 0))
        {
            var box = collector.BuildKinematicBoxCollider(Lump(LumpModels), modelIndex);
            return box is not null ? new[] { box } : Array.Empty<SceneColliderBuilder>();
        }
        var built = collector.Build();
        if (built.Count == 0 && isTrigger)
        {
            var box = collector.BuildKinematicBoxCollider(Lump(LumpModels), modelIndex);
            return box is not null ? new[] { box } : Array.Empty<SceneColliderBuilder>();
        }
        return built;
    }

    public static bool IsKinematicBrushMaterial(string normalizedMaterialName, int surfaceFlags = 0)
    {
        if (IsSolidMaterial(normalizedMaterialName, surfaceFlags)) return true;
        if (string.IsNullOrWhiteSpace(normalizedMaterialName)) return false;
        var name = normalizedMaterialName.Replace('\\', '/').Trim().TrimStart('/')
            .ToLowerInvariant();
        return name is "tools/toolsnodraw" or "tools/toolsinvisible" or "tools/toolsblockbullets";
    }

    public static bool IsTriggerMaterial(string normalizedMaterialName, int surfaceFlags = 0)
    {
        if (string.IsNullOrWhiteSpace(normalizedMaterialName)) return false;
        var name = normalizedMaterialName.Replace('\\', '/').Trim().TrimStart('/')
            .ToLowerInvariant();
        return name is "tools/toolstrigger" or "tools/toolsclip" or "tools/toolsplayerclip";
    }

    // Extracts colliders using already parsed BSP arrays (used by BspSceneLoader when available).
    public static IReadOnlyList<SceneColliderBuilder> BuildWorldColliders(
        Vec3[] vertices, Edge[] edges, int[] surfEdges, ReadOnlySpan<byte> facesLump,
        FaceTexInfo[] texInfos, string[] materialNames, int firstFace, int faceCount,
        string mapResourcePath = "maps/map")
    {
        var collector = new Collector(mapResourcePath);
        var totalFaces = facesLump.Length / FaceSize;
        if (firstFace < 0 || faceCount <= 0 || firstFace + faceCount > totalFaces)
            return collector.Build();
        for (var faceIndex = firstFace; faceIndex < firstFace + faceCount; faceIndex++)
        {
            var faceBase = faceIndex * FaceSize;
            var firstEdge = BinaryPrimitives.ReadInt32LittleEndian(facesLump.Slice(faceBase + 4, 4));
            var numEdges = BinaryPrimitives.ReadInt16LittleEndian(facesLump.Slice(faceBase + 8, 2));
            var texInfoIndex = BinaryPrimitives.ReadInt16LittleEndian(facesLump.Slice(faceBase + 10, 2));
            if (numEdges < 3 || texInfoIndex < 0 || texInfoIndex >= texInfos.Length) continue;
            if (firstEdge < 0 || firstEdge + numEdges > surfEdges.Length) continue;
            var texInfo = texInfos[texInfoIndex];
            if (texInfo.TexData < 0 || texInfo.TexData >= materialNames.Length) continue;
            if (!IsSolidMaterial(materialNames[texInfo.TexData], texInfo.Flags)) continue;

            var polygon = new List<int>(numEdges);
            var valid = true;
            for (var e = 0; e < numEdges; e++)
            {
                var surfEdge = surfEdges[firstEdge + e];
                var edgeIndex = Math.Abs(surfEdge);
                if (edgeIndex >= edges.Length)
                {
                    valid = false;
                    break;
                }
                var edge = edges[edgeIndex];
                var vertexIndex = surfEdge >= 0 ? edge.V0 : edge.V1;
                if (vertexIndex < 0 || vertexIndex >= vertices.Length)
                {
                    valid = false;
                    break;
                }
                polygon.Add(vertexIndex);
            }
            if (!valid || polygon.Count < 3) continue;
            collector.AddPolygon(vertices, polygon);
        }
        return collector.Build();
    }

    public readonly record struct Edge(int V0, int V1);
    public readonly record struct FaceTexInfo(float[] TextureVecs, float[] LightmapVecs,
        int Flags, int TexData);

    private sealed class Collector
    {
        private readonly string _mapResourcePath;
        private readonly bool _isTrigger;
        private readonly bool _kinematic;
        private readonly string _colliderName;
        private readonly List<SceneColliderBuilder> _colliders = new();
        private ModelBuilder _geometry = NewGeometry();
        private readonly Dictionary<int, uint> _vertexMap = new();

        public Collector(string mapResourcePath, bool isTrigger = false, bool kinematic = false,
            string colliderName = "worldspawn_collision")
        {
            _mapResourcePath = mapResourcePath;
            _isTrigger = isTrigger;
            _kinematic = kinematic;
            _colliderName = colliderName;
        }

        private static ModelBuilder NewGeometry() => new() { Name = "worldspawn_collision" };

        public void AddPolygon(Vec3[] sourceVertices, IReadOnlyList<int> polygon)
        {
            if (polygon.Count < 3) return;
            var newVertexCount = 0;
            foreach (var index in polygon)
                if (!_vertexMap.ContainsKey(index)) newVertexCount++;
            var newTriangles = polygon.Count - 2;
            if (_geometry.Positions.Count + newVertexCount > MaxVerticesPerShape ||
                _geometry.Indices.Count / 3 + newTriangles > MaxTrianglesPerShape)
            {
                FlushShape();
            }

            var baseVertex = (uint)_geometry.Positions.Count;
            var localIndices = new List<uint>(polygon.Count);
            foreach (var sourceIndex in polygon)
            {
                if (!_vertexMap.TryGetValue(sourceIndex, out var localIndex))
                {
                    var p = sourceVertices[sourceIndex];
                    localIndex = (uint)_geometry.Positions.Count;
                    _geometry.Positions.Add(new Vec3(
                        p.X * BspSceneLoader.SourceUnitsToEngine,
                        p.Y * BspSceneLoader.SourceUnitsToEngine,
                        p.Z * BspSceneLoader.SourceUnitsToEngine));
                    _vertexMap[sourceIndex] = localIndex;
                }
                localIndices.Add(localIndex);
            }
            _ = baseVertex;
            // Source BSP face winding gives an inward normal in Jolt's convention (the shader
            // negates it for visible faces), so reverse each fan triangle to match the outward
            // CCW winding used by Diesel collision meshes.
            for (var i = 1; i < localIndices.Count - 1; i++)
                _geometry.AddTriangle(localIndices[0], localIndices[i + 1], localIndices[i]);
        }

        private void FlushShape()
        {
            if (_geometry.Positions.Count == 0 || _geometry.Indices.Count == 0) return;
            if (_colliders.Count == 0)
            {
                var collider = new SceneColliderBuilder
                {
                    Name = _colliderName,
                    TemplateName = _colliderName,
                    Enabled = true,
                    Dynamic = false,
                    Keyframed = _kinematic,
                    EditorOnly = false,
                    NoCollision = false,
                    IsTrigger = _isTrigger,
                    CollidesWithMover = true,
                    Friction = -1f,
                    Restitution = -1f,
                    LinearDamping = -1f,
                    AngularDamping = -1f,
                };
                _colliders.Add(collider);
            }
            _colliders[0].Shapes.Add(new SceneColliderShapeBuilder
            {
                Shape = SceneColliderShape.TriangleMesh,
                Geometry = _geometry,
                GeometryScale = new Vec3(1f, 1f, 1f),
            });
            _geometry = NewGeometry();
            _vertexMap.Clear();
        }

        public IReadOnlyList<SceneColliderBuilder> Build()
        {
            FlushShape();
            return _colliders;
        }

        // Jolt MeshShape is always static; kinematic brush entities (func_door, func_button,
        // func_door_rotating) need a Box collider so they become real MotionType::Kinematic
        // bodies that respond to raycasts (including toolsnodraw buttons) and move with the mesh.
        public SceneColliderBuilder? BuildKinematicBoxCollider(ReadOnlySpan<byte> modelsLump,
            int modelIndex)
        {
            var hasBounds = false;
            var minX = float.PositiveInfinity;
            var minY = float.PositiveInfinity;
            var minZ = float.PositiveInfinity;
            var maxX = float.NegativeInfinity;
            var maxY = float.NegativeInfinity;
            var maxZ = float.NegativeInfinity;

            void Include(Vec3 p)
            {
                if (!float.IsFinite(p.X) || !float.IsFinite(p.Y) || !float.IsFinite(p.Z)) return;
                if (p.X < minX) minX = p.X;
                if (p.Y < minY) minY = p.Y;
                if (p.Z < minZ) minZ = p.Z;
                if (p.X > maxX) maxX = p.X;
                if (p.Y > maxY) maxY = p.Y;
                if (p.Z > maxZ) maxZ = p.Z;
                hasBounds = true;
            }

            foreach (var p in _geometry.Positions) Include(p);
            foreach (var col in _colliders)
                foreach (var shape in col.Shapes)
                    if (shape.Geometry is not null)
                        foreach (var p in shape.Geometry.Positions) Include(p);

            if (!hasBounds && modelIndex >= 0 && (modelIndex + 1) * ModelSize <= modelsLump.Length)
            {
                var modelData = modelsLump.Slice(modelIndex * ModelSize, ModelSize);
                var sMinX = BinaryPrimitives.ReadSingleLittleEndian(modelData.Slice(0, 4)) * BspSceneLoader.SourceUnitsToEngine;
                var sMinY = BinaryPrimitives.ReadSingleLittleEndian(modelData.Slice(4, 4)) * BspSceneLoader.SourceUnitsToEngine;
                var sMinZ = BinaryPrimitives.ReadSingleLittleEndian(modelData.Slice(8, 4)) * BspSceneLoader.SourceUnitsToEngine;
                var sMaxX = BinaryPrimitives.ReadSingleLittleEndian(modelData.Slice(12, 4)) * BspSceneLoader.SourceUnitsToEngine;
                var sMaxY = BinaryPrimitives.ReadSingleLittleEndian(modelData.Slice(16, 4)) * BspSceneLoader.SourceUnitsToEngine;
                var sMaxZ = BinaryPrimitives.ReadSingleLittleEndian(modelData.Slice(20, 4)) * BspSceneLoader.SourceUnitsToEngine;
                Include(new Vec3(sMinX, sMinY, sMinZ));
                Include(new Vec3(sMaxX, sMaxY, sMaxZ));
            }

            if (!hasBounds) return null;

            var center = new Vec3((minX + maxX) * 0.5f, (minY + maxY) * 0.5f, (minZ + maxZ) * 0.5f);
            var half = new Vec3(
                MathF.Max(2f, (maxX - minX) * 0.5f),
                MathF.Max(2f, (maxY - minY) * 0.5f),
                MathF.Max(2f, (maxZ - minZ) * 0.5f));

            var collider = new SceneColliderBuilder
            {
                Name = _colliderName,
                TemplateName = _colliderName,
                Enabled = true,
                Dynamic = false,
                Keyframed = _kinematic,
                EditorOnly = false,
                NoCollision = false,
                IsTrigger = _isTrigger,
                CollidesWithMover = true,
                Friction = -1f,
                Restitution = -1f,
                LinearDamping = -1f,
                AngularDamping = -1f,
            };
            collider.Shapes.Add(new SceneColliderShapeBuilder
            {
                Shape = SceneColliderShape.Box,
                Center = center,
                HalfExtents = half,
            });
            return collider;
        }
    }

    private static (int Offset, int Length, int Version)[] ReadLumps(byte[] data)
    {
        const int lumpEntrySize = 16;
        if (data.Length < 8 + LumpCount * lumpEntrySize)
            throw new InvalidDataException("BSP file is too short for a VBSP header.");
        if (data[0] != (byte)'V' || data[1] != (byte)'B' || data[2] != (byte)'S' || data[3] != (byte)'P')
            throw new InvalidDataException("Not a VBSP file (bad signature).");
        var lumps = new (int Offset, int Length, int Version)[LumpCount];
        for (var i = 0; i < LumpCount; i++)
        {
            var baseOffset = 8 + i * lumpEntrySize;
            var offset = BinaryPrimitives.ReadInt32LittleEndian(data.AsSpan(baseOffset));
            var length = BinaryPrimitives.ReadInt32LittleEndian(data.AsSpan(baseOffset + 4));
            var lumpVersion = BinaryPrimitives.ReadInt32LittleEndian(data.AsSpan(baseOffset + 8));
            if (offset < 0 || length < 0 || (long)offset + length > data.Length)
                throw new InvalidDataException($"BSP lump {i} is out of bounds (offset={offset}, length={length}).");
            lumps[i] = (offset, length, lumpVersion);
        }
        return lumps;
    }

    private static string[] ParseTexDataNames(ReadOnlySpan<byte> lump, ReadOnlySpan<byte> stringData,
        ReadOnlySpan<byte> stringTable)
    {
        var count = lump.Length / TexDataSize;
        var result = new string[count];
        var stringCount = stringTable.Length / 4;
        for (var i = 0; i < count; i++)
        {
            var data = lump.Slice(i * TexDataSize, TexDataSize);
            var nameIndex = BinaryPrimitives.ReadInt32LittleEndian(data.Slice(12, 4));
            var name = string.Empty;
            if (nameIndex >= 0 && nameIndex < stringCount)
            {
                var offset = BinaryPrimitives.ReadInt32LittleEndian(stringTable.Slice(nameIndex * 4, 4));
                if (offset >= 0 && offset < stringData.Length)
                {
                    var end = offset;
                    while (end < stringData.Length && stringData[end] != 0) end++;
                    name = Encoding.UTF8.GetString(stringData.Slice(offset, end - offset));
                }
            }
            var normalized = name.Replace('\\', '/').Trim().TrimStart('/').ToLowerInvariant();
            if (normalized.StartsWith("materials/", StringComparison.Ordinal))
                normalized = normalized["materials/".Length..];
            if (normalized.EndsWith(".vmt", StringComparison.Ordinal))
                normalized = normalized[..^4];
            result[i] = normalized;
        }
        return result;
    }

    private static FaceTexInfo[] ParseTexInfos(ReadOnlySpan<byte> lump)
    {
        var count = lump.Length / TexInfoSize;
        var result = new FaceTexInfo[count];
        for (var i = 0; i < count; i++)
        {
            var data = lump.Slice(i * TexInfoSize, TexInfoSize);
            var textureVecs = new float[8];
            for (var v = 0; v < 8; v++)
                textureVecs[v] = BinaryPrimitives.ReadSingleLittleEndian(data.Slice(v * 4, 4));
            var lightmapVecs = new float[8];
            for (var v = 0; v < 8; v++)
                lightmapVecs[v] = BinaryPrimitives.ReadSingleLittleEndian(data.Slice(32 + v * 4, 4));
            var flags = BinaryPrimitives.ReadInt32LittleEndian(data.Slice(64, 4));
            var texDataIndex = BinaryPrimitives.ReadInt32LittleEndian(data.Slice(68, 4));
            result[i] = new FaceTexInfo(textureVecs, lightmapVecs, flags, texDataIndex);
        }
        return result;
    }

    private static Vec3[] ParseVertices(ReadOnlySpan<byte> lump)
    {
        var count = lump.Length / 12;
        var result = new Vec3[count];
        for (var i = 0; i < count; i++)
        {
            var data = lump.Slice(i * 12, 12);
            result[i] = new Vec3(
                BinaryPrimitives.ReadSingleLittleEndian(data.Slice(0, 4)),
                BinaryPrimitives.ReadSingleLittleEndian(data.Slice(4, 4)),
                BinaryPrimitives.ReadSingleLittleEndian(data.Slice(8, 4)));
        }
        return result;
    }

    private static Edge[] ParseEdges(ReadOnlySpan<byte> lump)
    {
        var count = lump.Length / 4;
        var result = new Edge[count];
        for (var i = 0; i < count; i++)
        {
            var data = lump.Slice(i * 4, 4);
            result[i] = new Edge(
                BinaryPrimitives.ReadUInt16LittleEndian(data.Slice(0, 2)),
                BinaryPrimitives.ReadUInt16LittleEndian(data.Slice(2, 2)));
        }
        return result;
    }

    private static int[] ParseSurfEdges(ReadOnlySpan<byte> lump)
    {
        var count = lump.Length / 4;
        var result = new int[count];
        for (var i = 0; i < count; i++)
            result[i] = BinaryPrimitives.ReadInt32LittleEndian(lump.Slice(i * 4, 4));
        return result;
    }

    private static void ResolveModelFaceRange(ReadOnlySpan<byte> modelsLump, int modelIndex,
        int totalFaces, out int firstFace, out int faceCount)
    {
        firstFace = 0;
        faceCount = modelIndex == 0 ? totalFaces : 0;
        if (modelIndex < 0 || modelsLump.Length < ModelSize * (modelIndex + 1) ||
            totalFaces <= 0)
            return;
        var baseOffset = modelIndex * ModelSize;
        var modelFirstFace = BinaryPrimitives.ReadInt32LittleEndian(modelsLump.Slice(baseOffset + 40, 4));
        var modelFaceCount = BinaryPrimitives.ReadInt32LittleEndian(modelsLump.Slice(baseOffset + 44, 4));
        if (modelFirstFace < 0 || modelFaceCount <= 0 ||
            modelFirstFace + modelFaceCount > totalFaces)
            return;
        firstFace = modelFirstFace;
        faceCount = modelFaceCount;
    }
}
