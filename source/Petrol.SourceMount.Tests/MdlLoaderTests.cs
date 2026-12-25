using Microsoft.VisualStudio.TestTools.UnitTesting;
using Petrol.SourceMount;

namespace Petrol.SourceMount.Tests;

[TestClass]
public sealed class MdlLoaderTests
{
    private string? _tempDirectory;

    [TestInitialize]
    public void Setup()
    {
        _tempDirectory = Path.Combine(Path.GetTempPath(),
            "petrol-mdl-tests-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(_tempDirectory);
    }

    [TestCleanup]
    public void Cleanup()
    {
        if (_tempDirectory is not null && Directory.Exists(_tempDirectory))
            Directory.Delete(_tempDirectory, recursive: true);
    }

    [TestMethod]
    public void Loads_mdl_vvd_vtx_geometry_skin_families_and_cdmaterials()
    {
        SyntheticModelFixtures.WriteModelFixture(_tempDirectory!, "models/props/crate.mdl");
        using var fs = SourceFileSystem.CreateForGameDirectory(_tempDirectory!);

        var model = MdlLoader.Load(fs, "models/props/crate.mdl");
        Assert.AreEqual("synthetic_prop", model.Name);
        Assert.AreEqual(48, model.Version);
        Assert.AreEqual(SyntheticModelFixtures.DefaultChecksum, model.Checksum);
        Assert.AreEqual(2, model.Textures.Count);
        Assert.AreEqual("prop", model.Textures[0].Name);
        Assert.AreEqual("prop_alt", model.Textures[1].Name);
        CollectionAssert.AreEqual(new[] { "models/props" }, model.CdMaterials.ToArray());
        Assert.AreEqual(2, model.SkinFamilies.Count);
        Assert.AreEqual("materials/models/props/prop", model.MaterialPaths[0]);
        Assert.AreEqual("materials/models/props/prop_alt", model.MaterialPaths[1]);

        var parts = model.BuildParts(skin: 0);
        Assert.AreEqual(1, parts.Count);
        var part = parts[0];
        Assert.AreEqual("materials/models/props/prop", part.MaterialPath);
        Assert.AreEqual(2, part.TriangleCount);
        var geometry = part.Geometry;
        Assert.AreEqual(4, geometry.Positions.Count);
        // Fixup order 2,3,0,1 reorders the raw VVD vertices into target order and
        // inches are converted to centimetres.
        var scale = MdlLoader.SourceUnitsToEngine;
        Assert.AreEqual(0f, geometry.Positions[0].X, 1e-4f);
        Assert.AreEqual(0f, geometry.Positions[0].Y, 1e-4f);
        Assert.AreEqual(10f * scale, geometry.Positions[1].X, 1e-4f);
        Assert.AreEqual(0f, geometry.Positions[1].Y, 1e-4f);
        Assert.AreEqual(10f * scale, geometry.Positions[2].X, 1e-4f);
        Assert.AreEqual(10f * scale, geometry.Positions[2].Y, 1e-4f);
        Assert.AreEqual(0f, geometry.Positions[3].X, 1e-4f);
        Assert.AreEqual(10f * scale, geometry.Positions[3].Y, 1e-4f);
        CollectionAssert.AreEqual(new uint[] { 0, 1, 2, 0, 2, 3 }, geometry.Indices.ToArray());
        Assert.IsTrue(geometry.Normals.All(n => n.Z > 0.99f));
        Assert.AreEqual(0f, geometry.Uvs[0].X, 1e-4f);
        Assert.AreEqual(1f, geometry.Uvs[2].X, 1e-4f);
        Assert.AreEqual(1f, geometry.Uvs[2].Y, 1e-4f);

        // VVD tangents are preserved and handedness from w produces the binormal.
        Assert.AreEqual(4, geometry.Tangents.Count);
        Assert.AreEqual(4, geometry.Binormals.Count);
        Assert.AreEqual(1f, geometry.Tangents[0].X, 1e-4f);
        Assert.AreEqual(1f, geometry.Binormals[0].Y, 1e-4f);
        Assert.AreEqual(-1f, geometry.Binormals[2].Y, 1e-4f);
        Assert.AreEqual(1f, geometry.Binormals[3].Y, 1e-4f);

        Assert.IsTrue(geometry.HasBones);
        Assert.AreEqual(4, geometry.BlendIndices.Count);
        Assert.AreEqual(3u, geometry.BlendIndices[0].X);
        Assert.AreEqual(1u, geometry.BlendIndices[0].Y);
        Assert.AreEqual(0.75f, geometry.BlendWeights[0].X, 1e-4f);
        Assert.AreEqual(0.25f, geometry.BlendWeights[0].Y, 1e-4f);
        Assert.AreEqual(4u, geometry.BlendIndices[2].X);
        Assert.AreEqual(5u, geometry.BlendIndices[2].Y);
        Assert.AreEqual(6u, geometry.BlendIndices[2].Z);
        Assert.AreEqual(0.5f, geometry.BlendWeights[2].X, 1e-4f);

        var altParts = model.BuildParts(skin: 1);
        Assert.AreEqual("materials/models/props/prop_alt", altParts.Single().MaterialPath);

        var builder = MdlLoader.LoadModel(fs, "models/props/crate.mdl");
        var built = builder.Build();
        Assert.AreEqual(ResourceType.Model, built.Type);
        Assert.AreEqual(1, builder.Materials.Count(m => m.TriangleCount != 0));
    }

    [TestMethod]
    public void Supports_mdl_versions_44_through_49_and_rejects_other_versions()
    {
        foreach (var version in new[] { 44, 45, 46, 47, 48, 49 })
        {
            var directory = Path.Combine(_tempDirectory!, version.ToString());
            SyntheticModelFixtures.WriteModelFixture(directory, "models/props/crate.mdl",
                version: version);
            using var fs = SourceFileSystem.CreateForGameDirectory(directory);
            Assert.AreEqual(version, MdlLoader.Load(fs, "models/props/crate").Version);
        }

        var badRoot = Path.Combine(_tempDirectory!, "bad");
        SyntheticModelFixtures.WriteModelFixture(badRoot, "models/props/crate.mdl", version: 50);
        using var badFs = SourceFileSystem.CreateForGameDirectory(badRoot);
        Assert.ThrowsException<NotSupportedException>(() =>
            MdlLoader.Load(badFs, "models/props/crate.mdl"));
    }
}
