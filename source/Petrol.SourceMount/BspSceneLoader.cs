using System.Buffers.Binary;
using System.Globalization;
using System.Text;

namespace Petrol.SourceMount;

public sealed class BspEntity
{
    public string ClassName { get; init; } = string.Empty;
    public Dictionary<string, string> KeyValues { get; init; } =
        new(StringComparer.OrdinalIgnoreCase);
    // Ordered raw key/value pairs (preserves repeated output keys, unlike the dictionary).
    public IReadOnlyList<KeyValuePair<string, string>> Pairs { get; init; } =
        Array.Empty<KeyValuePair<string, string>>();
    public Vec3? Origin { get; init; }
    public Vec3? Angles { get; init; }
}

public sealed class BspStaticProp
{
    public string ModelName { get; init; } = string.Empty;
    public Vec3 Origin { get; init; }
    public Vec3 Angles { get; init; }
    public int Skin { get; init; }
    public float Scale { get; init; } = 1f;
}

public sealed class BspSceneResult
{
    public required SceneBuilder Scene { get; init; }
    // Engine-space (centimetre) spawn position derived from info_player_start and friends.
    public Vec3 SpawnPosition { get; init; }
    // Engine-space unit forward vector for the spawn orientation.
    public Vec3 SpawnForward { get; init; } = new(1f, 0f, 0f);
    public float SpawnYawEngineDegrees { get; init; }
    public float SpawnPitchEngineDegrees { get; init; }
    public string? SpawnClassName { get; init; }
    public IReadOnlyList<BspEntity> Entities { get; init; } = Array.Empty<BspEntity>();
    public bool HasEmbeddedPak { get; init; }
    public int RenderedFaceCount { get; init; }
    public int SkippedToolFaceCount { get; init; }
    public IReadOnlyList<BspStaticProp> StaticProps { get; init; } = Array.Empty<BspStaticProp>();
    public int PlacedPropCount { get; init; }
    public int SkippedPropCount { get; init; }
    public IReadOnlyList<string> Warnings { get; init; } = Array.Empty<string>();
    public BspLightmapAtlas? LightmapAtlas { get; init; }
    public string? LightmapTexturePath { get; init; }
}

public static class BspSceneLoader
{
    public const float SourceUnitsToEngine = 2.54f; // Source inches -> PetrolEngine centimetres.
    private const int LumpEntities = 0;
    private const int LumpTexData = 2;
    private const int LumpVertexes = 3;
    private const int LumpTexInfo = 6;
    private const int LumpFaces = 7;
    private const int LumpLighting = 8;
    private const int LumpEdges = 12;
    private const int LumpSurfEdges = 13;
    private const int LumpModels = 14;
    private const int LumpGameLump = 35;
    private const int LumpPakFile = 40;
    private const int LumpTexDataStringData = 43;
    private const int LumpTexDataStringTable = 44;
    private const int LumpLightingHdr = 53;
    private const int LumpCount = 64;
    private const int FaceSize = 56;
    private const int TexInfoSize = 72;
    private const int TexDataSize = 32;
    private const int ModelSize = 48;
    private const uint StaticPropGameLumpId = 0x73707270u; // 'sprp'
    private const uint StaticPropGameLumpIdAlt = 0x70727073u;

    private static readonly HashSet<string> PropEntityClasses = new(StringComparer.OrdinalIgnoreCase)
    {
        "prop_dynamic",
        "prop_dynamic_override",
        "prop_physics",
        "prop_physics_multiplayer",
        "prop_door_rotating",
    };

    private static readonly HashSet<string> SkippedMaterials = new(StringComparer.OrdinalIgnoreCase)
    {
        "tools/toolsnodraw",
        "tools/toolsskybox",
        "tools/toolsclip",
        "tools/toolstrigger",
        "tools/toolsinvisible",
        "tools/toolsplayerclip",
        "tools/toolshint",
        "tools/toolsskip",
    };

    public static SceneBuilder BuildScene(byte[] data, string mapResourcePath = "maps/map",
        SourceFileSystem? fileSystem = null) =>
        Load(data, mapResourcePath, fileSystem).Scene;

    public static BspSceneResult Load(byte[] data, string mapResourcePath = "maps/map",
        SourceFileSystem? fileSystem = null)
    {
        ArgumentNullException.ThrowIfNull(data);
        var lumps = ReadLumps(data);

        ReadOnlySpan<byte> Lump(int index)
        {
            var (offset, length, _) = lumps[index];
            return length == 0 ? ReadOnlySpan<byte>.Empty : data.AsSpan(offset, length);
        }

        var entitiesText = DecodeText(Lump(LumpEntities));
        var parsedEntities = ParseEntities(entitiesText);
        var stringData = Lump(LumpTexDataStringData);
        var stringTable = Lump(LumpTexDataStringTable);

        var texData = ParseTexData(Lump(LumpTexData), stringData, stringTable);
        var texInfos = ParseTexInfos(Lump(LumpTexInfo));
        var vertices = ParseVertices(Lump(LumpVertexes));
        var edges = ParseEdges(Lump(LumpEdges));
        var surfEdges = ParseSurfEdges(Lump(LumpSurfEdges));

        var scene = new SceneBuilder
        {
            Kind = SceneAssetKind.Scene,
            SourcePath = mapResourcePath,
        };
        var entity = scene.AddEntity("worldspawn");
        entity.SourcePath = mapResourcePath;
        entity.HasGraphics = true;
        var worldNode = new SceneNodeBuilder { Name = "world", ParentIndex = -1 };
        entity.Nodes.Add(worldNode);

        // Join the embedded LUMP_PAKFILE ZIP before parsing materials so map-local VMT patches
        // inside the pakfile resolve their includes against the game VPKs. SetMapPakFile
        // replaces the previous map's pak so two maps of one mount cannot leak overrides.
        var pakLump = Lump(LumpPakFile);
        var hasPak = pakLump.Length > 0;
        if (hasPak && fileSystem is not null)
            fileSystem.SetMapPakFile(pakLump.ToArray());

        var materialFallbacks = new Dictionary<string, MaterialBuilder>(StringComparer.OrdinalIgnoreCase);
        var meshStates = new Dictionary<string, MaterialMeshState>(StringComparer.OrdinalIgnoreCase);
        var renderedFaces = 0;
        var skippedToolFaces = 0;

        var facesLumpBytes = Lump(LumpFaces).ToArray();
        var facesLump = facesLumpBytes.AsSpan();
        var totalFaceCount = facesLump.Length / FaceSize;
        ResolveWorldFaceRange(Lump(LumpModels), totalFaceCount, out var firstFace,
            out var faceCount);
        var lightingLump = Lump(LumpLighting);
        if (lightingLump.IsEmpty) lightingLump = Lump(LumpLightingHdr);
        var lightmapTexturePath = MapLightmapResourcePath(mapResourcePath);
        var lightmapBlocks = CollectLightmapBlocks(facesLump, texInfos, lightingLump,
            firstFace, faceCount);
        var lightmapAtlas = BspLightmapBuilder.Build(lightingLump, lightmapBlocks);
        var lightmapRects = lightmapAtlas?.FaceRects;

        for (var faceIndex = firstFace; faceIndex < firstFace + faceCount; faceIndex++)
        {
            var faceBase = faceIndex * FaceSize;
            var firstEdge = BinaryPrimitives.ReadInt32LittleEndian(facesLump.Slice(faceBase + 4, 4));
            var numEdges = BinaryPrimitives.ReadInt16LittleEndian(facesLump.Slice(faceBase + 8, 2));
            var texInfoIndex = BinaryPrimitives.ReadInt16LittleEndian(facesLump.Slice(faceBase + 10, 2));
            if (numEdges < 3 || texInfoIndex < 0 || texInfoIndex >= texInfos.Length)
                continue;
            if (firstEdge < 0 || firstEdge + numEdges > surfEdges.Length)
                continue;

            var texInfo = texInfos[texInfoIndex];
            if (texInfo.TexData < 0 || texInfo.TexData >= texData.Length)
                continue;
            var dataEntry = texData[texInfo.TexData];
            var materialName = dataEntry.NameNormalized;
            if (materialName.Length == 0) continue;
            if (SkippedMaterials.Contains(materialName))
            {
                skippedToolFaces++;
                continue;
            }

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

            var normal = ComputeVisibleNormal(vertices, polygon);
            if (normal is null) continue;

            var materialPath = "materials/" + materialName;
            if (!materialFallbacks.TryGetValue(materialPath, out var fallback))
            {
                if (materialFallbacks.Count >= 4000) continue;
                fallback = CreateMaterial(fileSystem, materialPath);
                materialFallbacks[materialPath] = fallback;
                scene.Materials.Add(fallback);
            }

            if (!meshStates.TryGetValue(materialPath, out var state))
            {
                state = new MaterialMeshState(materialPath);
                meshStates[materialPath] = state;
            }

            var width = Math.Max(dataEntry.Width, 1);
            var height = Math.Max(dataEntry.Height, 1);
            var verts = texInfo.TextureVecs;
            var lightmapMinsX = BinaryPrimitives.ReadInt32LittleEndian(facesLump.Slice(faceBase + 28, 4));
            var lightmapMinsY = BinaryPrimitives.ReadInt32LittleEndian(facesLump.Slice(faceBase + 32, 4));
            var hasFaceRect = lightmapAtlas is not null && lightmapRects is not null &&
                              lightmapRects.TryGetValue(faceIndex, out _);
            var lightmapVecs = texInfo.LightmapVecs;
            // A face's vertex list is clockwise when viewed from the front. PetrolEngine's
            // authored meshes use the same clockwise-front convention (FrontCounterClockwise),
            // so the source order is kept and the shading normal is the visible face normal.
            if (state.Geometry.Positions.Count + polygon.Count > ModelBuilder.MaxVertices)
                state.FlushInto(entity, fallback);

            var baseVertex = (uint)state.Geometry.Positions.Count;
            foreach (var vertexIndex in polygon)
            {
                var sourcePosition = vertices[vertexIndex];
                var u = (sourcePosition.X * verts[0] + sourcePosition.Y * verts[1] +
                         sourcePosition.Z * verts[2] + verts[3]) / width;
                var v = (sourcePosition.X * verts[4] + sourcePosition.Y * verts[5] +
                         sourcePosition.Z * verts[6] + verts[7]) / height;
                var uv1 = new Vec2(0f, 0f);
                if (hasFaceRect && lightmapRects is not null && lightmapAtlas is not null &&
                    lightmapRects.TryGetValue(faceIndex, out var rect))
                {
                    var s = sourcePosition.X * lightmapVecs[0] + sourcePosition.Y * lightmapVecs[1] +
                            sourcePosition.Z * lightmapVecs[2] + lightmapVecs[3];
                    var t = sourcePosition.X * lightmapVecs[4] + sourcePosition.Y * lightmapVecs[5] +
                            sourcePosition.Z * lightmapVecs[6] + lightmapVecs[7];
                    // Half-texel inset within the packed face rect (width = sizeX + 1 luxels).
                    var u1 = (rect.X + (s - lightmapMinsX) + 0.5f) / lightmapAtlas.Width;
                    var v1 = (rect.Y + (t - lightmapMinsY) + 0.5f) / lightmapAtlas.Height;
                    if (float.IsFinite(u1) && float.IsFinite(v1))
                        uv1 = new Vec2(u1, v1);
                }
                state.Geometry.AddVertex(
                    new Vec3(sourcePosition.X * SourceUnitsToEngine,
                             sourcePosition.Y * SourceUnitsToEngine,
                             sourcePosition.Z * SourceUnitsToEngine),
                    normal.Value,
                    new Vec2(u, v));
                state.Geometry.Uv1.Add(uv1);
            }
            for (var j = 1; j < polygon.Count - 1; j++)
            {
                state.Geometry.AddTriangle(baseVertex, baseVertex + (uint)j, baseVertex + (uint)j + 1);
                state.TriangleCount++;
            }
            renderedFaces++;
        }

        foreach (var state in meshStates.Values)
            state.FlushInto(entity, materialFallbacks[state.MaterialPath]);

        // Static solid worldspawn collision (visible solid faces plus clip brushes). These are
        // neutral TriangleMesh collider descriptors applied into PhysicsWorld by Scene::applySceneAsset.
        foreach (var collider in BspCollisionLoader.LoadWorldColliders(data, mapResourcePath))
            entity.Colliders.Add(collider);

        var pendingParents = new List<(SceneEntityBuilder Child, string ParentName)>();
        // Brush entities reference a submodel via model "*N". Build each submodel as its own
        // SceneEntityBuilder and let the entity converter create components/outputs.
        var modelLump = Lump(LumpModels);
        var models = ParseModelInfos(modelLump);
        SceneEntityBuilder? BuildBrushEntity(BspEntity source, int sourceIndex)
        {
            if (!source.KeyValues.TryGetValue("model", out var modelText) ||
                !BspEntityConverter.TryGetModelIndex(modelText, out var modelIndex) ||
                modelIndex < 0 || modelIndex >= models.Length)
                return null;
            var info = models[modelIndex];
            var entityId = BspEntityConverter.EntityId(source, sourceIndex);
            var builder = scene.AddEntity(entityId);
            var sourceOrigin = source.Origin ??
                               (source.KeyValues.TryGetValue("origin", out var originText) &&
                                ParseVec3(originText) is { } parsedOrigin
                                   ? parsedOrigin
                                   : info.Origin);
            var position = new Vec3(sourceOrigin.X * SourceUnitsToEngine,
                sourceOrigin.Y * SourceUnitsToEngine,
                sourceOrigin.Z * SourceUnitsToEngine);
            var sourceAngles = source.Angles ??
                               (source.KeyValues.TryGetValue("angles", out var anglesText) &&
                                ParseVec3(anglesText) is { } parsedAngles
                                   ? parsedAngles
                                   : default);
            var rotation = SourceAnglesToQuaternion(sourceAngles);
            builder.SourcePath = mapResourcePath;
            builder.Position = position;
            builder.Root.Position = position;
            builder.Rotation = rotation;
            builder.Root.Rotation = rotation;
            var className = source.ClassName.ToLowerInvariant();
            var isTrigger = className is "trigger_once" or "trigger_multiple";
            var kinematic = className is "func_door" or "func_door_rotating" or "func_button"
                or "func_movelinear" or "func_rot_button";
            if (!isTrigger && info.FirstFace >= 0 && info.FaceCount > 0)
            {
                builder.HasGraphics = true;
                const string rootNode = "root";
                builder.Nodes.Add(new SceneNodeBuilder { Name = rootNode, ParentIndex = -1 });
                BuildSubmodelMeshes(scene, builder, rootNode, info.FirstFace, info.FaceCount,
                    facesLumpBytes, texData, texInfos, vertices, edges, surfEdges,
                    mapResourcePath, materialFallbacks, fileSystem);
            }
            foreach (var collider in BspCollisionLoader.LoadModelColliders(data,
                         mapResourcePath, modelIndex, isTrigger, kinematic,
                         entityId + "_collision"))
                builder.Colliders.Add(collider);
            if (source.KeyValues.TryGetValue("parentname", out var brushParent) &&
                !string.IsNullOrWhiteSpace(brushParent))
                pendingParents.Add((builder, brushParent.Trim()));
            return builder;
        }

        if (lightmapAtlas is not null)
        {
            foreach (var material in materialFallbacks.Values)
                material.SetTexture("lightmap_texture", lightmapTexturePath);
        }

        var warnings = new List<string>();
        var staticProps = ParseStaticProps(Lump(LumpGameLump), data, warnings);
        var propTargets = new Dictionary<string, List<SceneEntityBuilder>>(StringComparer.OrdinalIgnoreCase);
        var propCounts = PlaceProps(scene, staticProps, parsedEntities, fileSystem, warnings,
            propTargets, pendingParents);

        AddLights(entity, parsedEntities, worldNode);

        // func_door without an explicit distance computes its travel from the submodel AABB
        // projected onto movedir (Source inches -> engine cm). The component applies the lip.
        float ComputeDoorDistance(BspEntity source)
        {
            if (!source.KeyValues.TryGetValue("model", out var modelText) ||
                !BspEntityConverter.TryGetModelIndex(modelText, out var modelIndex) ||
                modelIndex < 0 || modelIndex >= models.Length)
                return 0f;
            var info = models[modelIndex];
            var size = new Vec3(MathF.Abs(info.Maxs.X - info.Mins.X),
                MathF.Abs(info.Maxs.Y - info.Mins.Y),
                MathF.Abs(info.Maxs.Z - info.Mins.Z));
            if (size.X <= 0f && size.Y <= 0f && size.Z <= 0f) return 0f;
            var movedir = BspEntityConverter.ComputeMovedir(source);
            var projection = MathF.Abs(movedir.X) * size.X + MathF.Abs(movedir.Y) * size.Y +
                             MathF.Abs(movedir.Z) * size.Z;
            var centimeters = projection * SourceUnitsToEngine;
            return float.IsFinite(centimeters) && centimeters > 0f ? centimeters : 0f;
        }

        BspEntityConverter.ConvertEntities(scene, parsedEntities, BuildBrushEntity, propTargets,
            computeDoorDistance: ComputeDoorDistance);
        AttachParents(scene, pendingParents);

        var spawn = ResolveSpawn(parsedEntities);
        if (!string.IsNullOrEmpty(spawn.ClassName))
        {
            entity.AddComponent("engine.spawn_point")
                .Set("position", spawn.Position)
                .Set("forward", spawn.Forward);
        }
        return new BspSceneResult
        {
            Scene = scene,
            SpawnPosition = spawn.Position,
            SpawnForward = spawn.Forward,
            SpawnYawEngineDegrees = spawn.YawEngine,
            SpawnPitchEngineDegrees = spawn.PitchEngine,
            SpawnClassName = spawn.ClassName,
            Entities = parsedEntities,
            HasEmbeddedPak = hasPak,
            RenderedFaceCount = renderedFaces,
            SkippedToolFaceCount = skippedToolFaces,
            StaticProps = staticProps,
            PlacedPropCount = propCounts.Placed,
            SkippedPropCount = propCounts.Skipped,
            Warnings = warnings,
            LightmapAtlas = lightmapAtlas,
            LightmapTexturePath = lightmapAtlas is null ? null : lightmapTexturePath,
        };
    }

    public static BuiltResource? LoadLightmapTexture(byte[] data, string mapResourcePath)
    {
        ArgumentNullException.ThrowIfNull(data);
        var lumps = ReadLumps(data);
        ReadOnlySpan<byte> Lump(int index)
        {
            var (offset, length, _) = lumps[index];
            return length == 0 ? ReadOnlySpan<byte>.Empty : data.AsSpan(offset, length);
        }
        var lightingLump = Lump(LumpLighting);
        if (lightingLump.IsEmpty) lightingLump = Lump(LumpLightingHdr);
        if (lightingLump.IsEmpty) return null;
        var texInfos = ParseTexInfos(Lump(LumpTexInfo));
        var facesLump = Lump(LumpFaces);
        ResolveWorldFaceRange(Lump(LumpModels), facesLump.Length / FaceSize,
            out var firstFace, out var faceCount);
        var blocks = CollectLightmapBlocks(facesLump, texInfos, lightingLump,
            firstFace, faceCount);
        var atlas = BspLightmapBuilder.Build(lightingLump, blocks);
        return atlas?.CreateTextureBuilder().Build();
    }

    private sealed class MaterialMeshState
    {
        public MaterialMeshState(string materialPath)
        {
            MaterialPath = materialPath;
            Geometry = new ModelBuilder { Name = materialPath };
        }

        public string MaterialPath { get; }
        public ModelBuilder Geometry { get; private set; }
        public int TriangleCount { get; set; }

        public void FlushInto(SceneEntityBuilder entity, MaterialBuilder material,
            string nodeName = "world")
        {
            if (TriangleCount == 0 || Geometry.Positions.Count == 0) return;
            var mesh = new SceneMeshBuilder
            {
                Node = nodeName,
                Geometry = Geometry,
                Enabled = true,
                LinkNode = true,
            };
            mesh.AtomMaterials.Add(material);
            mesh.AtomMaterialResources.Add(MaterialPath);
            mesh.RenderAtoms.Add(new SceneRenderAtom(
                0u,
                (uint)TriangleCount,
                0u,
                (uint)Geometry.Positions.Count,
                0u));
            entity.Meshes.Add(mesh);

            Geometry = new ModelBuilder { Name = MaterialPath };
            TriangleCount = 0;
        }
    }

    private static MaterialBuilder CreateMaterial(SourceFileSystem? fileSystem, string materialPath)
    {
        // Parse the VMT (including map-pak VMT patches) into the inline material so scenes keep
        // their appearance even when a material resource loader is not registered for the
        // pak-local path. Missing VMTs fall back to a plain diffuse material.
        if (fileSystem is not null && fileSystem.Exists(materialPath + ".vmt"))
        {
            try
            {
                return VmtParser.LoadMaterial(fileSystem, materialPath, materialPath);
            }
            catch (Exception)
            {
                // Fall through to the minimal fallback material.
            }
        }
        return CreateFallbackMaterial(materialPath);
    }

    private static MaterialBuilder CreateFallbackMaterial(string materialPath)
    {
        var builder = new MaterialBuilder(materialPath)
            .SetShader("source/lightmapped")
            .SetIntensity(1.0f)
            .SetAlphaRef(0.5f)
            .SetColorPass(true)
            .SetParameter("alphaRef", 0.5f);
        builder.SetTexture("diffuse_texture", materialPath);
        return builder;
    }

    private readonly record struct TexDataEntry(string NameNormalized, int Width, int Height);

    private readonly record struct BspModelInfo(Vec3 Mins, Vec3 Maxs, Vec3 Origin,
        int FirstFace, int FaceCount);

    private readonly record struct FaceTexInfo(float[] TextureVecs, float[] LightmapVecs, int TexData);

    private static BspModelInfo[] ParseModelInfos(ReadOnlySpan<byte> modelsLump)
    {
        if (modelsLump.Length < ModelSize) return Array.Empty<BspModelInfo>();
        var count = modelsLump.Length / ModelSize;
        var result = new BspModelInfo[count];
        for (var i = 0; i < count; i++)
        {
            var data = modelsLump.Slice(i * ModelSize, ModelSize);
            var mins = new Vec3(
                BinaryPrimitives.ReadSingleLittleEndian(data.Slice(0, 4)),
                BinaryPrimitives.ReadSingleLittleEndian(data.Slice(4, 4)),
                BinaryPrimitives.ReadSingleLittleEndian(data.Slice(8, 4)));
            var maxs = new Vec3(
                BinaryPrimitives.ReadSingleLittleEndian(data.Slice(12, 4)),
                BinaryPrimitives.ReadSingleLittleEndian(data.Slice(16, 4)),
                BinaryPrimitives.ReadSingleLittleEndian(data.Slice(20, 4)));
            var origin = new Vec3(
                BinaryPrimitives.ReadSingleLittleEndian(data.Slice(24, 4)),
                BinaryPrimitives.ReadSingleLittleEndian(data.Slice(28, 4)),
                BinaryPrimitives.ReadSingleLittleEndian(data.Slice(32, 4)));
            var firstFace = BinaryPrimitives.ReadInt32LittleEndian(data.Slice(40, 4));
            var faceCount = BinaryPrimitives.ReadInt32LittleEndian(data.Slice(44, 4));
            result[i] = new BspModelInfo(mins, maxs, origin, firstFace, faceCount);
        }
        return result;
    }

    private static void BuildSubmodelMeshes(
        SceneBuilder scene, SceneEntityBuilder targetEntity, string rootNodeName,
        int firstFace, int faceCount, ReadOnlySpan<byte> facesLump,
        TexDataEntry[] texData, FaceTexInfo[] texInfos, Vec3[] vertices, Edge[] edges,
        int[] surfEdges, string mapResourcePath,
        Dictionary<string, MaterialBuilder> materialFallbacks, SourceFileSystem? fileSystem)
    {
        if (firstFace < 0 || faceCount <= 0 || facesLump.Length < FaceSize) return;
        var totalFaces = facesLump.Length / FaceSize;
        if (firstFace + faceCount > totalFaces) return;
        var meshStates = new Dictionary<string, MaterialMeshState>(StringComparer.OrdinalIgnoreCase);
        for (var faceIndex = firstFace; faceIndex < firstFace + faceCount; faceIndex++)
        {
            var faceBase = faceIndex * FaceSize;
            var firstEdge = BinaryPrimitives.ReadInt32LittleEndian(facesLump.Slice(faceBase + 4, 4));
            var numEdges = BinaryPrimitives.ReadInt16LittleEndian(facesLump.Slice(faceBase + 8, 2));
            var texInfoIndex = BinaryPrimitives.ReadInt16LittleEndian(facesLump.Slice(faceBase + 10, 2));
            if (numEdges < 3 || texInfoIndex < 0 || texInfoIndex >= texInfos.Length) continue;
            if (firstEdge < 0 || firstEdge + numEdges > surfEdges.Length) continue;
            var texInfo = texInfos[texInfoIndex];
            if (texInfo.TexData < 0 || texInfo.TexData >= texData.Length) continue;
            var dataEntry = texData[texInfo.TexData];
            var materialName = dataEntry.NameNormalized;
            if (materialName.Length == 0 || SkippedMaterials.Contains(materialName)) continue;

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
            var normal = ComputeVisibleNormal(vertices, polygon);
            if (normal is null) continue;
            var materialPath = "materials/" + materialName;
            if (!materialFallbacks.TryGetValue(materialPath, out var fallback))
            {
                if (materialFallbacks.Count >= 4000) continue;
                fallback = CreateMaterial(fileSystem, materialPath);
                materialFallbacks[materialPath] = fallback;
                scene.Materials.Add(fallback);
            }
            if (!meshStates.TryGetValue(materialPath, out var state))
            {
                state = new MaterialMeshState(materialPath);
                meshStates[materialPath] = state;
            }
            if (state.Geometry.Positions.Count + polygon.Count > ModelBuilder.MaxVertices)
                state.FlushInto(targetEntity, fallback, rootNodeName);
            var width = Math.Max(dataEntry.Width, 1);
            var height = Math.Max(dataEntry.Height, 1);
            var verts = texInfo.TextureVecs;
            var baseVertex = (uint)state.Geometry.Positions.Count;
            foreach (var vertexIndex in polygon)
            {
                var sourcePosition = vertices[vertexIndex];
                var u = (sourcePosition.X * verts[0] + sourcePosition.Y * verts[1] +
                         sourcePosition.Z * verts[2] + verts[3]) / width;
                var v = (sourcePosition.X * verts[4] + sourcePosition.Y * verts[5] +
                         sourcePosition.Z * verts[6] + verts[7]) / height;
                state.Geometry.AddVertex(
                    new Vec3(sourcePosition.X * SourceUnitsToEngine,
                             sourcePosition.Y * SourceUnitsToEngine,
                             sourcePosition.Z * SourceUnitsToEngine),
                    normal.Value,
                    new Vec2(u, v));
                state.Geometry.Uv1.Add(new Vec2(0f, 0f));
            }
            for (var j = 1; j < polygon.Count - 1; j++)
            {
                state.Geometry.AddTriangle(baseVertex, baseVertex + (uint)j, baseVertex + (uint)j + 1);
                state.TriangleCount++;
            }
        }
        foreach (var state in meshStates.Values)
            state.FlushInto(targetEntity, materialFallbacks[state.MaterialPath], rootNodeName);
    }

    private readonly record struct Edge(int V0, int V1);

    private static TexDataEntry[] ParseTexData(ReadOnlySpan<byte> lump, ReadOnlySpan<byte> stringData,
        ReadOnlySpan<byte> stringTable)
    {
        var count = lump.Length / TexDataSize;
        var result = new TexDataEntry[count];
        var stringCount = stringTable.Length / 4;
        for (var i = 0; i < count; i++)
        {
            var data = lump.Slice(i * TexDataSize, TexDataSize);
            var nameIndex = BinaryPrimitives.ReadInt32LittleEndian(data.Slice(12, 4));
            var width = BinaryPrimitives.ReadInt32LittleEndian(data.Slice(16, 4));
            var height = BinaryPrimitives.ReadInt32LittleEndian(data.Slice(20, 4));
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
            result[i] = new TexDataEntry(normalized, width, height);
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
            var texDataIndex = BinaryPrimitives.ReadInt32LittleEndian(data.Slice(68, 4));
            result[i] = new FaceTexInfo(textureVecs, lightmapVecs, texDataIndex);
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

    private static Vec3? ComputeVisibleNormal(Vec3[] vertices, List<int> polygon)
    {
        if (polygon.Count < 3) return null;
        var origin = vertices[polygon[0]];
        for (var j = 1; j < polygon.Count - 1; j++)
        {
            var p = vertices[polygon[j]];
            var q = vertices[polygon[j + 1]];
            var a = new Vec3(p.X - origin.X, p.Y - origin.Y, p.Z - origin.Z);
            var b = new Vec3(q.X - origin.X, q.Y - origin.Y, q.Z - origin.Z);
            var cross = new Vec3(
                a.Y * b.Z - a.Z * b.Y,
                a.Z * b.X - a.X * b.Z,
                a.X * b.Y - a.Y * b.X);
            var length = MathF.Sqrt(cross.X * cross.X + cross.Y * cross.Y + cross.Z * cross.Z);
            if (length <= 1e-6f) continue;
            if (!float.IsFinite(length)) return null;
            // Source faces are clockwise viewed from the front, so cross(b-a,c-a) points
            // away from the visible side; negate it for the outward shading normal.
            return new Vec3(-cross.X / length, -cross.Y / length, -cross.Z / length);
        }
        return null;
    }

    private static string DecodeText(ReadOnlySpan<byte> data)
    {
        if (data.IsEmpty) return string.Empty;
        var length = data.Length;
        while (length > 0 && data[length - 1] == 0) length--;
        var text = Encoding.UTF8.GetString(data[..length]);
        return text.Length > 0 && text[0] == '\uFEFF' ? text[1..] : text;
    }

    private static List<BspEntity> ParseEntities(string text)
    {
        var entities = new List<BspEntity>();
        var tokenizer = new ValveTokenizer(text);
        while (true)
        {
            var token = tokenizer.Next();
            if (token.Kind == ValveTokenKind.End) break;
            if (token.Kind != ValveTokenKind.OpenBrace) continue;

            var values = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
            var pairs = new List<KeyValuePair<string, string>>();
            while (true)
            {
                var key = tokenizer.Next();
                if (key.Kind == ValveTokenKind.CloseBrace || key.Kind == ValveTokenKind.End) break;
                if (key.Kind != ValveTokenKind.String) continue;
                var value = tokenizer.Next();
                if (value.Kind != ValveTokenKind.String) break;
                values[key.Text] = value.Text;
                pairs.Add(new KeyValuePair<string, string>(key.Text, value.Text));
            }
            if (values.Count == 0) continue;
            var className = values.TryGetValue("classname", out var cls) ? cls : string.Empty;
            Vec3? origin = values.TryGetValue("origin", out var originText) ? ParseVec3(originText) : null;
            Vec3? angles = values.TryGetValue("angles", out var anglesText) ? ParseVec3(anglesText) : null;
            entities.Add(new BspEntity
            {
                ClassName = className,
                KeyValues = values,
                Pairs = pairs,
                Origin = origin,
                Angles = angles,
            });
        }
        return entities;
    }

    private static Vec3? ParseVec3(string text)
    {
        var parts = text.Split((char[]?)null, StringSplitOptions.RemoveEmptyEntries);
        if (parts.Length < 3) return null;
        if (!float.TryParse(parts[0], NumberStyles.Float, CultureInfo.InvariantCulture, out var x) ||
            !float.TryParse(parts[1], NumberStyles.Float, CultureInfo.InvariantCulture, out var y) ||
            !float.TryParse(parts[2], NumberStyles.Float, CultureInfo.InvariantCulture, out var z))
            return null;
        if (!float.IsFinite(x) || !float.IsFinite(y) || !float.IsFinite(z)) return null;
        return new Vec3(x, y, z);
    }

    private static (Vec3 Position, Vec3 Forward, float YawEngine, float PitchEngine, string? ClassName)
        ResolveSpawn(List<BspEntity> entities)
    {
        string[] priorities =
        [
            "info_player_start",
            "info_player_terrorist",
            "info_player_counterterrorist",
        ];
        BspEntity? chosen = null;
        foreach (var className in priorities)
        {
            chosen = entities.FirstOrDefault(entity =>
                entity.ClassName.Equals(className, StringComparison.OrdinalIgnoreCase));
            if (chosen is not null) break;
        }
        if (chosen is null)
            return (default, new Vec3(1f, 0f, 0f), 0f, 0f, null);

        var origin = chosen.Origin ?? default;
        var angles = chosen.Angles ?? default;
        var sourcePitch = angles.X;
        var sourceYaw = angles.Y;
        var yawRad = sourceYaw * MathF.PI / 180f;
        var pitchRad = sourcePitch * MathF.PI / 180f;
        // Source AngleVectors: +X forward at yaw 0, pitch positive looks down.
        var forward = new Vec3(
            MathF.Cos(pitchRad) * MathF.Cos(yawRad),
            MathF.Cos(pitchRad) * MathF.Sin(yawRad),
            -MathF.Sin(pitchRad));
        return (
            new Vec3(origin.X * SourceUnitsToEngine, origin.Y * SourceUnitsToEngine,
                origin.Z * SourceUnitsToEngine),
            forward,
            sourceYaw - 90f,
            -sourcePitch,
            chosen.ClassName);
    }

    private static void AddLights(SceneEntityBuilder entity, List<BspEntity> entities, SceneNodeBuilder _)
    {
        var index = 0;
        foreach (var candidate in entities)
        {
            var isEnvironment = candidate.ClassName.Equals("light_environment", StringComparison.OrdinalIgnoreCase);
            var isPoint = candidate.ClassName.Equals("light", StringComparison.OrdinalIgnoreCase);
            if (!isEnvironment && !isPoint) continue;
            if (entity.Lights.Count >= 512) break;

            var origin = candidate.Origin ?? default;
            var colorText = candidate.KeyValues.TryGetValue("_light", out var light)
                ? light
                : candidate.KeyValues.TryGetValue("_lightHDR", out var hdr) ? hdr : null;
            var (color, multiplier) = ParseLightColor(colorText);
            var nodeName = $"light_{index++}";
            var node = new SceneNodeBuilder { Name = nodeName, ParentIndex = 0 };
            node.Local.Position = new Vec3(origin.X * SourceUnitsToEngine,
                origin.Y * SourceUnitsToEngine, origin.Z * SourceUnitsToEngine);
            entity.Nodes.Add(node);

            var lightBuilder = new SceneLightBuilder
            {
                Node = nodeName,
                Kind = isEnvironment ? SceneLightKind.Directional : SceneLightKind.Omni,
                Enabled = true,
                Color = color,
                Multiplier = multiplier,
                NearRange = isEnvironment ? 0f : 0f,
                FarRange = isEnvironment ? 100000f : 500f * SourceUnitsToEngine,
                Specular = true,
                ShadowCaster = false,
            };
            if (isPoint && candidate.KeyValues.TryGetValue("_distance", out var distanceText) &&
                float.TryParse(distanceText, NumberStyles.Float, CultureInfo.InvariantCulture, out var distance) &&
                float.IsFinite(distance) && distance > 0f)
            {
                lightBuilder.FarRange = distance * SourceUnitsToEngine;
            }
            entity.Lights.Add(lightBuilder);
        }
    }

    private static (Vec3 Color, float Multiplier) ParseLightColor(string? text)
    {
        if (string.IsNullOrWhiteSpace(text)) return (new Vec3(1f, 1f, 1f), 1f);
        var parts = text.Split((char[]?)null, StringSplitOptions.RemoveEmptyEntries);
        if (parts.Length < 3) return (new Vec3(1f, 1f, 1f), 1f);
        float Parse(int index, float fallback) =>
            index < parts.Length &&
            float.TryParse(parts[index], NumberStyles.Float, CultureInfo.InvariantCulture, out var value) &&
            float.IsFinite(value) ? value : fallback;
        var r = Math.Clamp(Parse(0, 255f) / 255f, 0f, 1f);
        var g = Math.Clamp(Parse(1, 255f) / 255f, 0f, 1f);
        var b = Math.Clamp(Parse(2, 255f) / 255f, 0f, 1f);
        var brightness = Parse(3, 255f);
        if (!float.IsFinite(brightness) || brightness <= 0f) brightness = 1f;
        return (new Vec3(r, g, b), Math.Max(brightness / 255f, 0.001f));
    }

    private static (int Offset, int Length, int Version)[] ReadLumps(byte[] data)
    {
        const int lumpEntrySize = 16;
        if (data.Length < 8 + LumpCount * lumpEntrySize)
            throw new InvalidDataException("BSP file is too short for a VBSP header.");
        if (data[0] != (byte)'V' || data[1] != (byte)'B' || data[2] != (byte)'S' || data[3] != (byte)'P')
            throw new InvalidDataException("Not a VBSP file (bad signature).");

        var version = BinaryPrimitives.ReadInt32LittleEndian(data.AsSpan(4));
        if (version is not (19 or 20 or 21))
            throw new NotSupportedException($"Unsupported BSP version {version}.");

        var lumps = new (int Offset, int Length, int Version)[LumpCount];
        for (var i = 0; i < LumpCount; i++)
        {
            var baseOffset = 8 + i * lumpEntrySize;
            var offset = BinaryPrimitives.ReadInt32LittleEndian(data.AsSpan(baseOffset));
            var length = BinaryPrimitives.ReadInt32LittleEndian(data.AsSpan(baseOffset + 4));
            var lumpVersion = BinaryPrimitives.ReadInt32LittleEndian(data.AsSpan(baseOffset + 8));
            if (offset < 0 || length < 0 || (long)offset + length > data.Length)
            {
                if (length == 0 && offset == 0)
                {
                    lumps[i] = (0, 0, lumpVersion);
                    continue;
                }
                throw new InvalidDataException($"BSP lump {i} is out of bounds (offset={offset}, length={length}).");
            }
            lumps[i] = (offset, length, lumpVersion);
        }
        return lumps;
    }

    private static string MapLightmapResourcePath(string mapResourcePath)
    {
        var normalized = mapResourcePath.Replace('\\', '/').Trim().Trim('/').ToLowerInvariant();
        if (normalized.EndsWith(".bsp", StringComparison.Ordinal))
            normalized = normalized[..^4];
        if (!normalized.StartsWith("maps/", StringComparison.Ordinal))
            normalized = "maps/" + normalized;
        return normalized + "_lightmap";
    }

    private static void ResolveWorldFaceRange(ReadOnlySpan<byte> modelsLump, int totalFaces,
        out int firstFace, out int faceCount)
    {
        firstFace = 0;
        faceCount = totalFaces;
        if (modelsLump.Length < ModelSize || totalFaces <= 0) return;
        var modelFirstFace = BinaryPrimitives.ReadInt32LittleEndian(modelsLump.Slice(40, 4));
        var modelFaceCount = BinaryPrimitives.ReadInt32LittleEndian(modelsLump.Slice(44, 4));
        if (modelFirstFace < 0 || modelFaceCount <= 0 ||
            modelFirstFace + modelFaceCount > totalFaces)
            return;
        firstFace = modelFirstFace;
        faceCount = modelFaceCount;
    }

    private static List<BspLightmapBlock> CollectLightmapBlocks(ReadOnlySpan<byte> facesLump,
        FaceTexInfo[] texInfos, ReadOnlySpan<byte> lighting, int firstFace, int faceCount)
    {
        var blocks = new List<BspLightmapBlock>();
        if (lighting.IsEmpty || facesLump.Length < FaceSize) return blocks;
        var totalFaces = facesLump.Length / FaceSize;
        if (firstFace < 0 || faceCount <= 0 || firstFace + faceCount > totalFaces) return blocks;
        for (var faceIndex = firstFace; faceIndex < firstFace + faceCount; faceIndex++)
        {
            var faceBase = faceIndex * FaceSize;
            var texInfoIndex = BinaryPrimitives.ReadInt16LittleEndian(
                facesLump.Slice(faceBase + 10, 2));
            if (texInfoIndex < 0 || texInfoIndex >= texInfos.Length) continue;
            var lightOfs = BinaryPrimitives.ReadInt32LittleEndian(facesLump.Slice(faceBase + 20, 4));
            if (lightOfs < 0) continue;
            var minsX = BinaryPrimitives.ReadInt32LittleEndian(facesLump.Slice(faceBase + 28, 4));
            var minsY = BinaryPrimitives.ReadInt32LittleEndian(facesLump.Slice(faceBase + 32, 4));
            var sizeX = BinaryPrimitives.ReadInt32LittleEndian(facesLump.Slice(faceBase + 36, 4));
            var sizeY = BinaryPrimitives.ReadInt32LittleEndian(facesLump.Slice(faceBase + 40, 4));
            if (sizeX < 0 || sizeY < 0) continue;
            var width = (long)sizeX + 1;
            var height = (long)sizeY + 1;
            if (width <= 0 || height <= 0 ||
                width > TextureBuilder.MaxDimension || height > TextureBuilder.MaxDimension)
                continue;
            blocks.Add(new BspLightmapBlock(faceIndex, minsX, minsY, (int)width, (int)height,
                lightOfs));
        }
        return blocks;
    }

    private static List<BspStaticProp> ParseStaticProps(ReadOnlySpan<byte> gameLump,
        ReadOnlySpan<byte> fileData, List<string> warnings)
    {
        var result = new List<BspStaticProp>();
        if (gameLump.Length < 4) return result;
        var lumpCount = BinaryPrimitives.ReadInt32LittleEndian(gameLump[..4]);
        if (lumpCount < 0)
        {
            AddWarning(warnings, "BSP game lump has a negative entry count.");
            return result;
        }
        if ((long)lumpCount * 16 > gameLump.Length - 4)
        {
            AddWarning(warnings, "BSP game lump directory is truncated; parsing available entries.");
            lumpCount = (gameLump.Length - 4) / 16;
        }
        for (var i = 0; i < lumpCount; i++)
        {
            var entryBase = 4 + i * 16;
            var entry = gameLump.Slice(entryBase, 16);
            var id = BinaryPrimitives.ReadUInt32LittleEndian(entry[..4]);
            if (id != StaticPropGameLumpId && id != StaticPropGameLumpIdAlt) continue;
            var version = BinaryPrimitives.ReadUInt16LittleEndian(entry.Slice(6, 2));
            var fileOfs = BinaryPrimitives.ReadInt32LittleEndian(entry.Slice(8, 4));
            var fileLen = BinaryPrimitives.ReadInt32LittleEndian(entry.Slice(12, 4));
            if (fileOfs < 0 || fileLen < 0 || (long)fileOfs + fileLen > fileData.Length)
            {
                AddWarning(warnings, "BSP sprp game lump data is out of bounds.");
                continue;
            }
            ParseSprp(fileData.Slice(fileOfs, fileLen), version, result, warnings);
        }
        return result;
    }

    private static void ParseSprp(ReadOnlySpan<byte> lump, ushort version,
        List<BspStaticProp> result, List<string> warnings)
    {
        if (lump.Length < 4)
        {
            AddWarning(warnings, "BSP sprp game lump is too short for its dictionary count.");
            return;
        }
        var offset = 0;
        var dictCount = BinaryPrimitives.ReadInt32LittleEndian(lump[..4]);
        offset += 4;
        if (dictCount < 0 || (long)dictCount * 128 > lump.Length - offset)
        {
            AddWarning(warnings, "BSP sprp model dictionary is out of bounds.");
            return;
        }
        var names = new List<string>(dictCount);
        for (var i = 0; i < dictCount; i++)
        {
            var nameBytes = lump.Slice(offset, 128);
            offset += 128;
            var end = 0;
            while (end < nameBytes.Length && nameBytes[end] != 0) end++;
            names.Add(Encoding.UTF8.GetString(nameBytes[..end]).Trim());
        }

        if (offset + 4 > lump.Length)
        {
            AddWarning(warnings, "BSP sprp leaf count is missing.");
            return;
        }
        var leafCount = BinaryPrimitives.ReadInt32LittleEndian(lump.Slice(offset, 4));
        offset += 4;
        if (leafCount < 0 || (long)leafCount * 2 > lump.Length - offset)
        {
            AddWarning(warnings, "BSP sprp leaf table is out of bounds.");
            return;
        }
        offset += leafCount * 2;

        if (offset + 4 > lump.Length)
        {
            AddWarning(warnings, "BSP sprp prop count is missing.");
            return;
        }
        var propCount = BinaryPrimitives.ReadInt32LittleEndian(lump.Slice(offset, 4));
        offset += 4;
        var recordSize = version switch
        {
            4 => 56,
            5 => 60,
            6 => 64,
            7 => 68,
            8 => 68,
            9 => 72,
            10 => 72,
            11 => 80,
            _ => -1,
        };
        if (recordSize < 0)
        {
            AddWarning(warnings, $"Unsupported BSP sprp version {version}.");
            return;
        }
        if (propCount < 0 || (long)propCount * recordSize > lump.Length - offset)
        {
            AddWarning(warnings, "BSP sprp prop records are truncated.");
            propCount = Math.Max(0, (lump.Length - offset) / recordSize);
        }

        for (var i = 0; i < propCount; i++)
        {
            var record = lump.Slice(offset, recordSize);
            offset += recordSize;
            var propType = BinaryPrimitives.ReadUInt16LittleEndian(record.Slice(24, 2));
            if (propType >= names.Count) continue;
            var origin = ReadVec3(record, 0);
            var angles = ReadVec3(record, 12);
            var skin = BinaryPrimitives.ReadInt32LittleEndian(record.Slice(32, 4));
            var scale = 1f;
            if (version >= 11)
            {
                scale = BinaryPrimitives.ReadSingleLittleEndian(record.Slice(76, 4));
                if (!float.IsFinite(scale) || scale <= 0f) scale = 1f;
            }
            result.Add(new BspStaticProp
            {
                ModelName = names[propType],
                Origin = origin,
                Angles = angles,
                Skin = skin,
                Scale = scale,
            });
        }
    }

    private readonly record struct PropPlacementCounts(int Placed, int Skipped);

    private static PropPlacementCounts PlaceProps(SceneBuilder scene,
        List<BspStaticProp> staticProps, List<BspEntity> entities,
        SourceFileSystem? fileSystem, List<string> warnings,
        Dictionary<string, List<SceneEntityBuilder>>? extraTargets = null,
        List<(SceneEntityBuilder Child, string ParentName)>? pendingParents = null)
    {
        var placed = 0;
        var skipped = 0;
        var modelCache = new Dictionary<string, MdlModel?>(StringComparer.OrdinalIgnoreCase);
        var materialCache = new Dictionary<string, MaterialBuilder>(StringComparer.OrdinalIgnoreCase);

        MdlModel? GetModel(string rawModel)
        {
            var normalized = rawModel.Trim().Replace('\\', '/').TrimStart('/').ToLowerInvariant();
            if (normalized.Length == 0) return null;
            if (!normalized.EndsWith(".mdl", StringComparison.Ordinal)) normalized += ".mdl";
            if (modelCache.TryGetValue(normalized, out var cached)) return cached;
            MdlModel? model = null;
            if (fileSystem is not null)
            {
                try
                {
                    model = MdlLoader.Load(fileSystem, normalized);
                }
                catch (Exception error)
                {
                    AddWarning(warnings, $"Skipping prop model '{normalized}': {error.Message}");
                }
            }
            else
            {
                AddWarning(warnings, $"Skipping prop model '{normalized}': no source filesystem.");
            }
            modelCache[normalized] = model;
            return model;
        }

        MaterialBuilder GetMaterial(string materialPath)
        {
            if (materialCache.TryGetValue(materialPath, out var cached)) return cached;
            var material = CreateMaterial(fileSystem, materialPath);
            materialCache[materialPath] = material;
            scene.Materials.Add(material);
            return material;
        }

        SceneEntityBuilder? PlaceOne(string id, string rawModel, Vec3 origin, Vec3 angles, int skin,
            float scale, bool addKinematicBoxCollider = false)
        {
            var model = GetModel(rawModel);
            if (model is null)
            {
                skipped++;
                return null;
            }
            IReadOnlyList<MdlPart> parts;
            try
            {
                parts = model.BuildParts(skin);
            }
            catch (Exception error)
            {
                AddWarning(warnings, $"Skipping broken prop model '{model.SourcePath}': {error.Message}");
                skipped++;
                return null;
            }
            if (parts.Count == 0)
            {
                AddWarning(warnings, $"Skipping empty prop model '{model.SourcePath}'.");
                skipped++;
                return null;
            }
            if (!float.IsFinite(scale) || scale <= 0f) scale = 1f;
            var entityId = id;
            var propEntity = scene.AddEntity(entityId);
            propEntity.SourcePath = model.SourcePath;
            propEntity.HasGraphics = true;
            var position = new Vec3(origin.X * SourceUnitsToEngine,
                origin.Y * SourceUnitsToEngine, origin.Z * SourceUnitsToEngine);
            var rotation = SourceAnglesToQuaternion(angles);
            propEntity.Position = position;
            propEntity.Rotation = rotation;
            propEntity.Root.Position = position;
            propEntity.Root.Rotation = rotation;
            var rootName = entityId + "_root";
            propEntity.Nodes.Add(new SceneNodeBuilder { Name = rootName, ParentIndex = -1 });
            var minX = float.PositiveInfinity;
            var minY = float.PositiveInfinity;
            var minZ = float.PositiveInfinity;
            var maxX = float.NegativeInfinity;
            var maxY = float.NegativeInfinity;
            var maxZ = float.NegativeInfinity;
            var hasBounds = false;
            foreach (var part in parts)
            {
                var material = GetMaterial(part.MaterialPath);
                var mesh = new SceneMeshBuilder
                {
                    Node = rootName,
                    Geometry = part.Geometry,
                    Enabled = true,
                    LinkNode = true,
                    ShadowCaster = true,
                };
                mesh.Local.Scale = new Vec3(scale, scale, scale);
                mesh.AtomMaterials.Add(material);
                mesh.AtomMaterialResources.Add(part.MaterialPath);
                mesh.RenderAtoms.Add(new SceneRenderAtom(
                    0u,
                    (uint)part.TriangleCount,
                    0u,
                    (uint)part.Geometry.Positions.Count,
                    0u));
                propEntity.Meshes.Add(mesh);
                if (addKinematicBoxCollider)
                {
                    foreach (var p in part.Geometry.Positions)
                    {
                        var sx = p.X * scale;
                        var sy = p.Y * scale;
                        var sz = p.Z * scale;
                        if (!float.IsFinite(sx) || !float.IsFinite(sy) || !float.IsFinite(sz)) continue;
                        if (sx < minX) minX = sx;
                        if (sy < minY) minY = sy;
                        if (sz < minZ) minZ = sz;
                        if (sx > maxX) maxX = sx;
                        if (sy > maxY) maxY = sy;
                        if (sz > maxZ) maxZ = sz;
                        hasBounds = true;
                    }
                }
            }
            if (addKinematicBoxCollider && hasBounds)
            {
                var center = new Vec3((minX + maxX) * 0.5f, (minY + maxY) * 0.5f, (minZ + maxZ) * 0.5f);
                var half = new Vec3(
                    MathF.Max(2f, (maxX - minX) * 0.5f),
                    MathF.Max(2f, (maxY - minY) * 0.5f),
                    MathF.Max(2f, (maxZ - minZ) * 0.5f));
                var collider = new SceneColliderBuilder
                {
                    Name = entityId + "_collision",
                    TemplateName = entityId + "_collision",
                    Enabled = true,
                    Dynamic = false,
                    Keyframed = true,
                    EditorOnly = false,
                    NoCollision = false,
                    IsTrigger = false,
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
                propEntity.Colliders.Add(collider);
            }
            placed++;
            return propEntity;
        }

        for (var i = 0; i < staticProps.Count; i++)
        {
            var prop = staticProps[i];
            PlaceOne($"prop_static_{i}", prop.ModelName, prop.Origin, prop.Angles,
                prop.Skin, prop.Scale);
        }

        var entityPropIndex = 0;
        foreach (var candidate in entities)
        {
            if (!PropEntityClasses.Contains(candidate.ClassName)) continue;
            if (!candidate.KeyValues.TryGetValue("model", out var model) ||
                string.IsNullOrWhiteSpace(model))
            {
                skipped++;
                continue;
            }
            var origin = candidate.Origin ??
                         (candidate.KeyValues.TryGetValue("origin", out var originText) &&
                          ParseVec3(originText) is { } parsedOrigin
                             ? parsedOrigin
                             : default);
            var angles = candidate.Angles ??
                         (candidate.KeyValues.TryGetValue("angles", out var anglesText) &&
                          ParseVec3(anglesText) is { } parsedAngles
                             ? parsedAngles
                             : default);
            var skin = 0;
            if (candidate.KeyValues.TryGetValue("skin", out var skinText) &&
                int.TryParse(skinText, NumberStyles.Integer, CultureInfo.InvariantCulture,
                    out var parsedSkin))
                skin = parsedSkin;
            var scale = 1f;
            if (candidate.KeyValues.TryGetValue("modelscale", out var scaleText) &&
                float.TryParse(scaleText, NumberStyles.Float, CultureInfo.InvariantCulture,
                    out var parsedScale) && float.IsFinite(parsedScale))
                scale = parsedScale;

            var isPropDoor = candidate.ClassName.Equals("prop_door_rotating", StringComparison.OrdinalIgnoreCase);
            var entityName = candidate.KeyValues.TryGetValue("targetname", out var targetName) &&
                             !string.IsNullOrWhiteSpace(targetName)
                ? targetName.Trim()
                : $"prop_entity_{entityPropIndex}";
            var placedEntity = PlaceOne(entityName, model, origin, angles, skin, scale,
                addKinematicBoxCollider: isPropDoor);
            if (placedEntity is not null)
            {
                if (isPropDoor)
                    BspEntityConverter.ConfigureEntity(placedEntity, candidate);
                if (pendingParents is not null &&
                    candidate.KeyValues.TryGetValue("parentname", out var parentName) &&
                    !string.IsNullOrWhiteSpace(parentName))
                {
                    pendingParents.Add((placedEntity, parentName.Trim()));
                }
                if (extraTargets is not null && !string.IsNullOrWhiteSpace(targetName))
                {
                    var key = targetName.Trim();
                    if (!extraTargets.TryGetValue(key, out var list))
                    {
                        list = new List<SceneEntityBuilder>();
                        extraTargets[key] = list;
                    }
                    list.Add(placedEntity);
                }
            }
            entityPropIndex++;
        }
        return new PropPlacementCounts(placed, skipped);
    }

    private static void AttachParents(SceneBuilder scene,
        List<(SceneEntityBuilder Child, string ParentName)> pendingParents)
    {
        if (pendingParents.Count == 0) return;
        var byName = new Dictionary<string, SceneEntityBuilder>(StringComparer.OrdinalIgnoreCase);
        foreach (var e in scene.Entities)
        {
            if (!string.IsNullOrWhiteSpace(e.Id) && !byName.ContainsKey(e.Id))
                byName[e.Id] = e;
        }
        foreach (var (child, parentName) in pendingParents)
        {
            if (!byName.TryGetValue(parentName, out var parent) || ReferenceEquals(parent, child) ||
                parent.LocalId == 0)
                continue;
            child.ParentLocalId = parent.LocalId;
        }
    }

    private static Vec3 ReadVec3(ReadOnlySpan<byte> data, int offset) => new(
        BinaryPrimitives.ReadSingleLittleEndian(data.Slice(offset, 4)),
        BinaryPrimitives.ReadSingleLittleEndian(data.Slice(offset + 4, 4)),
        BinaryPrimitives.ReadSingleLittleEndian(data.Slice(offset + 8, 4)));

    private static void AddWarning(List<string> warnings, string message)
    {
        warnings.Add(message);
        Console.Error.WriteLine("[source] " + message);
    }

    private static Quat SourceAnglesToQuaternion(Vec3 angles)
    {
        const float degToRad = MathF.PI / 180f;
        var pitch = angles.X * degToRad;
        var yaw = angles.Y * degToRad;
        var roll = angles.Z * degToRad;
        var cp = MathF.Cos(pitch);
        var sp = MathF.Sin(pitch);
        var cy = MathF.Cos(yaw);
        var sy = MathF.Sin(yaw);
        var cr = MathF.Cos(roll);
        var sr = MathF.Sin(roll);
        // Source AngleMatrix basis: X=forward, Y=left, Z=up.
        var forward = new Vec3(cp * cy, cp * sy, -sp);
        var left = new Vec3(sr * sp * cy - cr * sy, sr * sp * sy + cr * cy, sr * cp);
        var up = new Vec3(cr * sp * cy + sr * sy, cr * sp * sy - sr * cy, cr * cp);
        return QuatFromBasis(forward, left, up);
    }

    private static Quat QuatFromBasis(Vec3 c0, Vec3 c1, Vec3 c2)
    {
        var trace = c0.X + c1.Y + c2.Z;
        float x, y, z, w;
        if (trace > 0f)
        {
            var s = 0.5f / MathF.Sqrt(trace + 1f);
            w = 0.25f / s;
            x = (c1.Z - c2.Y) * s;
            y = (c2.X - c0.Z) * s;
            z = (c0.Y - c1.X) * s;
        }
        else if (c0.X > c1.Y && c0.X > c2.Z)
        {
            var s = 2f * MathF.Sqrt(1f + c0.X - c1.Y - c2.Z);
            w = (c1.Z - c2.Y) / s;
            x = 0.25f * s;
            y = (c0.Y + c1.X) / s;
            z = (c0.Z + c2.X) / s;
        }
        else if (c1.Y > c2.Z)
        {
            var s = 2f * MathF.Sqrt(1f + c1.Y - c0.X - c2.Z);
            w = (c2.X - c0.Z) / s;
            x = (c0.Y + c1.X) / s;
            y = 0.25f * s;
            z = (c1.Z + c2.Y) / s;
        }
        else
        {
            var s = 2f * MathF.Sqrt(1f + c2.Z - c0.X - c1.Y);
            w = (c0.Y - c1.X) / s;
            x = (c0.Z + c2.X) / s;
            y = (c1.Z + c2.Y) / s;
            z = 0.25f * s;
        }
        var length = MathF.Sqrt(x * x + y * y + z * z + w * w);
        if (!float.IsFinite(length) || length <= 1e-6f) return Quat.Identity;
        return new Quat(x / length, y / length, z / length, w / length);
    }
}
