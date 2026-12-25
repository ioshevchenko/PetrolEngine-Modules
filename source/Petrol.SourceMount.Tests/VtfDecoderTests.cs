using Microsoft.VisualStudio.TestTools.UnitTesting;
using Petrol.SourceMount;

namespace Petrol.SourceMount.Tests;

[TestClass]
public sealed class VtfDecoderTests
{
    [TestMethod]
    public void Decodes_rgba8888_vtf_to_texture_builder()
    {
        var pixels = new byte[]
        {
            255, 0, 0, 255,
            0, 255, 0, 128,
            0, 0, 255, 255,
            255, 255, 255, 0,
        };
        var vtf = SyntheticSourceFixtures.BuildVtf(2, 2, VtfFormat.Rgba8888, 2, pixels);

        var image = VtfDecoder.DecodeImage(vtf);
        Assert.AreEqual(2, image.Width);
        Assert.AreEqual(2, image.Height);
        CollectionAssert.AreEqual(pixels, image.Rgba);

        var builder = VtfDecoder.Decode(vtf);
        Assert.AreEqual("rgba8", builder.Format);
        Assert.AreEqual(16, builder.ByteCount);
        var built = builder.Build();
        Assert.AreEqual(ResourceType.Texture, built.Type);
    }

    [TestMethod]
    public void Decodes_bgra_and_bgr_formats()
    {
        var bgra = SyntheticSourceFixtures.BuildVtf(1, 1, VtfFormat.Bgra8888, 2,
            new byte[] { 30, 20, 10, 40 });
        var decodedBgra = VtfDecoder.DecodeImage(bgra).Rgba;
        CollectionAssert.AreEqual(new byte[] { 10, 20, 30, 40 }, decodedBgra);

        var bgr = SyntheticSourceFixtures.BuildVtf(1, 1, VtfFormat.Bgr888, 2,
            new byte[] { 1, 2, 3 });
        var decodedBgr = VtfDecoder.DecodeImage(bgr).Rgba;
        CollectionAssert.AreEqual(new byte[] { 3, 2, 1, 255 }, decodedBgr);
    }

    [TestMethod]
    public void Decodes_dxt1_block_to_rgba8()
    {
        var vtf = SyntheticSourceFixtures.BuildVtf(4, 4, VtfFormat.Dxt1, 2,
            SyntheticSourceFixtures.BuildDxt1RedGreenBlock());
        var image = VtfDecoder.DecodeImage(vtf);
        Assert.AreEqual(4, image.Width);
        Assert.AreEqual(4, image.Height);

        // Pixel 0 = red, pixel 1 = green, pixel 2 = (2*red+green)/3, pixel 3 = (red+2*green)/3.
        CollectionAssert.AreEqual(new byte[] { 255, 0, 0, 255 }, image.Rgba.AsSpan(0, 4).ToArray());
        CollectionAssert.AreEqual(new byte[] { 0, 255, 0, 255 }, image.Rgba.AsSpan(4, 4).ToArray());
        CollectionAssert.AreEqual(new byte[] { 170, 85, 0, 255 }, image.Rgba.AsSpan(8, 4).ToArray());
        CollectionAssert.AreEqual(new byte[] { 85, 170, 0, 255 }, image.Rgba.AsSpan(12, 4).ToArray());
        Assert.AreEqual(ResourceType.Texture, image.ToTextureBuilder().Build().Type);
    }

    [TestMethod]
    public void Decodes_dxt5_block_alpha_and_color()
    {
        var vtf = SyntheticSourceFixtures.BuildVtf(4, 4, VtfFormat.Dxt5, 2,
            SyntheticSourceFixtures.BuildDxt5Block());
        var image = VtfDecoder.DecodeImage(vtf);

        CollectionAssert.AreEqual(new byte[] { 255, 255, 255, 255 }, image.Rgba.AsSpan(0, 4).ToArray());
        CollectionAssert.AreEqual(new byte[] { 255, 255, 255, 0 }, image.Rgba.AsSpan(4, 4).ToArray());
        CollectionAssert.AreEqual(new byte[] { 255, 255, 255, 218 }, image.Rgba.AsSpan(8, 4).ToArray());
        CollectionAssert.AreEqual(new byte[] { 255, 255, 255, 182 }, image.Rgba.AsSpan(12, 4).ToArray());
        Assert.AreEqual(ResourceType.Texture, VtfDecoder.Decode(vtf).Build().Type);
    }

    [TestMethod]
    public void Decodes_vtf_73_with_resource_directory()
    {
        var pixels = new byte[] { 1, 2, 3, 4 };
        var vtf = SyntheticSourceFixtures.BuildVtf(1, 1, VtfFormat.Rgba8888, 3, pixels);
        var image = VtfDecoder.DecodeImage(vtf);
        CollectionAssert.AreEqual(pixels, image.Rgba);
        Assert.AreEqual(3, image.MinorVersion);
    }

    [TestMethod]
    public void Rejects_non_vtf_and_truncated_data()
    {
        Assert.ThrowsException<InvalidDataException>(() =>
            VtfDecoder.DecodeImage(new byte[128]));
        var truncated = SyntheticSourceFixtures.BuildVtf(4, 4, VtfFormat.Dxt1, 2,
            new byte[4]);
        Assert.ThrowsException<InvalidDataException>(() => VtfDecoder.DecodeImage(truncated));
    }
}
