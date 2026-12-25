using System.Buffers.Binary;
using System.Text;

namespace Petrol.SourceMount.Tests;

internal static class SyntheticModelFixtures
{
    public const int DefaultChecksum = 0x12345678;
    public const int MdlHeaderSize = 244;
    public const int TextureRecordSize = 64;
    public const int BodyPartRecordSize = 16;
    public const int ModelRecordSize = 148;
    public const int MeshRecordSize = 116;

    public static (byte[] Mdl, byte[] Vvd, byte[] Vtx) BuildModelBundle(
        int version = 48, int checksum = DefaultChecksum)
    {
        return (BuildMdl(version, checksum), BuildVvd(checksum), BuildVtx(checksum));
    }

    public static string WriteModelFixture(string gameRoot, string mdlResourcePath,
        int version = 48, int checksum = DefaultChecksum)
    {
        var normalized = mdlResourcePath.Replace('\\', '/').TrimStart('/');
        if (!normalized.EndsWith(".mdl", StringComparison.Ordinal)) normalized += ".mdl";
        var basePath = normalized[..^4];
        var mdlDisk = Path.Combine(gameRoot, normalized.Replace('/', Path.DirectorySeparatorChar));
        var vvdDisk = Path.Combine(gameRoot, (basePath + ".vvd").Replace('/', Path.DirectorySeparatorChar));
        var vtxDisk = Path.Combine(gameRoot, (basePath + ".dx90.vtx").Replace('/', Path.DirectorySeparatorChar));
        Directory.CreateDirectory(Path.GetDirectoryName(mdlDisk)!);
        Directory.CreateDirectory(Path.GetDirectoryName(vvdDisk)!);
        Directory.CreateDirectory(Path.GetDirectoryName(vtxDisk)!);
        var (mdl, vvd, vtx) = BuildModelBundle(version, checksum);
        File.WriteAllBytes(mdlDisk, mdl);
        File.WriteAllBytes(vvdDisk, vvd);
        File.WriteAllBytes(vtxDisk, vtx);

        var vmtDir = Path.Combine(gameRoot, "materials", "models", "props");
        Directory.CreateDirectory(vmtDir);
        File.WriteAllText(Path.Combine(vmtDir, "prop.vmt"),
            "\"VertexLitGeneric\" { \"$basetexture\" \"models/props/prop\" }");
        File.WriteAllText(Path.Combine(vmtDir, "prop_alt.vmt"),
            "\"VertexLitGeneric\" { \"$basetexture\" \"models/props/prop_alt\" }");
        return normalized;
    }

    public static byte[] BuildMdl(int version, int checksum)
    {
        var data = new byte[1024];
        var p = 0;

        void Ensure(int count)
        {
            if (p + count > data.Length)
                Array.Resize(ref data, Math.Max(data.Length * 2, p + count));
        }

        void WriteInt32(int value)
        {
            Ensure(4);
            BinaryPrimitives.WriteInt32LittleEndian(data.AsSpan(p, 4), value);
            p += 4;
        }

        void WriteBytes(byte[] bytes)
        {
            Ensure(bytes.Length);
            bytes.CopyTo(data, p);
            p += bytes.Length;
        }

        void WriteCString(string value)
        {
            var bytes = Encoding.UTF8.GetBytes(value);
            WriteBytes(bytes);
            Ensure(1);
            data[p++] = 0;
        }

        void PatchInt32(int offset, int value) =>
            BinaryPrimitives.WriteInt32LittleEndian(data.AsSpan(offset, 4), value);

        // Header placeholder.
        Ensure(MdlHeaderSize);
        p = MdlHeaderSize;

        var textureIndex = p;
        Ensure(2 * TextureRecordSize);
        p += 2 * TextureRecordSize;
        var texture0NameOffset = p;
        WriteCString("prop");
        var texture1NameOffset = p;
        WriteCString("prop_alt");
        PatchInt32(textureIndex + 0, texture0NameOffset - textureIndex);
        PatchInt32(textureIndex + TextureRecordSize + 0,
            texture1NameOffset - (textureIndex + TextureRecordSize));

        var cdTextureIndex = p;
        WriteInt32(0);
        var cdStringOffset = p;
        WriteCString("models/props");
        PatchInt32(cdTextureIndex, cdStringOffset);

        var skinIndex = p;
        Ensure(2 * 2);
        BinaryPrimitives.WriteInt16LittleEndian(data.AsSpan(p, 2), 0);
        BinaryPrimitives.WriteInt16LittleEndian(data.AsSpan(p + 2, 2), 1);
        p += 4;

        var bodyPartIndex = p;
        Ensure(BodyPartRecordSize);
        p += BodyPartRecordSize;
        var bodyPartNameOffset = p;
        WriteCString("bodypart");
        // Patch bodypart record: sznameindex (relative), nummodels, base, modelindex (relative).
        PatchInt32(bodyPartIndex + 0, bodyPartNameOffset - bodyPartIndex);
        PatchInt32(bodyPartIndex + 4, 1);
        PatchInt32(bodyPartIndex + 8, 0);
        var modelOffset = p;
        PatchInt32(bodyPartIndex + 12, modelOffset - bodyPartIndex);

        Ensure(ModelRecordSize);
        var modelName = Encoding.ASCII.GetBytes("model");
        modelName.CopyTo(data, modelOffset);
        BinaryPrimitives.WriteInt32LittleEndian(data.AsSpan(modelOffset + 64, 4), 0);
        BinaryPrimitives.WriteSingleLittleEndian(data.AsSpan(modelOffset + 68, 4), 10f);
        BinaryPrimitives.WriteInt32LittleEndian(data.AsSpan(modelOffset + 72, 4), 1);
        var meshOffset = modelOffset + ModelRecordSize;
        BinaryPrimitives.WriteInt32LittleEndian(data.AsSpan(modelOffset + 76, 4),
            meshOffset - modelOffset);
        BinaryPrimitives.WriteInt32LittleEndian(data.AsSpan(modelOffset + 80, 4), 4);
        BinaryPrimitives.WriteInt32LittleEndian(data.AsSpan(modelOffset + 84, 4), 0);
        BinaryPrimitives.WriteInt32LittleEndian(data.AsSpan(modelOffset + 88, 4), 0);
        p = meshOffset + MeshRecordSize;

        Ensure(0);
        BinaryPrimitives.WriteInt32LittleEndian(data.AsSpan(meshOffset + 0, 4), 0);
        BinaryPrimitives.WriteInt32LittleEndian(data.AsSpan(meshOffset + 4, 4), 0);
        BinaryPrimitives.WriteInt32LittleEndian(data.AsSpan(meshOffset + 8, 4), 4);
        BinaryPrimitives.WriteInt32LittleEndian(data.AsSpan(meshOffset + 12, 4), 0);

        // Header.
        Encoding.ASCII.GetBytes("IDST").CopyTo(data, 0);
        BinaryPrimitives.WriteInt32LittleEndian(data.AsSpan(4, 4), version);
        BinaryPrimitives.WriteInt32LittleEndian(data.AsSpan(8, 4), checksum);
        var nameBytes = Encoding.ASCII.GetBytes("synthetic_prop");
        nameBytes.CopyTo(data, 12);
        BinaryPrimitives.WriteInt32LittleEndian(data.AsSpan(76, 4), p);
        BinaryPrimitives.WriteInt32LittleEndian(data.AsSpan(204, 4), 2);
        BinaryPrimitives.WriteInt32LittleEndian(data.AsSpan(208, 4), textureIndex);
        BinaryPrimitives.WriteInt32LittleEndian(data.AsSpan(212, 4), 1);
        BinaryPrimitives.WriteInt32LittleEndian(data.AsSpan(216, 4), cdTextureIndex);
        BinaryPrimitives.WriteInt32LittleEndian(data.AsSpan(220, 4), 1);
        BinaryPrimitives.WriteInt32LittleEndian(data.AsSpan(224, 4), 2);
        BinaryPrimitives.WriteInt32LittleEndian(data.AsSpan(228, 4), skinIndex);
        BinaryPrimitives.WriteInt32LittleEndian(data.AsSpan(232, 4), 1);
        BinaryPrimitives.WriteInt32LittleEndian(data.AsSpan(236, 4), bodyPartIndex);

        Array.Resize(ref data, p);
        return data;
    }

    public static byte[] BuildVvd(int checksum)
    {
        const int rawVertexCount = 5;
        const int fixupCount = 3;
        const int headerSize = 64;
        const int vertexSize = 48;
        const int fixupSize = 12;
        const int tangentSize = 16;
        var fixupTableStart = headerSize;
        var vertexDataStart = fixupTableStart + fixupCount * fixupSize;
        var tangentDataStart = vertexDataStart + rawVertexCount * vertexSize;
        var data = new byte[tangentDataStart + rawVertexCount * tangentSize];
        Encoding.ASCII.GetBytes("IDSV").CopyTo(data, 0);
        BinaryPrimitives.WriteInt32LittleEndian(data.AsSpan(4, 4), 4);
        BinaryPrimitives.WriteInt32LittleEndian(data.AsSpan(8, 4), checksum);
        BinaryPrimitives.WriteInt32LittleEndian(data.AsSpan(12, 4), 2);
        BinaryPrimitives.WriteInt32LittleEndian(data.AsSpan(16, 4), 4);
        BinaryPrimitives.WriteInt32LittleEndian(data.AsSpan(20, 4), 1);
        BinaryPrimitives.WriteInt32LittleEndian(data.AsSpan(48, 4), fixupCount);
        BinaryPrimitives.WriteInt32LittleEndian(data.AsSpan(52, 4), fixupTableStart);
        BinaryPrimitives.WriteInt32LittleEndian(data.AsSpan(56, 4), vertexDataStart);
        BinaryPrimitives.WriteInt32LittleEndian(data.AsSpan(60, 4), tangentDataStart);

        // Fixup order: skip LOD -1 raw vertex 4; copy source 2..3 -> targets 0..1;
        // copy source 0..1 -> targets 2..3.
        WriteFixup(data, 0, -1, 4, 1);
        WriteFixup(data, 1, 0, 2, 2);
        WriteFixup(data, 2, 0, 0, 2);

        // Raw vertices: raw 2, raw 3, raw 0, raw 1 become target 0..3.
        // Target quad: t0=(0,0,0), t1=(10,0,0), t2=(10,10,0), t3=(0,10,0).
        WriteVertex(data, vertexDataStart, 0, (10f, 10f, 0f), (1f, 1f), 2, (0.5f, 0.25f, 0.25f), (4, 5, 6), 1f);
        WriteVertex(data, vertexDataStart, 1, (0f, 10f, 0f), (0f, 1f), 0, (0f, 0f, 0f), (0, 0, 0), 1f);
        WriteVertex(data, vertexDataStart, 2, (0f, 0f, 0f), (0f, 0f), 2, (0.75f, 0.25f, 0f), (3, 1, 0), 1f);
        WriteVertex(data, vertexDataStart, 3, (10f, 0f, 0f), (1f, 0f), 1, (1f, 0f, 0f), (5, 0, 0), 1f);
        WriteVertex(data, vertexDataStart, 4, (99f, 99f, 99f), (0f, 0f), 0, (0f, 0f, 0f), (0, 0, 0), -1f);

        // Tangents in raw order; raw0 has w=-1, others w=+1.
        WriteTangent(data, tangentDataStart, 0, -1f);
        WriteTangent(data, tangentDataStart, 1, 1f);
        WriteTangent(data, tangentDataStart, 2, 1f);
        WriteTangent(data, tangentDataStart, 3, 1f);
        WriteTangent(data, tangentDataStart, 4, 1f);
        return data;
    }

    public static byte[] BuildVtx(int checksum)
    {
        const int headerSize = 36;
        const int bodyPartOffset = headerSize;
        const int modelOffset = bodyPartOffset + 8;
        const int lod0Offset = modelOffset + 8;
        const int meshOffset = lod0Offset + 12;
        const int stripGroupOffset = meshOffset + 9;
        const int vertexBase = stripGroupOffset + 25;
        const int indexBase = vertexBase + 4 * 9;
        const int stripBase = indexBase + 6 * 2;
        var data = new byte[stripBase + 27];
        BinaryPrimitives.WriteInt32LittleEndian(data.AsSpan(0, 4), 7);
        BinaryPrimitives.WriteInt32LittleEndian(data.AsSpan(4, 4), 0);
        BinaryPrimitives.WriteUInt16LittleEndian(data.AsSpan(8, 2), 53);
        BinaryPrimitives.WriteUInt16LittleEndian(data.AsSpan(10, 2), 9);
        BinaryPrimitives.WriteInt32LittleEndian(data.AsSpan(12, 4), 3);
        BinaryPrimitives.WriteInt32LittleEndian(data.AsSpan(16, 4), checksum);
        BinaryPrimitives.WriteInt32LittleEndian(data.AsSpan(20, 4), 1);
        BinaryPrimitives.WriteInt32LittleEndian(data.AsSpan(24, 4), 0);
        BinaryPrimitives.WriteInt32LittleEndian(data.AsSpan(28, 4), 1);
        BinaryPrimitives.WriteInt32LittleEndian(data.AsSpan(32, 4), bodyPartOffset);

        BinaryPrimitives.WriteInt32LittleEndian(data.AsSpan(bodyPartOffset, 4), 1);
        BinaryPrimitives.WriteInt32LittleEndian(data.AsSpan(bodyPartOffset + 4, 4),
            modelOffset - bodyPartOffset);
        BinaryPrimitives.WriteInt32LittleEndian(data.AsSpan(modelOffset, 4), 1);
        BinaryPrimitives.WriteInt32LittleEndian(data.AsSpan(modelOffset + 4, 4),
            lod0Offset - modelOffset);
        BinaryPrimitives.WriteInt32LittleEndian(data.AsSpan(lod0Offset, 4), 1);
        BinaryPrimitives.WriteInt32LittleEndian(data.AsSpan(lod0Offset + 4, 4),
            meshOffset - lod0Offset);
        BinaryPrimitives.WriteInt32LittleEndian(data.AsSpan(meshOffset, 4), 1);
        BinaryPrimitives.WriteInt32LittleEndian(data.AsSpan(meshOffset + 4, 4),
            stripGroupOffset - meshOffset);
        data[meshOffset + 8] = 0;

        BinaryPrimitives.WriteInt32LittleEndian(data.AsSpan(stripGroupOffset, 4), 4);
        BinaryPrimitives.WriteInt32LittleEndian(data.AsSpan(stripGroupOffset + 4, 4),
            vertexBase - stripGroupOffset);
        BinaryPrimitives.WriteInt32LittleEndian(data.AsSpan(stripGroupOffset + 8, 4), 6);
        BinaryPrimitives.WriteInt32LittleEndian(data.AsSpan(stripGroupOffset + 12, 4),
            indexBase - stripGroupOffset);
        BinaryPrimitives.WriteInt32LittleEndian(data.AsSpan(stripGroupOffset + 16, 4), 1);
        BinaryPrimitives.WriteInt32LittleEndian(data.AsSpan(stripGroupOffset + 20, 4),
            stripBase - stripGroupOffset);
        data[stripGroupOffset + 24] = 0;

        for (var i = 0; i < 4; i++)
        {
            var vertex = vertexBase + i * 9;
            data[vertex + 0] = 0;
            data[vertex + 1] = 0;
            data[vertex + 2] = 0;
            data[vertex + 3] = 1;
            BinaryPrimitives.WriteUInt16LittleEndian(data.AsSpan(vertex + 4, 2), (ushort)i);
            data[vertex + 6] = 0;
            data[vertex + 7] = 0;
            data[vertex + 8] = 0;
        }
        ushort[] indices = { 0, 1, 2, 0, 2, 3 };
        for (var i = 0; i < indices.Length; i++)
            BinaryPrimitives.WriteUInt16LittleEndian(data.AsSpan(indexBase + i * 2, 2), indices[i]);

        BinaryPrimitives.WriteInt32LittleEndian(data.AsSpan(stripBase, 4), 6);
        BinaryPrimitives.WriteInt32LittleEndian(data.AsSpan(stripBase + 4, 4), 0);
        BinaryPrimitives.WriteInt32LittleEndian(data.AsSpan(stripBase + 8, 4), 4);
        BinaryPrimitives.WriteInt32LittleEndian(data.AsSpan(stripBase + 12, 4), 0);
        BinaryPrimitives.WriteInt16LittleEndian(data.AsSpan(stripBase + 16, 2), 1);
        data[stripBase + 18] = 0x01;
        BinaryPrimitives.WriteInt32LittleEndian(data.AsSpan(stripBase + 19, 4), 0);
        BinaryPrimitives.WriteInt32LittleEndian(data.AsSpan(stripBase + 23, 4), 0);
        return data;
    }

    private static void WriteFixup(byte[] data, int index, int lod, int source, int count)
    {
        var offset = 64 + index * 12;
        BinaryPrimitives.WriteInt32LittleEndian(data.AsSpan(offset, 4), lod);
        BinaryPrimitives.WriteInt32LittleEndian(data.AsSpan(offset + 4, 4), source);
        BinaryPrimitives.WriteInt32LittleEndian(data.AsSpan(offset + 8, 4), count);
    }

    private static void WriteVertex(byte[] data, int baseOffset, int rawIndex,
        (float X, float Y, float Z) position, (float U, float V) uv, int numBones,
        (float W0, float W1, float W2) weights, (int B0, int B1, int B2) bones, float normalZ)
    {
        var offset = baseOffset + rawIndex * 48;
        BinaryPrimitives.WriteSingleLittleEndian(data.AsSpan(offset, 4), weights.W0);
        BinaryPrimitives.WriteSingleLittleEndian(data.AsSpan(offset + 4, 4), weights.W1);
        BinaryPrimitives.WriteSingleLittleEndian(data.AsSpan(offset + 8, 4), weights.W2);
        data[offset + 12] = unchecked((byte)(sbyte)bones.B0);
        data[offset + 13] = unchecked((byte)(sbyte)bones.B1);
        data[offset + 14] = unchecked((byte)(sbyte)bones.B2);
        data[offset + 15] = (byte)numBones;
        BinaryPrimitives.WriteSingleLittleEndian(data.AsSpan(offset + 16, 4), position.X);
        BinaryPrimitives.WriteSingleLittleEndian(data.AsSpan(offset + 20, 4), position.Y);
        BinaryPrimitives.WriteSingleLittleEndian(data.AsSpan(offset + 24, 4), position.Z);
        var length = MathF.Sqrt(normalZ * normalZ + 1e-12f);
        BinaryPrimitives.WriteSingleLittleEndian(data.AsSpan(offset + 28, 4), 0f);
        BinaryPrimitives.WriteSingleLittleEndian(data.AsSpan(offset + 32, 4), 0f);
        BinaryPrimitives.WriteSingleLittleEndian(data.AsSpan(36 + offset, 4),
            normalZ / (normalZ == 0f ? 1f : length));
        BinaryPrimitives.WriteSingleLittleEndian(data.AsSpan(offset + 40, 4), uv.U);
        BinaryPrimitives.WriteSingleLittleEndian(data.AsSpan(offset + 44, 4), uv.V);
    }

    private static void WriteTangent(byte[] data, int baseOffset, int rawIndex, float w)
    {
        var offset = baseOffset + rawIndex * 16;
        BinaryPrimitives.WriteSingleLittleEndian(data.AsSpan(offset, 4), 1f);
        BinaryPrimitives.WriteSingleLittleEndian(data.AsSpan(offset + 4, 4), 0f);
        BinaryPrimitives.WriteSingleLittleEndian(data.AsSpan(offset + 8, 4), 0f);
        BinaryPrimitives.WriteSingleLittleEndian(data.AsSpan(offset + 12, 4), w);
    }
}
