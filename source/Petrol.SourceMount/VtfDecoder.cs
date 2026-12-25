using System.Buffers.Binary;

namespace Petrol.SourceMount;

public enum VtfFormat : uint
{
    Rgba8888 = 0,
    Abgr8888 = 1,
    Rgb888 = 2,
    Bgr888 = 3,
    Rgb565 = 4,
    I8 = 5,
    Ia88 = 6,
    P8 = 7,
    A8 = 8,
    Rgb888Bluescreen = 9,
    Bgr888Bluescreen = 10,
    Argb8888 = 11,
    Bgra8888 = 12,
    Dxt1 = 13,
    Dxt3 = 14,
    Dxt5 = 15,
    Bgrx8888 = 16,
    Bgr565 = 17,
    Bgrx5551 = 18,
    Bgra4444 = 19,
    Dxt1OneBitAlpha = 20,
    Bgra5551 = 21,
    Uv88 = 22,
    Uvwq8888 = 23,
    Rgba16161616F = 24,
    Rgba16161616 = 25,
    Uvlx8888 = 26,
}

public sealed class VtfImage
{
    public int Width { get; init; }
    public int Height { get; init; }
    public int MajorVersion { get; init; }
    public int MinorVersion { get; init; }
    public VtfFormat Format { get; init; }
    public int MipmapCount { get; init; }
    public required byte[] Rgba { get; init; }
}

public static class VtfDecoder
{
    private const int MaxDimension = 16384;

    // Parses a VTF header and decodes the largest mip level into an rgba8 TextureBuilder.
    public static TextureBuilder Decode(byte[] data) => DecodeImage(data).ToTextureBuilder();

    public static TextureBuilder Decode(ReadOnlySpan<byte> data) => Decode(data.ToArray());

    public static VtfImage DecodeImage(byte[] data)
    {
        if (data.Length < 64)
            throw new InvalidDataException("VTF data is too short.");

        if (data[0] != (byte)'V' || data[1] != (byte)'T' || data[2] != (byte)'F' || data[3] != 0)
            throw new InvalidDataException("Not a VTF file (bad signature).");

        var major = (int)BinaryPrimitives.ReadUInt32LittleEndian(data.AsSpan(4));
        var minor = (int)BinaryPrimitives.ReadUInt32LittleEndian(data.AsSpan(8));
        if (major != 7 || minor > 5)
            throw new NotSupportedException($"Unsupported VTF version {major}.{minor}.");

        var headerSize = BinaryPrimitives.ReadUInt32LittleEndian(data.AsSpan(12));
        var width = BinaryPrimitives.ReadUInt16LittleEndian(data.AsSpan(16));
        var height = BinaryPrimitives.ReadUInt16LittleEndian(data.AsSpan(18));
        if (width == 0 || height == 0 || width > MaxDimension || height > MaxDimension)
            throw new InvalidDataException($"Invalid VTF dimensions {width}x{height}.");

        var numFrames = Math.Max((int)BinaryPrimitives.ReadUInt16LittleEndian(data.AsSpan(24)), 1);
        var highResFormatRaw = BinaryPrimitives.ReadUInt32LittleEndian(data.AsSpan(52));
        var format = (VtfFormat)highResFormatRaw;
        var mipmapCount = Math.Max((int)data[56], 1);
        var lowResFormatRaw = BinaryPrimitives.ReadInt32LittleEndian(data.AsSpan(57));
        var lowResWidth = data[61];
        var lowResHeight = data[62];

        uint imageOffsetFromResources = 0;
        var hasImageOffsetResource = false;
        if (minor >= 3 && data.Length >= 72)
        {
            var numResources = BinaryPrimitives.ReadUInt32LittleEndian(data.AsSpan(68));
            if (numResources > 64)
                throw new InvalidDataException("VTF resource count is unreasonable.");
            var resourcesOffset = 80;
            if (resourcesOffset + (long)numResources * 8 > data.Length)
                throw new InvalidDataException("VTF resource directory is truncated.");
            for (var i = 0; i < (int)numResources; i++)
            {
                var entryOffset = resourcesOffset + i * 8;
                var type = BinaryPrimitives.ReadUInt32LittleEndian(data.AsSpan(entryOffset)) & 0x00FFFFFF;
                var offset = BinaryPrimitives.ReadUInt32LittleEndian(data.AsSpan(entryOffset + 4));
                if (type == 0x30) // eRsrcImage (legacy stock image data)
                {
                    imageOffsetFromResources = offset;
                    hasImageOffsetResource = true;
                }
            }
        }

        long lowResSize = 0;
        if (lowResFormatRaw >= 0 && lowResWidth > 0 && lowResHeight > 0)
        {
            var lowResFormat = (VtfFormat)lowResFormatRaw;
            lowResSize = DataSize(lowResFormat, lowResWidth, lowResHeight);
        }

        long imageDataOffset;
        if (hasImageOffsetResource && imageOffsetFromResources < (uint)data.Length)
        {
            imageDataOffset = imageOffsetFromResources;
        }
        else
        {
            var baseHeader = headerSize >= 64 && headerSize <= data.Length ? headerSize : 80u;
            imageDataOffset = (long)baseHeader + lowResSize;
        }

        if (mipmapCount > 32) mipmapCount = 32;

        // VTF stores mip levels from smallest (1x1) to largest. The largest mip for frame 0
        // is therefore after all smaller mip levels (for every frame).
        long topMipOffset = imageDataOffset;
        for (var level = 1; level < mipmapCount; level++)
        {
            var levelWidth = Math.Max(1, width >> level);
            var levelHeight = Math.Max(1, height >> level);
            topMipOffset += DataSize(format, levelWidth, levelHeight) * numFrames;
        }

        var topMipSize = DataSize(format, width, height);
        if (topMipOffset < 0 || topMipSize <= 0 ||
            topMipOffset + topMipSize > data.Length)
        {
            throw new InvalidDataException(
                $"VTF image data is out of bounds (format={(uint)format}, {width}x{height}, " +
                $"mips={mipmapCount}, offset={topMipOffset}, size={topMipSize}).");
        }

        var payload = data.AsSpan((int)topMipOffset, (int)topMipSize);
        var rgba = DecodeTopMip(payload, format, width, height);
        return new VtfImage
        {
            Width = width,
            Height = height,
            MajorVersion = major,
            MinorVersion = minor,
            Format = format,
            MipmapCount = mipmapCount,
            Rgba = rgba,
        };
    }

    public static TextureBuilder ToTextureBuilder(this VtfImage image)
    {
        ArgumentNullException.ThrowIfNull(image);
        return new TextureBuilder()
            .SetSize(image.Width, image.Height)
            .SetFormat("rgba8")
            .SetPixels(image.Rgba);
    }

    public static long DataSize(VtfFormat format, int width, int height)
    {
        var blocks = Math.Max(1, (width + 3) / 4) * Math.Max(1, (height + 3) / 4);
        return format switch
        {
            VtfFormat.Dxt1 or VtfFormat.Dxt1OneBitAlpha => (long)blocks * 8,
            VtfFormat.Dxt3 or VtfFormat.Dxt5 => (long)blocks * 16,
            _ => (long)width * height * BytesPerPixel(format),
        };
    }

    private static int BytesPerPixel(VtfFormat format) => format switch
    {
        VtfFormat.Rgba8888 or VtfFormat.Abgr8888 or VtfFormat.Argb8888 or VtfFormat.Bgra8888 or
            VtfFormat.Bgrx8888 or VtfFormat.Uvwq8888 or VtfFormat.Uvlx8888 => 4,
        VtfFormat.Rgb888 or VtfFormat.Bgr888 or VtfFormat.Rgb888Bluescreen or
            VtfFormat.Bgr888Bluescreen => 3,
        VtfFormat.Rgb565 or VtfFormat.Bgr565 or VtfFormat.Bgrx5551 or VtfFormat.Bgra4444 or
            VtfFormat.Bgra5551 or VtfFormat.Ia88 or VtfFormat.Uv88 => 2,
        VtfFormat.I8 or VtfFormat.P8 or VtfFormat.A8 => 1,
        VtfFormat.Rgba16161616F or VtfFormat.Rgba16161616 => 8,
        _ => throw new NotSupportedException($"Unsupported VTF image format {format} ({(uint)format})."),
    };

    private static byte[] DecodeTopMip(ReadOnlySpan<byte> payload, VtfFormat format, int width, int height)
    {
        var rgba = new byte[checked(width * height * 4)];
        switch (format)
        {
            case VtfFormat.Rgba8888:
                DecodeRaw(payload, width, height, 0, 1, 2, 3, rgba);
                break;
            case VtfFormat.Abgr8888:
                DecodeRaw(payload, width, height, 3, 2, 1, 0, rgba);
                break;
            case VtfFormat.Argb8888:
                DecodeRaw(payload, width, height, 1, 2, 3, 0, rgba);
                break;
            case VtfFormat.Rgb888:
                DecodeRgb24(payload, width, height, 0, 1, 2, rgba);
                break;
            case VtfFormat.Bgr888:
                DecodeRgb24(payload, width, height, 2, 1, 0, rgba);
                break;
            case VtfFormat.Bgra8888:
                DecodeRaw(payload, width, height, 2, 1, 0, 3, rgba);
                break;
            case VtfFormat.Bgrx8888:
                DecodeRaw(payload, width, height, 2, 1, 0, -1, rgba);
                break;
            case VtfFormat.Dxt1:
            case VtfFormat.Dxt1OneBitAlpha:
                DecodeDxt1(payload, width, height, rgba, forceOpaqueFourColor: false);
                break;
            case VtfFormat.Dxt3:
                DecodeDxt3(payload, width, height, rgba);
                break;
            case VtfFormat.Dxt5:
                DecodeDxt5(payload, width, height, rgba);
                break;
            default:
                throw new NotSupportedException(
                    $"Unsupported VTF image format {format} ({(uint)format}).");
        }
        return rgba;
    }

    private static void DecodeRaw(ReadOnlySpan<byte> src, int width, int height,
        int rIndex, int gIndex, int bIndex, int aIndex, Span<byte> dst)
    {
        var pixels = width * height;
        if (src.Length < pixels * 4)
            throw new InvalidDataException("VTF raw payload is truncated.");
        for (var i = 0; i < pixels; i++)
        {
            var s = src.Slice(i * 4, 4);
            var d = dst.Slice(i * 4, 4);
            d[0] = s[rIndex];
            d[1] = s[gIndex];
            d[2] = s[bIndex];
            d[3] = aIndex < 0 ? (byte)255 : s[aIndex];
        }
    }

    private static void DecodeRgb24(ReadOnlySpan<byte> src, int width, int height,
        int rIndex, int gIndex, int bIndex, Span<byte> dst)
    {
        var pixels = width * height;
        if (src.Length < pixels * 3)
            throw new InvalidDataException("VTF RGB888 payload is truncated.");
        for (var i = 0; i < pixels; i++)
        {
            var s = src.Slice(i * 3, 3);
            var d = dst.Slice(i * 4, 4);
            d[0] = s[rIndex];
            d[1] = s[gIndex];
            d[2] = s[bIndex];
            d[3] = 255;
        }
    }

    private static void DecodeDxt1(ReadOnlySpan<byte> src, int width, int height,
        Span<byte> dst, bool forceOpaqueFourColor)
    {
        var blocksX = Math.Max(1, (width + 3) / 4);
        var blocksY = Math.Max(1, (height + 3) / 4);
        if (src.Length < blocksX * blocksY * 8)
            throw new InvalidDataException("VTF DXT1 payload is truncated.");
        Span<byte> block = stackalloc byte[64];
        var offset = 0;
        for (var by = 0; by < blocksY; by++)
        {
            for (var bx = 0; bx < blocksX; bx++)
            {
                DecodeColorBlock(src.Slice(offset, 8), block, forceOpaqueFourColor);
                offset += 8;
                WriteBlock(block, dst, width, height, bx * 4, by * 4);
            }
        }
    }

    private static void DecodeDxt3(ReadOnlySpan<byte> src, int width, int height, Span<byte> dst)
    {
        var blocksX = Math.Max(1, (width + 3) / 4);
        var blocksY = Math.Max(1, (height + 3) / 4);
        if (src.Length < blocksX * blocksY * 16)
            throw new InvalidDataException("VTF DXT3 payload is truncated.");
        Span<byte> block = stackalloc byte[64];
        var offset = 0;
        for (var by = 0; by < blocksY; by++)
        {
            for (var bx = 0; bx < blocksX; bx++)
            {
                var alpha = src.Slice(offset, 8);
                DecodeColorBlock(src.Slice(offset + 8, 8), block, forceOpaqueFourColor: true);
                for (var i = 0; i < 16; i++)
                {
                    var nibble = (i & 1) == 0 ? (alpha[i >> 1] & 0x0F) : (alpha[i >> 1] >> 4);
                    block[i * 4 + 3] = (byte)(nibble * 17);
                }
                offset += 16;
                WriteBlock(block, dst, width, height, bx * 4, by * 4);
            }
        }
    }

    private static void DecodeDxt5(ReadOnlySpan<byte> src, int width, int height, Span<byte> dst)
    {
        var blocksX = Math.Max(1, (width + 3) / 4);
        var blocksY = Math.Max(1, (height + 3) / 4);
        if (src.Length < blocksX * blocksY * 16)
            throw new InvalidDataException("VTF DXT5 payload is truncated.");
        Span<byte> block = stackalloc byte[64];
        Span<byte> alphas = stackalloc byte[8];
        var offset = 0;
        for (var by = 0; by < blocksY; by++)
        {
            for (var bx = 0; bx < blocksX; bx++)
            {
                var a0 = src[offset];
                var a1 = src[offset + 1];
                if (a0 > a1)
                {
                    alphas[0] = a0;
                    alphas[1] = a1;
                    alphas[2] = (byte)((6 * a0 + 1 * a1) / 7);
                    alphas[3] = (byte)((5 * a0 + 2 * a1) / 7);
                    alphas[4] = (byte)((4 * a0 + 3 * a1) / 7);
                    alphas[5] = (byte)((3 * a0 + 4 * a1) / 7);
                    alphas[6] = (byte)((2 * a0 + 5 * a1) / 7);
                    alphas[7] = (byte)((1 * a0 + 6 * a1) / 7);
                }
                else
                {
                    alphas[0] = a0;
                    alphas[1] = a1;
                    alphas[2] = (byte)((4 * a0 + 1 * a1) / 5);
                    alphas[3] = (byte)((3 * a0 + 2 * a1) / 5);
                    alphas[4] = (byte)((2 * a0 + 3 * a1) / 5);
                    alphas[5] = (byte)((1 * a0 + 4 * a1) / 5);
                    alphas[6] = 0;
                    alphas[7] = 255;
                }

                ulong alphaBits = 0;
                for (var i = 0; i < 6; i++)
                    alphaBits |= (ulong)src[offset + 2 + i] << (8 * i);

                DecodeColorBlock(src.Slice(offset + 8, 8), block, forceOpaqueFourColor: true);
                for (var i = 0; i < 16; i++)
                {
                    var selector = (int)((alphaBits >> (3 * i)) & 0x7);
                    block[i * 4 + 3] = alphas[selector];
                }
                offset += 16;
                WriteBlock(block, dst, width, height, bx * 4, by * 4);
            }
        }
    }

    private static void DecodeColorBlock(ReadOnlySpan<byte> colorBlock, Span<byte> block,
        bool forceOpaqueFourColor)
    {
        var c0 = BinaryPrimitives.ReadUInt16LittleEndian(colorBlock);
        var c1 = BinaryPrimitives.ReadUInt16LittleEndian(colorBlock[2..]);
        var indices = BinaryPrimitives.ReadUInt32LittleEndian(colorBlock[4..]);
        Span<byte> palette = stackalloc byte[16]; // 4 colors * RGBA

        Expand565(c0, palette[0..4], 255);
        Expand565(c1, palette[4..8], 255);

        var fourColor = forceOpaqueFourColor || c0 > c1;
        if (fourColor)
        {
            for (var ch = 0; ch < 3; ch++)
            {
                palette[8 + ch] = (byte)((2 * palette[ch] + palette[4 + ch]) / 3);
                palette[12 + ch] = (byte)((palette[ch] + 2 * palette[4 + ch]) / 3);
            }
            palette[11] = 255;
            palette[15] = 255;
        }
        else
        {
            for (var ch = 0; ch < 3; ch++)
            {
                palette[8 + ch] = (byte)((palette[ch] + palette[4 + ch]) / 2);
                palette[12 + ch] = 0;
            }
            palette[11] = 255;
            palette[15] = 0;
        }

        for (var i = 0; i < 16; i++)
        {
            var selector = (int)((indices >> (2 * i)) & 0x3);
            palette.Slice(selector * 4, 4).CopyTo(block.Slice(i * 4, 4));
        }
    }

    private static void Expand565(ushort color, Span<byte> rgba, byte alpha)
    {
        var r = (color >> 11) & 0x1F;
        var g = (color >> 5) & 0x3F;
        var b = color & 0x1F;
        rgba[0] = (byte)((r << 3) | (r >> 2));
        rgba[1] = (byte)((g << 2) | (g >> 4));
        rgba[2] = (byte)((b << 3) | (b >> 2));
        rgba[3] = alpha;
    }

    private static void WriteBlock(ReadOnlySpan<byte> block, Span<byte> dst,
        int width, int height, int originX, int originY)
    {
        for (var y = 0; y < 4; y++)
        {
            var py = originY + y;
            if (py >= height) break;
            for (var x = 0; x < 4; x++)
            {
                var px = originX + x;
                if (px >= width) break;
                block.Slice((y * 4 + x) * 4, 4)
                    .CopyTo(dst.Slice((py * width + px) * 4, 4));
            }
        }
    }
}
