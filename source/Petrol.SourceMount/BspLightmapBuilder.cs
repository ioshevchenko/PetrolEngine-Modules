namespace Petrol.SourceMount;

public readonly record struct BspLightmapBlock(
    int FaceIndex,
    int MinX,
    int MinY,
    int Width,
    int Height,
    int LightOfs);

public readonly record struct BspLightmapRect(int X, int Y, int Width, int Height);

public sealed class BspLightmapAtlas
{
    public int Width { get; init; }
    public int Height { get; init; }
    public required byte[] Pixels { get; init; }
    public required IReadOnlyDictionary<int, BspLightmapRect> FaceRects { get; init; }
    public int PackedFaceCount => FaceRects.Count;

    public TextureBuilder CreateTextureBuilder() => new TextureBuilder()
        .SetSize(Width, Height)
        .SetFormat("rgba8")
        .SetPixels(Pixels);
}

// Decodes Source ColorRGBExp32 luxels into a shelf-packed RGBA8 atlas.
public static class BspLightmapBuilder
{
    private const int BytesPerLuxel = 4;

    public static BspLightmapAtlas? Build(ReadOnlySpan<byte> lighting,
        IReadOnlyList<BspLightmapBlock> blocks)
    {
        ArgumentNullException.ThrowIfNull(blocks);
        if (lighting.IsEmpty || blocks.Count == 0) return null;

        var valid = new List<BspLightmapBlock>(blocks.Count);
        long totalArea = 0;
        var maxWidth = 0;
        foreach (var block in blocks)
        {
            if (block.Width <= 0 || block.Height <= 0 || block.LightOfs < 0) continue;
            if (block.Width > TextureBuilder.MaxDimension || block.Height > TextureBuilder.MaxDimension)
                continue;
            var bytes = (long)block.Width * block.Height * BytesPerLuxel;
            if (block.LightOfs > lighting.Length || bytes > lighting.Length - block.LightOfs)
                continue;
            valid.Add(block);
            totalArea += (long)block.Width * block.Height;
            maxWidth = Math.Max(maxWidth, block.Width);
        }
        if (valid.Count == 0) return null;

        valid.Sort(static (a, b) =>
        {
            var byHeight = b.Height.CompareTo(a.Height);
            if (byHeight != 0) return byHeight;
            var byWidth = b.Width.CompareTo(a.Width);
            if (byWidth != 0) return byWidth;
            return a.FaceIndex.CompareTo(b.FaceIndex);
        });

        var areaSide = (int)Math.Ceiling(Math.Sqrt(totalArea));
        var width = NextPowerOfTwo(Math.Max(1, Math.Max(maxWidth, areaSide)));
        while (true)
        {
            if (width > TextureBuilder.MaxDimension) return null;
            var placements = TryShelfPack(valid, width, out var usedHeight);
            if (placements is not null && usedHeight > 0)
            {
                var height = NextPowerOfTwo(usedHeight);
                if (height <= TextureBuilder.MaxDimension && (usedHeight <= width || width >= TextureBuilder.MaxDimension))
                    return Render(lighting, valid, placements, width, height);
            }
            if (width >= TextureBuilder.MaxDimension) return null;
            width = Math.Min(TextureBuilder.MaxDimension, width * 2);
        }
    }

    private sealed class Placement
    {
        public required BspLightmapBlock Block;
        public int X;
        public int Y;
    }

    private static List<Placement>? TryShelfPack(List<BspLightmapBlock> blocks, int width,
        out int usedHeight)
    {
        var placements = new List<Placement>(blocks.Count);
        var x = 0;
        var y = 0;
        var rowHeight = 0;
        foreach (var block in blocks)
        {
            if (block.Width > width) { usedHeight = 0; return null; }
            if (x + block.Width > width)
            {
                x = 0;
                y += rowHeight;
                rowHeight = 0;
            }
            placements.Add(new Placement { Block = block, X = x, Y = y });
            x += block.Width;
            rowHeight = Math.Max(rowHeight, block.Height);
        }
        usedHeight = y + rowHeight;
        return placements;
    }

    private static BspLightmapAtlas Render(ReadOnlySpan<byte> lighting,
        List<BspLightmapBlock> blocks, List<Placement> placements, int width, int height)
    {
        var pixels = new byte[checked(width * height * 4)];
        var rects = new Dictionary<int, BspLightmapRect>(blocks.Count);
        foreach (var placement in placements)
        {
            var block = placement.Block;
            rects[block.FaceIndex] = new BspLightmapRect(placement.X, placement.Y,
                block.Width, block.Height);
            for (var y = 0; y < block.Height; y++)
            {
                for (var x = 0; x < block.Width; x++)
                {
                    var source = block.LightOfs + (y * block.Width + x) * BytesPerLuxel;
                    var r = lighting[source];
                    var g = lighting[source + 1];
                    var b = lighting[source + 2];
                    var exponent = unchecked((sbyte)lighting[source + 3]);
                    var (dr, dg, db) = DecodeLuxel(r, g, b, exponent);
                    var destination = ((placement.Y + y) * width + placement.X + x) * 4;
                    pixels[destination] = dr;
                    pixels[destination + 1] = dg;
                    pixels[destination + 2] = db;
                    pixels[destination + 3] = 255;
                }
            }
        }
        return new BspLightmapAtlas
        {
            Width = width,
            Height = height,
            Pixels = pixels,
            FaceRects = rects,
        };
    }

    // ColorRGBExp32 stores an 8-bit mantissa and signed power-of-two exponent. The linear
    // value is tone-mapped and gamma encoded into RGBA8.
    public static (byte R, byte G, byte B) DecodeLuxel(byte r, byte g, byte b, sbyte exponent)
    {
        var scale = MathF.ScaleB(1f, exponent);
        return (EncodeChannel(r, scale), EncodeChannel(g, scale), EncodeChannel(b, scale));
    }

    private static byte EncodeChannel(byte value, float scale)
    {
        if (value == 0) return 0;
        var linear = value * scale / 255f;
        if (!float.IsFinite(linear) || linear <= 0f) return 0;
        var tonemapped = 1f - MathF.Exp(-linear);
        var gamma = MathF.Pow(tonemapped, 1f / 2.2f);
        return (byte)Math.Clamp((int)MathF.Round(gamma * 255f), 0, 255);
    }

    private static int NextPowerOfTwo(int value)
    {
        if (value <= 1) return 1;
        var result = 1;
        while (result < value && result < int.MaxValue / 2) result <<= 1;
        return result;
    }
}
