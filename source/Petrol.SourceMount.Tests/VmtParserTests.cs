using Microsoft.VisualStudio.TestTools.UnitTesting;
using Petrol.SourceMount;

namespace Petrol.SourceMount.Tests;

[TestClass]
public sealed class VmtParserTests
{
    [TestMethod]
    public void Parses_lightmapped_generic_with_comments_and_flags()
    {
        const string text = """
            // leading comment
            "LightmappedGeneric"
            {
                "$basetexture" "brick/brick001" // inline comment
                $bumpmap "brick/brick001_normal"
                "$detail" "brick/brick_detail"
                "$detailscale" "2.5"
                "$translucent" "1"
                "$nocull" 1
                "$selfillum" "1"
                "ignored_block" { "x" "y" }
            }
            """;
        var material = VmtParser.Parse(text);
        Assert.AreEqual("LightmappedGeneric", material.ShaderName);
        Assert.AreEqual("1", material.Get("$translucent"));
        Assert.AreEqual("1", material.Get("$selfillum"));

        var builder = VmtParser.ToMaterialBuilder(material, "materials/brick/brick001");
        Assert.AreEqual("materials/brick/brick001", builder.Name);
        Assert.AreEqual("source/lightmapped", builder.Shader);
        Assert.AreEqual(0ul, builder.TemplateHash);
        CollectionAssert.Contains(builder.Flags.ToList(), "TRANSLUCENT");
        CollectionAssert.Contains(builder.Flags.ToList(), "NO_CULL");
        CollectionAssert.DoesNotContain(builder.Flags.ToList(), "ALPHA_TEST");
        Assert.AreEqual("materials/brick/brick001",
            builder.Textures.Single(pair => pair.Key == "diffuse_texture").Value);
        Assert.AreEqual("materials/brick/brick001_normal",
            builder.Textures.Single(pair => pair.Key == "bump_normal_texture").Value);
        Assert.AreEqual("materials/brick/brick_detail",
            builder.Textures.Single(pair => pair.Key == "detail_texture").Value);
        Assert.AreEqual("materials/brick/brick001",
            builder.Textures.Single(pair => pair.Key == "self_illumination_texture").Value);
        Assert.AreEqual(0.5f, builder.Parameters.Single(p => p.Name == "alphaRef").Values.X, 1e-5f);
        Assert.AreEqual(2.5f, builder.Parameters.Single(p => p.Name == "detailScale").Values.X, 1e-5f);
        Assert.AreEqual(ResourceType.Material, builder.Build().Type);
    }

    [TestMethod]
    public void Parses_patch_include_replace_and_insert()
    {
        const string baseText = """
            "LightmappedGeneric"
            {
                "$basetexture" "base/base"
                "$surfaceprop" "concrete"
            }
            """;
        const string patchText = """
            "Patch"
            {
                include "base/base.vmt"
                replace
                {
                    "$basetexture" "override/tex"
                }
                insert
                {
                    "$nocull" "1"
                }
            }
            """;
        var material = VmtParser.Parse(patchText, include =>
            include.Contains("base", StringComparison.OrdinalIgnoreCase) ? baseText : null);
        Assert.AreEqual("LightmappedGeneric", material.ShaderName);
        Assert.IsTrue(material.IsPatch);
        Assert.AreEqual("override/tex", material.Get("$basetexture"));
        Assert.AreEqual("concrete", material.Get("$surfaceprop"));
        Assert.IsTrue(VmtParser.IsTruthy(material.Get("$nocull")));

        var builder = VmtParser.ToMaterialBuilder(material, "materials/patched");
        Assert.AreEqual("materials/override/tex",
            builder.Textures.Single(pair => pair.Key == "diffuse_texture").Value);
        Assert.AreEqual(ResourceType.Material, builder.Build().Type);
    }

    [TestMethod]
    public void Loads_patch_include_through_virtual_filesystem()
    {
        var root = Path.Combine(Path.GetTempPath(), "petrol-vmt-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(Path.Combine(root, "materials", "base"));
        Directory.CreateDirectory(Path.Combine(root, "materials", "patched"));
        try
        {
            File.WriteAllText(Path.Combine(root, "materials", "base", "wall.vmt"),
                "\"LightmappedGeneric\" { \"$basetexture\" \"base/wall\" \"$bumpmap\" \"base/wall_n\" }");
            File.WriteAllText(Path.Combine(root, "materials", "patched", "wall.vmt"),
                "\"Patch\" { include \"materials/base/wall.vmt\" replace { \"$basetexture\" \"patched/wall\" } }");

            using var fs = SourceFileSystem.CreateForGameDirectory(root);
            var builder = VmtParser.LoadMaterial(fs, "materials/patched/wall");
            Assert.AreEqual("materials/patched/wall",
                builder.Textures.Single(pair => pair.Key == "diffuse_texture").Value);
            Assert.AreEqual("materials/base/wall_n",
                builder.Textures.Single(pair => pair.Key == "bump_normal_texture").Value);
            Assert.AreEqual(ResourceType.Material, builder.Build().Type);
        }
        finally
        {
            Directory.Delete(root, recursive: true);
        }
    }

    [TestMethod]
    public void Maps_alphatest_and_translucent_to_material_builder()
    {
        var alphaTest = VmtParser.ParseMaterial(
            "\"LightmappedGeneric\" { \"$basetexture\" \"glass/window\" \"$alphatest\" \"1\" \"$alphatestreference\" \"0.4\" }",
            "materials/glass/window");
        Assert.AreEqual(0.4f, alphaTest.AlphaRef, 1e-5f);
        Assert.AreEqual("source/lightmapped", alphaTest.Shader);
        CollectionAssert.Contains(alphaTest.Flags.ToList(), "ALPHA_TEST");
        Assert.AreEqual(0.4f, alphaTest.Parameters.Single(p => p.Name == "alphaRef").Values.X, 1e-5f);
        Assert.AreEqual(ResourceType.Material, alphaTest.Build().Type);

        var translucent = VmtParser.ParseMaterial(
            "\"LightmappedGeneric\" { \"$basetexture\" \"glass/window\" \"$translucent\" \"1\" }",
            "materials/glass/window");
        CollectionAssert.Contains(translucent.Flags.ToList(), "TRANSLUCENT");
        CollectionAssert.DoesNotContain(translucent.Flags.ToList(), "ALPHA_TEST");
        Assert.AreEqual(translucent.Shader, alphaTest.Shader);
        Assert.AreNotEqual(translucent.Flags.Single(), alphaTest.Flags.Single());
    }

    [TestMethod]
    public void Maps_vmt_shader_names_to_source_shader_ids()
    {
        Assert.AreEqual("source/vertexlit",
            VmtParser.ParseMaterial("\"VertexLitGeneric\" { \"$basetexture\" \"props/crate\" }").Shader);
        Assert.AreEqual("source/unlit",
            VmtParser.ParseMaterial("\"UnlitGeneric\" { \"$basetexture\" \"signs/glow\" }").Shader);
        Assert.AreEqual("source/lightmapped",
            VmtParser.ParseMaterial("\"LightmappedGeneric\" { \"$basetexture\" \"brick/wall\" }").Shader);
    }
}
