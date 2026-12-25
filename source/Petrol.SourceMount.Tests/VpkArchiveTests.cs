using System.Text;
using Microsoft.VisualStudio.TestTools.UnitTesting;
using Petrol.SourceMount;

namespace Petrol.SourceMount.Tests;

[TestClass]
public sealed class VpkArchiveTests
{
    private string? _tempDirectory;

    [TestInitialize]
    public void Setup()
    {
        _tempDirectory = Path.Combine(Path.GetTempPath(),
            "petrol-source-tests-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(_tempDirectory);
    }

    [TestCleanup]
    public void Cleanup()
    {
        if (_tempDirectory is not null && Directory.Exists(_tempDirectory))
            Directory.Delete(_tempDirectory, recursive: true);
    }

    [TestMethod]
    public void Reads_preload_and_archive_chunk_from_vpk_v2()
    {
        var files = new List<SyntheticSourceFixtures.VpkFileSpec>
        {
            new("materials/test/preloaded.vmt",
                Encoding.ASCII.GetBytes("PRE"),
                0,
                Encoding.ASCII.GetBytes("CHUNK")),
            new("materials/test/embedded.vtf",
                Array.Empty<byte>(),
                VpkArchive.DirectoryArchiveIndex,
                Encoding.ASCII.GetBytes("DIRDATA")),
        };
        var dirVpk = SyntheticSourceFixtures.WriteVpkV2(_tempDirectory!, "test", files);

        using var archive = VpkArchive.Open(dirVpk);
        Assert.AreEqual(2, archive.Version);
        Assert.IsTrue(archive.Contains("MATERIALS/TEST/PRELOADED.VMT"));

        Assert.AreEqual("PRECHUNK", Encoding.ASCII.GetString(
            archive.ReadFile("materials/test/preloaded.vmt")!));
        Assert.AreEqual("DIRDATA", Encoding.ASCII.GetString(
            archive.ReadFile("materials/test/embedded.vtf")!));
        Assert.IsNull(archive.ReadFile("materials/test/missing.vmt"));
    }

    [TestMethod]
    public void Virtual_file_system_prefers_loose_files_over_vpk()
    {
        var files = new List<SyntheticSourceFixtures.VpkFileSpec>
        {
            new("materials/test/brick.vmt", Array.Empty<byte>(), 0,
                Encoding.ASCII.GetBytes("FROM_VPK")),
        };
        var dirVpk = SyntheticSourceFixtures.WriteVpkV2(_tempDirectory!, "test", files);
        var looseDir = Path.Combine(_tempDirectory!, "game", "materials", "test");
        Directory.CreateDirectory(looseDir);
        File.WriteAllText(Path.Combine(looseDir, "brick.vmt"), "FROM_LOOSE");

        using var fs = new SourceFileSystem();
        fs.AddVpk(dirVpk);
        Assert.AreEqual("FROM_VPK", Encoding.ASCII.GetString(
            fs.ReadAllBytes("materials/test/brick.vmt")!));
        fs.AddLooseFile(Path.Combine("materials", "test", "brick.vmt"),
            Path.Combine(looseDir, "brick.vmt"));
        Assert.AreEqual("FROM_LOOSE", Encoding.ASCII.GetString(
            fs.ReadAllBytes("MATERIALS/TEST/BRICK.VMT")!));
        Assert.IsTrue(fs.Exists("materials/test/brick.vmt"));
    }

    [TestMethod]
    public void Reads_embedded_pakfile_zip()
    {
        var bytes = CreateZip(("materials/map/custom.vmt", "custom-material"));
        using var fs = new SourceFileSystem();
        fs.AddPakFile(bytes);
        Assert.IsTrue(fs.Exists("materials/map/custom.vmt"));
        Assert.AreEqual("custom-material", Encoding.UTF8.GetString(
            fs.ReadAllBytes("materials/map/custom.vmt")!));
    }

    internal static byte[] CreateZip(params (string Name, string Text)[] entries)
    {
        using var stream = new MemoryStream();
        using (var archive = new System.IO.Compression.ZipArchive(stream,
                   System.IO.Compression.ZipArchiveMode.Create, leaveOpen: true))
        {
            foreach (var (name, text) in entries)
            {
                var entry = archive.CreateEntry(name);
                using var writer = new StreamWriter(entry.Open(), new UTF8Encoding(false));
                writer.Write(text);
            }
        }
        return stream.ToArray();
    }
}
