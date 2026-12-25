using Microsoft.VisualStudio.TestTools.UnitTesting;
using Petrol;
using Petrol.SourceMount;

namespace Petrol.SourceMount.Tests;

[TestClass]
public sealed class BspSceneLoaderTests
{
    [TestMethod]
    public void Parses_synthetic_vbsp_v20_room_cube_into_scene_builder()
    {
        var bsp = SyntheticSourceFixtures.BuildCubeRoomBspV20();
        using var fs = new SourceFileSystem();

        var result = BspSceneLoader.Load(bsp, "maps/room", fs);
        Assert.AreEqual("info_player_start", result.SpawnClassName);
        Assert.AreEqual(64f * BspSceneLoader.SourceUnitsToEngine, result.SpawnPosition.X, 1e-3f);
        Assert.AreEqual(64f * BspSceneLoader.SourceUnitsToEngine, result.SpawnPosition.Y, 1e-3f);
        Assert.AreEqual(64f * BspSceneLoader.SourceUnitsToEngine, result.SpawnPosition.Z, 1e-3f);
        Assert.AreEqual(1, result.SkippedToolFaceCount);
        Assert.AreEqual(5, result.RenderedFaceCount);
        Assert.IsTrue(result.HasEmbeddedPak);
        Assert.IsTrue(fs.Exists("materials/brick/brick001.vmt"));

        var scene = result.Scene;
        Assert.AreEqual(SceneAssetKind.Scene, scene.Kind);
        Assert.AreEqual("maps/room", scene.SourcePath);
        Assert.AreEqual(1, scene.Materials.Count);
        Assert.AreEqual(1, scene.Entities.Count);
        var entity = scene.Entities[0];
        Assert.IsTrue(entity.HasGraphics);
        Assert.IsFalse(entity.Meshes.Any(mesh =>
            mesh.AtomMaterialResources.Any(path => path.Contains("tools/toolsnodraw"))));
        Assert.IsTrue(entity.Meshes.Count >= 1);
        Assert.IsTrue(entity.Lights.Count >= 1);

        var mesh = entity.Meshes[0];
        Assert.IsNotNull(mesh.Geometry);
        Assert.AreEqual(20, mesh.Geometry.Positions.Count);
        Assert.AreEqual(30, mesh.Geometry.Indices.Count);
        Assert.AreEqual("materials/brick/brick001", mesh.AtomMaterialResources.Single());
        Assert.AreEqual(1, mesh.AtomMaterials.Count);
        Assert.AreEqual("materials/brick/brick001", mesh.AtomMaterials[0].Name);
        Assert.AreEqual("materials/brick/brick001",
            mesh.AtomMaterials[0].Textures.Single(pair => pair.Key == "diffuse_texture").Value);

        // Floor normal points into the room (+Z), positions are Source inches scaled to cm.
        Assert.IsTrue(mesh.Geometry.Normals.Any(n => n.Z > 0.99f));
        Assert.IsTrue(mesh.Geometry.Normals.Any(n => n.X > 0.99f));
        Assert.IsTrue(mesh.Geometry.Normals.Any(n => n.Y < -0.99f));
        Assert.IsTrue(mesh.Geometry.Positions.Any(p => MathF.Abs(p.X - 128f * BspSceneLoader.SourceUnitsToEngine) < 1e-3f));
        // UVs divide the texinfo dot product by texdata width/height (64x64).
        Assert.IsTrue(mesh.Geometry.Uvs.Any(uv => MathF.Abs(uv.X - 2f) < 1e-3f || MathF.Abs(uv.Y - 2f) < 1e-3f));

        var built = scene.Build();
        Assert.AreEqual(ResourceType.Scene, built.Type);
    }

    [TestMethod]
    public void Builds_scene_through_convenience_helper()
    {
        var bsp = SyntheticSourceFixtures.BuildCubeRoomBspV20();
        var scene = BspSceneLoader.BuildScene(bsp, "maps/room");
        Assert.AreEqual(ResourceType.Scene, scene.Build().Type);
    }

    [TestMethod]
    public void Resolves_game_directory_with_subfolder_or_direct_content_folder()
    {
        var root = Path.Combine(Path.GetTempPath(), "petrol-source-dir-" + Guid.NewGuid().ToString("N"));
        var game = Path.Combine(root, "Half-Life 2", "hl2");
        Directory.CreateDirectory(Path.Combine(game, "maps"));
        try
        {
            Assert.AreEqual(Path.GetFullPath(game),
                SourceGameMount.ResolveGameDirectory(Path.Combine(root, "Half-Life 2"), null, "hl2"));
            Assert.AreEqual(Path.GetFullPath(game),
                SourceGameMount.ResolveGameDirectory(game, null, "hl2"));
            Assert.IsNull(SourceGameMount.ResolveGameDirectory(Path.Combine(root, "missing"), null, "hl2"));
        }
        finally
        {
            Directory.Delete(root, recursive: true);
        }
    }

    [TestMethod]
    public void Renders_only_world_model_faces_when_bsp_models_lump_is_present()
    {
        var models = new byte[48];
        System.Buffers.Binary.BinaryPrimitives.WriteInt32LittleEndian(models.AsSpan(40, 4), 0);
        System.Buffers.Binary.BinaryPrimitives.WriteInt32LittleEndian(models.AsSpan(44, 4), 1);
        var bsp = SyntheticSourceFixtures.BuildCubeRoomBspV20(modelsLump: models);
        using var fs = new SourceFileSystem();
        var result = BspSceneLoader.Load(bsp, "maps/room", fs);
        Assert.AreEqual(1, result.RenderedFaceCount);
        Assert.AreEqual(4, result.Scene.Entities[0].Meshes[0].Geometry!.Positions.Count);
    }

    [TestMethod]
    public void Map_local_embedded_materials_are_isolated_between_maps_of_one_mount()
    {
        using var fs = new SourceFileSystem();
        var mapOne = SyntheticSourceFixtures.BuildCubeRoomBspV20(
            pakMaterialVmt: "\"LightmappedGeneric\"\n{\n\t\"$basetexture\" \"brick/one\"\n}\n",
            extraPakEntries: new Dictionary<string, string>
            {
                ["materials/only_one.vmt"] = "\"LightmappedGeneric\" { \"$basetexture\" \"brick/one\" }",
            });
        var mapTwo = SyntheticSourceFixtures.BuildCubeRoomBspV20(
            pakMaterialVmt: "\"LightmappedGeneric\"\n{\n\t\"$basetexture\" \"brick/two\"\n}\n",
            extraPakEntries: new Dictionary<string, string>
            {
                ["materials/only_two.vmt"] = "\"LightmappedGeneric\" { \"$basetexture\" \"brick/two\" }",
            });

        var first = BspSceneLoader.Load(mapOne, "maps/map_one", fs);
        Assert.AreEqual("materials/brick/one",
            first.Scene.Entities[0].Meshes[0].AtomMaterials[0].Textures
                .Single(pair => pair.Key == "diffuse_texture").Value);
        Assert.IsTrue(fs.Exists("materials/only_one.vmt"));

        var second = BspSceneLoader.Load(mapTwo, "maps/map_two", fs);
        Assert.AreEqual("materials/brick/two",
            second.Scene.Entities[0].Meshes[0].AtomMaterials[0].Textures
                .Single(pair => pair.Key == "diffuse_texture").Value);
        Assert.IsFalse(fs.Exists("materials/only_one.vmt"));
        Assert.IsTrue(fs.Exists("materials/only_two.vmt"));
        // Reloading the first map restores its own override, not the previous map's.
        var firstAgain = BspSceneLoader.Load(mapOne, "maps/map_one", fs);
        Assert.AreEqual("materials/brick/one",
            firstAgain.Scene.Entities[0].Meshes[0].AtomMaterials[0].Textures
                .Single(pair => pair.Key == "diffuse_texture").Value);
        Assert.IsTrue(fs.Exists("materials/only_one.vmt"));
        Assert.IsFalse(fs.Exists("materials/only_two.vmt"));
    }

    [TestMethod]
    public void Resolves_shared_platform_and_hl2_content_directories()
    {
        var root = Path.Combine(Path.GetTempPath(), "petrol-source-shared-" + Guid.NewGuid().ToString("N"));
        var app = Path.Combine(root, "Portal");
        var game = Path.Combine(app, "portal");
        var hl2 = Path.Combine(app, "hl2");
        var platform = Path.Combine(app, "platform");
        Directory.CreateDirectory(game);
        Directory.CreateDirectory(hl2);
        Directory.CreateDirectory(platform);
        try
        {
            var shared = SourceGameMount.ResolveSharedContentDirectories(game);
            CollectionAssert.AreEquivalent(new[] { Path.GetFullPath(hl2), Path.GetFullPath(platform) },
                shared.ToArray());
            // The hl2 game directory does not add itself twice, but still shares platform.
            var hl2Shared = SourceGameMount.ResolveSharedContentDirectories(hl2);
            CollectionAssert.AreEqual(new[] { Path.GetFullPath(platform) }, hl2Shared.ToArray());
        }
        finally
        {
            Directory.Delete(root, recursive: true);
        }
    }
}
