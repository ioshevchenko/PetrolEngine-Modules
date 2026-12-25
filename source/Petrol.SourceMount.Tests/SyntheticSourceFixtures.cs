using System.Buffers.Binary;
using System.IO.Compression;
using System.Text;
using Petrol.SourceMount;

namespace Petrol.SourceMount.Tests;

internal static class SyntheticSourceFixtures
{
    public sealed record VpkFileSpec(string Path, byte[] Preload, ushort ArchiveIndex, byte[] Chunk);

    // Writes a VPK v2 *_dir.vpk plus numeric archive chunks (for ArchiveIndex != 0x7FFF).
    // Returns the path to the written directory VPK.
    public static string WriteVpkV2(string directory, string prefix, IReadOnlyList<VpkFileSpec> files)
    {
        Directory.CreateDirectory(directory);
        var dirPath = Path.Combine(directory, prefix + "_dir.vpk");
        var archiveBuffers = new Dictionary<ushort, MemoryStream>();
        var dirData = new MemoryStream();
        var offsets = new Dictionary<string, (uint ArchiveIndex, uint Offset)>();

        foreach (var file in files)
        {
            if (file.ArchiveIndex == 0x7FFF)
            {
                var offset = (uint)dirData.Position;
                dirData.Write(file.Chunk);
                offsets[file.Path] = (file.ArchiveIndex, offset);
            }
            else
            {
                if (!archiveBuffers.TryGetValue(file.ArchiveIndex, out var buffer))
                {
                    buffer = new MemoryStream();
                    archiveBuffers[file.ArchiveIndex] = buffer;
                }
                var offset = (uint)buffer.Position;
                buffer.Write(file.Chunk);
                offsets[file.Path] = (file.ArchiveIndex, offset);
            }
        }

        var groups = files
            .Select(file =>
            {
                var normalized = file.Path.Replace('\\', '/').TrimStart('/').ToLowerInvariant();
                var slash = normalized.LastIndexOf('/');
                var fileName = slash >= 0 ? normalized[(slash + 1)..] : normalized;
                var directoryPath = slash > 0 ? normalized[..slash] : " ";
                var dot = fileName.LastIndexOf('.');
                var extension = dot >= 0 ? fileName[(dot + 1)..] : string.Empty;
                var baseName = dot >= 0 ? fileName[..dot] : fileName;
                return (file, directoryPath, extension, baseName);
            })
            .GroupBy(item => item.extension)
            .OrderBy(group => group.Key, StringComparer.Ordinal)
            .ToArray();

        var tree = new MemoryStream();
        void WriteCString(string value)
        {
            var bytes = Encoding.UTF8.GetBytes(value);
            tree.Write(bytes);
            tree.WriteByte(0);
        }

        foreach (var extensionGroup in groups)
        {
            WriteCString(extensionGroup.Key);
            var pathGroups = extensionGroup
                .GroupBy(item => item.directoryPath)
                .OrderBy(group => group.Key, StringComparer.Ordinal);
            foreach (var pathGroup in pathGroups)
            {
                WriteCString(pathGroup.Key);
                foreach (var item in pathGroup.OrderBy(item => item.baseName, StringComparer.Ordinal))
                {
                    WriteCString(item.baseName);
                    var (archiveIndex, offset) = offsets[item.file.Path];
                    Span<byte> metadata = new byte[18];
                    BinaryPrimitives.WriteUInt32LittleEndian(metadata[..4], 0);
                    BinaryPrimitives.WriteUInt16LittleEndian(metadata.Slice(4, 2),
                        (ushort)item.file.Preload.Length);
                    BinaryPrimitives.WriteUInt16LittleEndian(metadata.Slice(6, 2), (ushort)archiveIndex);
                    BinaryPrimitives.WriteUInt32LittleEndian(metadata.Slice(8, 4), offset);
                    BinaryPrimitives.WriteUInt32LittleEndian(metadata.Slice(12, 4),
                        (uint)item.file.Chunk.Length);
                    BinaryPrimitives.WriteUInt16LittleEndian(metadata.Slice(16, 2), 0xFFFF);
                    tree.Write(metadata);
                    tree.Write(item.file.Preload);
                }
                WriteCString(string.Empty); // end of files in directory
            }
            WriteCString(string.Empty); // end of directories for extension
        }
        WriteCString(string.Empty); // end of tree (empty extension)

        var treeBytes = tree.ToArray();
        using (var output = new FileStream(dirPath, FileMode.Create, FileAccess.Write))
        {
            Span<byte> header = stackalloc byte[28];
            BinaryPrimitives.WriteUInt32LittleEndian(header[..4], VpkArchive.Signature);
            BinaryPrimitives.WriteUInt32LittleEndian(header.Slice(4, 4), 2);
            BinaryPrimitives.WriteUInt32LittleEndian(header.Slice(8, 4), (uint)treeBytes.Length);
            BinaryPrimitives.WriteUInt32LittleEndian(header.Slice(12, 4), (uint)dirData.Length);
            BinaryPrimitives.WriteUInt32LittleEndian(header.Slice(16, 4), 0);
            BinaryPrimitives.WriteUInt32LittleEndian(header.Slice(20, 4), 0);
            BinaryPrimitives.WriteUInt32LittleEndian(header.Slice(24, 4), 0);
            output.Write(header);
            output.Write(treeBytes);
            dirData.Position = 0;
            dirData.CopyTo(output);
        }

        foreach (var (index, buffer) in archiveBuffers)
        {
            var chunkPath = Path.Combine(directory, $"{prefix}_{index:000}.vpk");
            File.WriteAllBytes(chunkPath, buffer.ToArray());
        }
        return dirPath;
    }

    public static byte[] BuildVtf(int width, int height, VtfFormat format, int minor,
        byte[] mipData, int mipCount = 1, int frames = 1, byte[]? lowRes = null,
        VtfFormat lowResFormat = VtfFormat.Dxt1, int lowResWidth = 0, int lowResHeight = 0)
    {
        var hasLowRes = lowRes is not null && lowResWidth > 0 && lowResHeight > 0;
        var isResourceVersion = minor >= 3;
        var headerSize = isResourceVersion ? 80 + (isResourceVersion ? 8 : 0) : 80;
        var header = new byte[headerSize];
        Encoding.ASCII.GetBytes("VTF\0").CopyTo(header, 0);
        BinaryPrimitives.WriteUInt32LittleEndian(header.AsSpan(4), 7);
        BinaryPrimitives.WriteUInt32LittleEndian(header.AsSpan(8), (uint)minor);
        BinaryPrimitives.WriteUInt32LittleEndian(header.AsSpan(12), (uint)headerSize);
        BinaryPrimitives.WriteUInt16LittleEndian(header.AsSpan(16), (ushort)width);
        BinaryPrimitives.WriteUInt16LittleEndian(header.AsSpan(18), (ushort)height);
        BinaryPrimitives.WriteUInt32LittleEndian(header.AsSpan(20), 0);
        BinaryPrimitives.WriteUInt16LittleEndian(header.AsSpan(24), (ushort)frames);
        BinaryPrimitives.WriteUInt16LittleEndian(header.AsSpan(26), 0);
        BinaryPrimitives.WriteSingleLittleEndian(header.AsSpan(48), 1f);
        BinaryPrimitives.WriteUInt32LittleEndian(header.AsSpan(52), (uint)format);
        header[56] = (byte)mipCount;
        BinaryPrimitives.WriteInt32LittleEndian(header.AsSpan(57),
            hasLowRes ? (int)lowResFormat : -1);
        header[61] = (byte)lowResWidth;
        header[62] = (byte)lowResHeight;
        BinaryPrimitives.WriteUInt16LittleEndian(header.AsSpan(63), 1);

        if (isResourceVersion)
        {
            BinaryPrimitives.WriteUInt32LittleEndian(header.AsSpan(68), 1);
            var resourceOffset = 80;
            // Image resource entry at offset 80: type 0x30 (eRsrcImage), absolute data offset.
            BinaryPrimitives.WriteUInt32LittleEndian(header.AsSpan(resourceOffset), 0x30);
            BinaryPrimitives.WriteUInt32LittleEndian(header.AsSpan(resourceOffset + 4), (uint)headerSize);
        }

        using var stream = new MemoryStream();
        stream.Write(header);
        if (hasLowRes) stream.Write(lowRes!);
        // Mip data supplied in VTF disk order (smallest mip first).
        stream.Write(mipData);
        return stream.ToArray();
    }

    public static byte[] BuildDxt1RedGreenBlock()
    {
        var block = new byte[8];
        BinaryPrimitives.WriteUInt16LittleEndian(block.AsSpan(0), 0xF800); // red
        BinaryPrimitives.WriteUInt16LittleEndian(block.AsSpan(2), 0x07E0); // green
        // Selectors: pixel0=0, pixel1=1, pixel2=2, pixel3=3, rest=0.
        BinaryPrimitives.WriteUInt32LittleEndian(block.AsSpan(4), 0 | (1u << 2) | (2u << 4) | (3u << 6));
        return block;
    }

    public static byte[] BuildDxt5Block()
    {
        var block = new byte[16];
        block[0] = 255; // alpha0
        block[1] = 0;   // alpha1
        ulong alphaBits = 0; // pixel0 selector 0
        alphaBits |= 1ul << 3;  // pixel1 selector 1
        alphaBits |= 2ul << 6;  // pixel2 selector 2
        alphaBits |= 3ul << 9;  // pixel3 selector 3
        for (var i = 0; i < 6; i++)
            block[2 + i] = (byte)(alphaBits >> (8 * i));
        // 4-color color block: white (c0) and black (c1), all selectors 0 => white.
        BinaryPrimitives.WriteUInt16LittleEndian(block.AsSpan(8), 0xFFFF);
        BinaryPrimitives.WriteUInt16LittleEndian(block.AsSpan(10), 0x0000);
        BinaryPrimitives.WriteUInt32LittleEndian(block.AsSpan(12), 0);
        return block;
    }

    public sealed record StaticPropSpec(string ModelName, float OriginX, float OriginY,
        float OriginZ, float Pitch, float Yaw, float Roll, int Skin, float Scale = 1f);

    public static byte[] BuildSprpLump(int version, IReadOnlyList<StaticPropSpec> props)
    {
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
            _ => throw new ArgumentOutOfRangeException(nameof(version)),
        };
        var names = props.Select(prop => prop.ModelName)
            .Distinct(StringComparer.OrdinalIgnoreCase).ToList();
        var output = new byte[4 + names.Count * 128 + 4 + 4 + props.Count * recordSize];
        var p = 0;
        BinaryPrimitives.WriteInt32LittleEndian(output.AsSpan(p, 4), names.Count);
        p += 4;
        foreach (var name in names)
        {
            var bytes = Encoding.ASCII.GetBytes(name);
            Array.Copy(bytes, 0, output, p, Math.Min(bytes.Length, 127));
            p += 128;
        }
        BinaryPrimitives.WriteInt32LittleEndian(output.AsSpan(p, 4), 0); // leaves
        p += 4;
        BinaryPrimitives.WriteInt32LittleEndian(output.AsSpan(p, 4), props.Count);
        p += 4;
        foreach (var prop in props)
        {
            var record = output.AsSpan(p, recordSize);
            p += recordSize;
            BinaryPrimitives.WriteSingleLittleEndian(record.Slice(0, 4), prop.OriginX);
            BinaryPrimitives.WriteSingleLittleEndian(record.Slice(4, 4), prop.OriginY);
            BinaryPrimitives.WriteSingleLittleEndian(record.Slice(8, 4), prop.OriginZ);
            BinaryPrimitives.WriteSingleLittleEndian(record.Slice(12, 4), prop.Pitch);
            BinaryPrimitives.WriteSingleLittleEndian(record.Slice(16, 4), prop.Yaw);
            BinaryPrimitives.WriteSingleLittleEndian(record.Slice(20, 4), prop.Roll);
            var propType = names.FindIndex(name =>
                name.Equals(prop.ModelName, StringComparison.OrdinalIgnoreCase));
            BinaryPrimitives.WriteUInt16LittleEndian(record.Slice(24, 2), (ushort)propType);
            BinaryPrimitives.WriteInt32LittleEndian(record.Slice(32, 4), prop.Skin);
            if (recordSize > 56) BinaryPrimitives.WriteSingleLittleEndian(record.Slice(56, 4), 1f);
            if (version >= 11)
                BinaryPrimitives.WriteSingleLittleEndian(record.Slice(76, 4), prop.Scale);
        }
        return output;
    }

    public static byte[] BuildGameLumpWithSprp(int version, IReadOnlyList<StaticPropSpec> props)
    {
        var sprp = BuildSprpLump(version, props);
        var output = new byte[4 + 16 + sprp.Length];
        BinaryPrimitives.WriteInt32LittleEndian(output.AsSpan(0, 4), 1);
        BinaryPrimitives.WriteUInt32LittleEndian(output.AsSpan(4, 4), 0x73707270u);
        BinaryPrimitives.WriteUInt16LittleEndian(output.AsSpan(8, 2), 0);
        BinaryPrimitives.WriteUInt16LittleEndian(output.AsSpan(10, 2), (ushort)version);
        BinaryPrimitives.WriteInt32LittleEndian(output.AsSpan(12, 4), 0); // patched by packer
        BinaryPrimitives.WriteInt32LittleEndian(output.AsSpan(16, 4), sprp.Length);
        sprp.CopyTo(output, 20);
        return output;
    }

    public static byte[] BuildCubeRoomBspV20(bool includeLighting = false,
        byte[]? gameLump = null, string extraEntities = "", byte[]? modelsLump = null,
        string materialName = "brick/brick001", string? pakMaterialVmt = null,
        IReadOnlyDictionary<string, string>? extraPakEntries = null,
        IReadOnlyList<(int[] Vertices, string Material, int Flags)>? extraFaces = null)
    {
        // 8 unique cube corners for a 128x128x128 Source-unit room.
        var corners = new (float X, float Y, float Z)[]
        {
            (0, 0, 0), (128, 0, 0), (128, 128, 0), (0, 128, 0),
            (0, 0, 128), (128, 0, 128), (128, 128, 128), (0, 128, 128),
        };
        var vertexBytes = new MemoryStream();
        foreach (var corner in corners)
        {
            Span<byte> data = new byte[12];
            BinaryPrimitives.WriteSingleLittleEndian(data[..4], corner.X);
            BinaryPrimitives.WriteSingleLittleEndian(data.Slice(4, 4), corner.Y);
            BinaryPrimitives.WriteSingleLittleEndian(data.Slice(8, 4), corner.Z);
            vertexBytes.Write(data);
        }

        // Each face is clockwise when viewed from its visible (interior) side.
        var faceSpecs = new List<(int[] Vertices, int TexInfo)>
        {
            (new[] { 0, 3, 2, 1 }, 0), // floor z=0, visible normal +Z
            (new[] { 4, 5, 6, 7 }, 1), // ceiling z=128, tools/nodraw (filtered)
            (new[] { 0, 4, 7, 3 }, 0), // wall x=0, +X
            (new[] { 1, 2, 6, 5 }, 0), // wall x=128, -X
            (new[] { 0, 1, 5, 4 }, 0), // wall y=0, +Y
            (new[] { 3, 7, 6, 2 }, 0), // wall y=128, -Y
        };
        var materialNames = new List<string> { materialName, "TOOLS/TOOLSNODRAW" };
        var materialFlags = new List<int> { 0, 0 };
        if (extraFaces is not null)
        {
            foreach (var extra in extraFaces)
            {
                var materialIndex = materialNames.FindIndex(name =>
                    name.Equals(extra.Material, StringComparison.OrdinalIgnoreCase));
                if (materialIndex < 0)
                {
                    materialIndex = materialNames.Count;
                    materialNames.Add(extra.Material);
                    materialFlags.Add(extra.Flags);
                }
                faceSpecs.Add((extra.Vertices, materialIndex));
            }
        }
        var faces = faceSpecs.ToArray();

        var edgeBytes = new MemoryStream();
        var surfEdgeBytes = new MemoryStream();
        var faceBytes = new MemoryStream();
        var litFaceIndex = 0;
        foreach (var face in faces)
        {
            var firstEdge = (int)(surfEdgeBytes.Position / 4);
            for (var i = 0; i < face.Vertices.Length; i++)
            {
                var v0 = face.Vertices[i];
                var v1 = face.Vertices[(i + 1) % face.Vertices.Length];
                var edgeIndex = (int)(edgeBytes.Position / 4);
                var edge = new byte[4];
                BinaryPrimitives.WriteUInt16LittleEndian(edge.AsSpan(0, 2), (ushort)v0);
                BinaryPrimitives.WriteUInt16LittleEndian(edge.AsSpan(2, 2), (ushort)v1);
                edgeBytes.Write(edge);

                var surfEdge = new byte[4];
                BinaryPrimitives.WriteInt32LittleEndian(surfEdge, edgeIndex);
                surfEdgeBytes.Write(surfEdge);
            }

            Span<byte> faceData = new byte[56];
            BinaryPrimitives.WriteUInt16LittleEndian(faceData[..2], 0);
            faceData[2] = 0;
            faceData[3] = 0;
            BinaryPrimitives.WriteInt32LittleEndian(faceData.Slice(4, 4), firstEdge);
            BinaryPrimitives.WriteInt16LittleEndian(faceData.Slice(8, 2), (short)face.Vertices.Length);
            BinaryPrimitives.WriteInt16LittleEndian(faceData.Slice(10, 2), (short)face.TexInfo);
            BinaryPrimitives.WriteInt16LittleEndian(faceData.Slice(12, 2), -1); // no displacement
            // Lightmap extents: 2x2 luxels (size 1x1) for lit faces; tools face has no lightmap.
            BinaryPrimitives.WriteInt32LittleEndian(faceData.Slice(20, 4),
                includeLighting && face.TexInfo == 0 ? litFaceIndex++ * 16 : -1);
            BinaryPrimitives.WriteInt32LittleEndian(faceData.Slice(28, 4), 0);
            BinaryPrimitives.WriteInt32LittleEndian(faceData.Slice(32, 4), 0);
            BinaryPrimitives.WriteInt32LittleEndian(faceData.Slice(36, 4), 1);
            BinaryPrimitives.WriteInt32LittleEndian(faceData.Slice(40, 4), 1);
            faceBytes.Write(faceData);
        }

        var texInfoBytes = new MemoryStream();
        for (var i = 0; i < materialNames.Count; i++)
        {
            Span<byte> texInfo = new byte[72];
            // s = (1, 0, 0, 0), t = (0, 1, 0, 0)
            BinaryPrimitives.WriteSingleLittleEndian(texInfo.Slice(0, 4), 1f);
            BinaryPrimitives.WriteSingleLittleEndian(texInfo.Slice(4, 4), 0f);
            BinaryPrimitives.WriteSingleLittleEndian(texInfo.Slice(8, 4), 0f);
            BinaryPrimitives.WriteSingleLittleEndian(texInfo.Slice(12, 4), 0f);
            BinaryPrimitives.WriteSingleLittleEndian(texInfo.Slice(16, 4), 0f);
            BinaryPrimitives.WriteSingleLittleEndian(texInfo.Slice(20, 4), 1f);
            BinaryPrimitives.WriteSingleLittleEndian(texInfo.Slice(24, 4), 0f);
            BinaryPrimitives.WriteSingleLittleEndian(texInfo.Slice(28, 4), 0f);
            // Lightmap projection: one luxel per 128 source units along X/Y.
            BinaryPrimitives.WriteSingleLittleEndian(texInfo.Slice(32, 4), 1f / 128f);
            BinaryPrimitives.WriteSingleLittleEndian(texInfo.Slice(36, 4), 0f);
            BinaryPrimitives.WriteSingleLittleEndian(texInfo.Slice(40, 4), 0f);
            BinaryPrimitives.WriteSingleLittleEndian(texInfo.Slice(44, 4), 0f);
            BinaryPrimitives.WriteSingleLittleEndian(texInfo.Slice(48, 4), 0f);
            BinaryPrimitives.WriteSingleLittleEndian(texInfo.Slice(52, 4), 1f / 128f);
            BinaryPrimitives.WriteSingleLittleEndian(texInfo.Slice(56, 4), 0f);
            BinaryPrimitives.WriteSingleLittleEndian(texInfo.Slice(60, 4), 0f);
            BinaryPrimitives.WriteInt32LittleEndian(texInfo.Slice(64, 4), materialFlags[i]);
            BinaryPrimitives.WriteInt32LittleEndian(texInfo.Slice(68, 4), i);
            texInfoBytes.Write(texInfo);
        }

        var stringDataBytes = new List<byte>();
        var stringOffsets = new List<int>();
        foreach (var name in materialNames)
        {
            stringOffsets.Add(stringDataBytes.Count);
            stringDataBytes.AddRange(Encoding.UTF8.GetBytes(name));
            stringDataBytes.Add(0);
        }

        var stringTableBytes = new MemoryStream();
        foreach (var offset in stringOffsets)
        {
            Span<byte> table = stackalloc byte[4];
            BinaryPrimitives.WriteInt32LittleEndian(table, offset);
            stringTableBytes.Write(table);
        }

        var texDataBytes = new MemoryStream();
        for (var i = 0; i < materialNames.Count; i++)
        {
            Span<byte> texData = new byte[32];
            BinaryPrimitives.WriteInt32LittleEndian(texData.Slice(12, 4), i);
            BinaryPrimitives.WriteInt32LittleEndian(texData.Slice(16, 4), 64);
            BinaryPrimitives.WriteInt32LittleEndian(texData.Slice(20, 4), 64);
            BinaryPrimitives.WriteInt32LittleEndian(texData.Slice(24, 4), 64);
            BinaryPrimitives.WriteInt32LittleEndian(texData.Slice(28, 4), 64);
            texDataBytes.Write(texData);
        }

        const string entitiesText = """
            {
            "classname" "worldspawn"
            }
            {
            "classname" "info_player_start"
            "origin" "64 64 64"
            "angles" "0 90 0"
            }
            {
            "classname" "light"
            "origin" "64 64 100"
            "_light" "255 200 150 300"
            }
            """;
        var entityBytes = Encoding.UTF8.GetBytes(entitiesText + extraEntities + "\0");

        byte[] pakBytes;
        using (var zipStream = new MemoryStream())
        {
            using (var zip = new ZipArchive(zipStream, ZipArchiveMode.Create, leaveOpen: true))
            {
                var entry = zip.CreateEntry("materials/" + materialName + ".vmt");
                using (var writer = new StreamWriter(entry.Open(), Encoding.UTF8))
                {
                    writer.Write(pakMaterialVmt ??
                        "\"LightmappedGeneric\"\n{\n\t\"$basetexture\" \"" + materialName + "\"\n}\n");
                }
                if (extraPakEntries is not null)
                {
                    foreach (var pair in extraPakEntries)
                    {
                        var extra = zip.CreateEntry(pair.Key);
                        using var extraWriter = new StreamWriter(extra.Open(), Encoding.UTF8);
                        extraWriter.Write(pair.Value);
                    }
                }
            }
            pakBytes = zipStream.ToArray();
        }

        var lumps = new Dictionary<int, byte[]>
        {
            [0] = entityBytes,
            [2] = texDataBytes.ToArray(),
            [3] = vertexBytes.ToArray(),
            [6] = texInfoBytes.ToArray(),
            [7] = faceBytes.ToArray(),
            [12] = edgeBytes.ToArray(),
            [13] = surfEdgeBytes.ToArray(),
            [40] = pakBytes,
            [43] = stringDataBytes.ToArray(),
            [44] = stringTableBytes.ToArray(),
        };
        if (includeLighting)
        {
            var lighting = new byte[5 * 16];
            for (var faceIndex = 0; faceIndex < 5; faceIndex++)
            {
                for (var luxel = 0; luxel < 4; luxel++)
                {
                    var offset = faceIndex * 16 + luxel * 4;
                    lighting[offset] = (byte)(50 + faceIndex * 40);
                    lighting[offset + 1] = (byte)(80 + luxel * 40);
                    lighting[offset + 2] = 128;
                    lighting[offset + 3] = 0;
                }
            }
            lumps[8] = lighting;
        }
        if (gameLump is not null)
            lumps[35] = (byte[])gameLump.Clone();
        if (modelsLump is not null)
            lumps[14] = (byte[])modelsLump.Clone();

        const int headerSize = 8 + 64 * 16;
        var offsets = new Dictionary<int, (int Offset, int Length)>();
        var position = headerSize;
        foreach (var pair in lumps.OrderBy(pair => pair.Key))
        {
            offsets[pair.Key] = (position, pair.Value.Length);
            position += pair.Value.Length;
            position = (position + 3) & ~3;
        }
        if (lumps.TryGetValue(35, out var gl) && gl.Length >= 20 &&
            BinaryPrimitives.ReadInt32LittleEndian(gl.AsSpan(12, 4)) == 0)
        {
            BinaryPrimitives.WriteInt32LittleEndian(gl.AsSpan(12, 4),
                offsets[35].Offset + 20);
        }

        var output = new byte[position];
        Encoding.ASCII.GetBytes("VBSP").CopyTo(output, 0);
        BinaryPrimitives.WriteInt32LittleEndian(output.AsSpan(4), 20);
        for (var i = 0; i < 64; i++)
        {
            var entryBase = 8 + i * 16;
            if (offsets.TryGetValue(i, out var lump))
            {
                BinaryPrimitives.WriteInt32LittleEndian(output.AsSpan(entryBase), lump.Offset);
                BinaryPrimitives.WriteInt32LittleEndian(output.AsSpan(entryBase + 4), lump.Length);
            }
            else
            {
                BinaryPrimitives.WriteInt32LittleEndian(output.AsSpan(entryBase), 0);
                BinaryPrimitives.WriteInt32LittleEndian(output.AsSpan(entryBase + 4), 0);
            }
            BinaryPrimitives.WriteInt32LittleEndian(output.AsSpan(entryBase + 8), 0);
            // fourCC bytes at entryBase + 12 stay zero.
        }
        foreach (var pair in lumps)
        {
            var (offset, _) = offsets[pair.Key];
            pair.Value.CopyTo(output, offset);
        }
        return output;
    }
}
