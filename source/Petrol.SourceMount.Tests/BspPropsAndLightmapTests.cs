using Microsoft.VisualStudio.TestTools.UnitTesting;
using Petrol.SourceMount;
using static Petrol.SourceMount.Tests.SyntheticSourceFixtures;

namespace Petrol.SourceMount.Tests;

[TestClass]
public sealed class BspPropsAndLightmapTests
{
    private string? _tempDirectory;

    [TestInitialize]
    public void Setup()
    {
        _tempDirectory = Path.Combine(Path.GetTempPath(),
            "petrol-bsp-tests-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(_tempDirectory);
    }

    [TestCleanup]
    public void Cleanup()
    {
        if (_tempDirectory is not null && Directory.Exists(_tempDirectory))
            Directory.Delete(_tempDirectory, recursive: true);
    }

    [TestMethod]
    public void Generates_lightmap_atlas_uv1_and_binds_lightmap_texture()
    {
        var bsp = SyntheticSourceFixtures.BuildCubeRoomBspV20(includeLighting: true);
        using var fs = new SourceFileSystem();

        var result = BspSceneLoader.Load(bsp, "maps/room", fs);
        Assert.IsNotNull(result.LightmapAtlas);
        Assert.AreEqual("maps/room_lightmap", result.LightmapTexturePath);
        var atlas = result.LightmapAtlas!;
        Assert.AreEqual(5, atlas.PackedFaceCount);
        Assert.AreEqual(0, atlas.Width % 2);
        Assert.AreEqual(0, atlas.Height % 2);
        Assert.AreEqual(atlas.Width * atlas.Height * 4, atlas.Pixels.Length);

        Assert.IsTrue(atlas.FaceRects.TryGetValue(0, out var rect));
        Assert.AreEqual(2, rect.Width);
        Assert.AreEqual(2, rect.Height);
        var expectedLuxel = BspLightmapBuilder.DecodeLuxel(50, 80, 128, 0);
        var pixel = (rect.Y * atlas.Width + rect.X) * 4;
        Assert.AreEqual(expectedLuxel.R, atlas.Pixels[pixel]);
        Assert.AreEqual(expectedLuxel.G, atlas.Pixels[pixel + 1]);
        Assert.AreEqual(expectedLuxel.B, atlas.Pixels[pixel + 2]);
        Assert.AreEqual(255, atlas.Pixels[pixel + 3]);

        var mesh = result.Scene.Entities[0].Meshes[0];
        Assert.AreEqual(mesh.Geometry!.Positions.Count, mesh.Geometry.Uv1.Count);
        Assert.IsTrue(mesh.Geometry.Uv1.Any(uv => uv.X != 0f || uv.Y != 0f));
        Assert.AreEqual((rect.X + 0.5f) / atlas.Width, mesh.Geometry.Uv1[0].X, 1e-4f);
        Assert.AreEqual((rect.Y + 0.5f) / atlas.Height, mesh.Geometry.Uv1[0].Y, 1e-4f);

        var material = result.Scene.Materials.Single();
        Assert.AreEqual("maps/room_lightmap",
            material.Textures.Single(pair => pair.Key == "lightmap_texture").Value);

        var builtTexture = BspSceneLoader.LoadLightmapTexture(bsp, "maps/room");
        Assert.IsNotNull(builtTexture);
        Assert.AreEqual(ResourceType.Texture, builtTexture!.Type);
        Assert.AreEqual(ResourceType.Scene, result.Scene.Build().Type);
    }

    [TestMethod]
    public void Uses_zero_uv1_without_lighting()
    {
        var bsp = SyntheticSourceFixtures.BuildCubeRoomBspV20();
        using var fs = new SourceFileSystem();
        var result = BspSceneLoader.Load(bsp, "maps/room", fs);
        Assert.IsNull(result.LightmapAtlas);
        Assert.IsNull(result.LightmapTexturePath);
        var mesh = result.Scene.Entities[0].Meshes[0];
        Assert.AreEqual(mesh.Geometry!.Positions.Count, mesh.Geometry.Uv1.Count);
        Assert.IsTrue(mesh.Geometry.Uv1.All(uv => uv.X == 0f && uv.Y == 0f));
        Assert.IsFalse(result.Scene.Materials.Single().Textures
            .Any(pair => pair.Key == "lightmap_texture"));
        Assert.IsNull(BspSceneLoader.LoadLightmapTexture(bsp, "maps/room"));
    }

    [TestMethod]
    public void Lightmap_atlas_decodes_rgb_exp32_and_shelf_packs_multiple_faces()
    {
        var black = BspLightmapBuilder.DecodeLuxel(0, 0, 0, 0);
        Assert.AreEqual((0, 0, 0), black);
        var red = BspLightmapBuilder.DecodeLuxel(255, 0, 0, 0);
        Assert.IsTrue(red.R > 150);
        Assert.AreEqual(0, red.G);
        Assert.AreEqual(0, red.B);
        Assert.IsTrue(BspLightmapBuilder.DecodeLuxel(255, 0, 0, 1).R > red.R);
        Assert.IsTrue(BspLightmapBuilder.DecodeLuxel(255, 0, 0, -1).R < red.R);

        var lighting = new byte[16];
        // Face 10: 2x1 block at offset 0 (red then green).
        lighting[0] = 255; lighting[1] = 0; lighting[2] = 0; lighting[3] = 0;
        lighting[4] = 0; lighting[5] = 255; lighting[6] = 0; lighting[7] = 0;
        // Face 11: 1x2 block at offset 8 (blue, then white).
        lighting[8] = 0; lighting[9] = 0; lighting[10] = 255; lighting[11] = 0;
        lighting[12] = 255; lighting[13] = 255; lighting[14] = 255; lighting[15] = 0;

        var atlas = BspLightmapBuilder.Build(lighting, new[]
        {
            new BspLightmapBlock(10, 0, 0, 2, 1, 0),
            new BspLightmapBlock(11, 0, 0, 1, 2, 8),
        });
        Assert.IsNotNull(atlas);
        Assert.AreEqual(4, atlas!.Width);
        Assert.AreEqual(2, atlas.Height);
        Assert.AreEqual(new BspLightmapRect(0, 0, 1, 2), atlas.FaceRects[11]);
        Assert.AreEqual(new BspLightmapRect(1, 0, 2, 1), atlas.FaceRects[10]);

        var face10 = atlas.FaceRects[10];
        var p0 = (face10.Y * atlas.Width + face10.X) * 4;
        var p1 = (face10.Y * atlas.Width + face10.X + 1) * 4;
        var redDecoded = BspLightmapBuilder.DecodeLuxel(255, 0, 0, 0);
        var greenDecoded = BspLightmapBuilder.DecodeLuxel(0, 255, 0, 0);
        Assert.AreEqual(redDecoded.R, atlas.Pixels[p0]);
        Assert.AreEqual(redDecoded.G, atlas.Pixels[p0 + 1]);
        Assert.AreEqual(greenDecoded.G, atlas.Pixels[p1 + 1]);
        Assert.AreEqual(255, atlas.Pixels[p1 + 3]);

        var built = atlas.CreateTextureBuilder().Build();
        Assert.AreEqual(ResourceType.Texture, built.Type);
    }

    [TestMethod]
    public void Places_static_and_entity_props_with_cached_models_and_materials()
    {
        SyntheticModelFixtures.WriteModelFixture(_tempDirectory!, "models/props/crate.mdl");
        using var fs = SourceFileSystem.CreateForGameDirectory(_tempDirectory!);
        const string model = "models/props/crate.mdl";
        var gameLump = SyntheticSourceFixtures.BuildGameLumpWithSprp(11,
            new[]
            {
                new SyntheticSourceFixtures.StaticPropSpec(model, 20, 30, 40, 0, 90, 0, 1,
                    Scale: 1.5f),
            });
        const string extraEntities = """
            {
            "classname" "prop_dynamic"
            "model" "models/props/crate.mdl"
            "origin" "50 60 70"
            "angles" "0 90 0"
            "skin" "0"
            "modelscale" "2"
            }
            {
            "classname" "prop_dynamic_override"
            "model" "models/props/crate.mdl"
            "origin" "1 2 3"
            "angles" "0 0 0"
            "skin" "0"
            "modelscale" "1"
            }
            {
            "classname" "prop_physics"
            "model" "models/props/crate.mdl"
            "origin" "4 5 6"
            "angles" "0 0 0"
            "skin" "0"
            "modelscale" "1"
            }
            {
            "classname" "prop_physics_multiplayer"
            "model" "models/props/crate.mdl"
            "origin" "7 8 9"
            "angles" "0 0 0"
            "skin" "0"
            "modelscale" "1"
            }
            {
            "classname" "prop_dynamic"
            "model" "models/props/missing.mdl"
            "origin" "0 0 0"
            }
            """;
        var bsp = SyntheticSourceFixtures.BuildCubeRoomBspV20(gameLump: gameLump,
            extraEntities: extraEntities);
        var result = BspSceneLoader.Load(bsp, "maps/room", fs);

        Assert.AreEqual(1, result.StaticProps.Count);
        Assert.AreEqual(5, result.PlacedPropCount);
        Assert.AreEqual(1, result.SkippedPropCount);
        Assert.IsTrue(result.Warnings.Any(warning => warning.Contains("missing.mdl")));
        Assert.AreEqual(6, result.Scene.Entities.Count);
        // World brick material + prop skin 1 alt material + prop skin 0 material, cached once.
        Assert.AreEqual(3, result.Scene.Materials.Count);

        var staticProp = result.Scene.Entities.Single(entity => entity.Id == "prop_static_0");
        Assert.IsTrue(staticProp.HasGraphics);
        Assert.AreEqual(20f * BspSceneLoader.SourceUnitsToEngine, staticProp.Position.X, 1e-3f);
        Assert.AreEqual(30f * BspSceneLoader.SourceUnitsToEngine, staticProp.Position.Y, 1e-3f);
        Assert.AreEqual(40f * BspSceneLoader.SourceUnitsToEngine, staticProp.Position.Z, 1e-3f);
        Assert.AreEqual(MathF.Sqrt(0.5f), staticProp.Rotation.Z, 1e-3f);
        Assert.AreEqual(MathF.Sqrt(0.5f), staticProp.Rotation.W, 1e-3f);
        var staticMesh = staticProp.Meshes.Single();
        Assert.AreEqual(1.5f, staticMesh.Local.Scale.X, 1e-5f);
        Assert.AreEqual("materials/models/props/prop_alt", staticMesh.AtomMaterials[0].Name);
        Assert.AreEqual("materials/models/props/prop_alt",
            staticMesh.AtomMaterialResources[0]);
        Assert.AreEqual(4, staticMesh.Geometry!.Positions.Count);
        Assert.AreEqual(6, staticMesh.Geometry.Indices.Count);
        Assert.AreEqual(25.4f, staticMesh.Geometry.Positions[1].X, 1e-3f);
        Assert.AreEqual("source/vertexlit", staticMesh.AtomMaterials[0].Shader);
        Assert.AreEqual("materials/models/props/prop_alt",
            staticMesh.AtomMaterials[0].Textures
                .Single(pair => pair.Key == "diffuse_texture").Value);

        var dynamicProp = result.Scene.Entities.Single(entity => entity.Id == "prop_entity_0");
        Assert.AreEqual(50f * BspSceneLoader.SourceUnitsToEngine, dynamicProp.Position.X, 1e-3f);
        Assert.AreEqual(60f * BspSceneLoader.SourceUnitsToEngine, dynamicProp.Position.Y, 1e-3f);
        Assert.AreEqual(70f * BspSceneLoader.SourceUnitsToEngine, dynamicProp.Position.Z, 1e-3f);
        Assert.AreEqual(2f, dynamicProp.Meshes.Single().Local.Scale.X, 1e-5f);
        Assert.AreEqual("materials/models/props/prop",
            dynamicProp.Meshes.Single().AtomMaterials[0].Name);
        Assert.IsNotNull(result.Scene.Build());
    }

    [TestMethod]
    public void Parses_static_prop_records_for_versions_4_through_11()
    {
        SyntheticModelFixtures.WriteModelFixture(_tempDirectory!, "models/props/crate.mdl");
        using var fs = SourceFileSystem.CreateForGameDirectory(_tempDirectory!);
        const string model = "models/props/crate.mdl";
        for (var version = 4; version <= 11; version++)
        {
            var gameLump = SyntheticSourceFixtures.BuildGameLumpWithSprp(version,
                new[]
                {
                    new SyntheticSourceFixtures.StaticPropSpec(model, 1, 2, 3, 4, 5, 6, 2,
                        Scale: 1.75f),
                });
            var bsp = SyntheticSourceFixtures.BuildCubeRoomBspV20(gameLump: gameLump);
            var result = BspSceneLoader.Load(bsp, $"maps/v{version}", fs);
            Assert.AreEqual(1, result.StaticProps.Count, $"version {version}");
            var prop = result.StaticProps[0];
            Assert.AreEqual(model, prop.ModelName);
            Assert.AreEqual(1f, prop.Origin.X, 1e-4f);
            Assert.AreEqual(2f, prop.Origin.Y, 1e-4f);
            Assert.AreEqual(3f, prop.Origin.Z, 1e-4f);
            Assert.AreEqual(4f, prop.Angles.X, 1e-4f);
            Assert.AreEqual(5f, prop.Angles.Y, 1e-4f);
            Assert.AreEqual(6f, prop.Angles.Z, 1e-4f);
            Assert.AreEqual(2, prop.Skin);
            Assert.AreEqual(version >= 11 ? 1.75f : 1f, prop.Scale, 1e-4f);
            Assert.AreEqual(1, result.PlacedPropCount);
            var placed = result.Scene.Entities.Single(entity => entity.Id == "prop_static_0");
            Assert.AreEqual(version >= 11 ? 1.75f : 1f,
                placed.Meshes.Single().Local.Scale.X, 1e-4f);
        }
    }
}
