using System.Buffers.Binary;
using System.Text;

namespace Petrol.SourceMount;

// One indexed file inside a VPK archive (directory tree only; contents are read lazily).
public sealed class VpkEntry
{
    public required string Path { get; init; }
    public uint Crc32 { get; init; }
    public ushort ArchiveIndex { get; init; }
    public uint Offset { get; init; }
    public uint Length { get; init; }
    public required byte[] Preload { get; init; }
}

// Reader for Valve Pak (VPK) v1/v2 directory files (*_dir.vpk).
// The directory tree is parsed once at Open(); payload chunks are read on demand from the
// numeric archive files (or from the directory file itself when ArchiveIndex == 0x7FFF).
public sealed class VpkArchive : IDisposable
{
    public const uint Signature = 0x55AA1234;
    public const ushort DirectoryArchiveIndex = 0x7FFF;

    private const int HeaderSizeV1 = 12;
    private const int HeaderSizeV2 = 28;

    private readonly string _directoryPath;
    private readonly string _archivePrefix;
    private readonly FileStream _directoryStream;
    private readonly Dictionary<ushort, FileStream> _archiveStreams = new();
    private readonly Dictionary<string, VpkEntry> _entries = new(StringComparer.OrdinalIgnoreCase);
    private readonly long _dataStart;
    private bool _disposed;

    public string SourcePath => _directoryPath;
    public int Version { get; }
    public uint TreeSize { get; }
    public uint FileDataSectionSize { get; }
    public IReadOnlyDictionary<string, VpkEntry> Entries => _entries;
    public IEnumerable<string> FilePaths => _entries.Keys;

    private VpkArchive(string directoryPath, FileStream directoryStream, int version, uint treeSize,
        uint fileDataSectionSize, long dataStart, Dictionary<string, VpkEntry> entries)
    {
        _directoryPath = directoryPath;
        _archivePrefix = ArchivePrefixFor(directoryPath);
        _directoryStream = directoryStream;
        Version = version;
        TreeSize = treeSize;
        FileDataSectionSize = fileDataSectionSize;
        _dataStart = dataStart;
        _entries = entries;
    }

    public static VpkArchive Open(string directoryVpkPath)
    {
        ArgumentNullException.ThrowIfNull(directoryVpkPath);
        var stream = new FileStream(directoryVpkPath, FileMode.Open, FileAccess.Read,
            FileShare.ReadWrite | FileShare.Delete, 64 * 1024, FileOptions.RandomAccess);
        try
        {
            var header = new byte[HeaderSizeV2];
            ReadExact(stream, header.AsSpan(0, HeaderSizeV1), 0);

            var signature = BinaryPrimitives.ReadUInt32LittleEndian(header.AsSpan(0));
            if (signature != Signature)
                throw new InvalidDataException($"'{directoryVpkPath}' is not a VPK file (bad signature).");

            var version = BinaryPrimitives.ReadUInt32LittleEndian(header.AsSpan(4));
            if (version != 1 && version != 2)
                throw new InvalidDataException($"Unsupported VPK version {version}.");
            var treeSize = BinaryPrimitives.ReadUInt32LittleEndian(header.AsSpan(8));

            var headerSize = version == 1 ? HeaderSizeV1 : HeaderSizeV2;
            uint fileDataSectionSize = 0;
            if (version == 2)
            {
                ReadExact(stream, header.AsSpan(HeaderSizeV1, HeaderSizeV2 - HeaderSizeV1), HeaderSizeV1);
                fileDataSectionSize = BinaryPrimitives.ReadUInt32LittleEndian(header.AsSpan(12));
            }

            var fileLength = stream.Length;
            var dataStart = (long)headerSize + treeSize;
            if (dataStart > fileLength)
                throw new InvalidDataException($"VPK tree size exceeds file length in '{directoryVpkPath}'.");

            var tree = new byte[treeSize];
            ReadExact(stream, tree, headerSize);
            var entries = ParseTree(tree, directoryVpkPath);

            return new VpkArchive(directoryVpkPath, stream, (int)version, treeSize,
                fileDataSectionSize, dataStart, entries);
        }
        catch
        {
            stream.Dispose();
            throw;
        }
    }

    public bool TryGetEntry(string path, out VpkEntry entry)
    {
        ThrowIfDisposed();
        return _entries.TryGetValue(NormalizePath(path), out entry!);
    }

    public bool Contains(string path)
    {
        ThrowIfDisposed();
        return _entries.ContainsKey(NormalizePath(path));
    }

    public byte[]? ReadFile(string path)
    {
        return TryGetEntry(path, out var entry) ? ReadEntry(entry) : null;
    }

    public byte[] ReadEntry(VpkEntry entry)
    {
        ArgumentNullException.ThrowIfNull(entry);
        ThrowIfDisposed();
        if (entry.Preload.Length + (long)entry.Length > int.MaxValue)
            throw new InvalidDataException("VPK entry is too large.");

        var result = new byte[entry.Preload.Length + entry.Length];
        entry.Preload.CopyTo(result, 0);
        if (entry.Length != 0)
        {
            var target = result.AsSpan(entry.Preload.Length, checked((int)entry.Length));
            if (entry.ArchiveIndex == DirectoryArchiveIndex)
            {
                RandomRead(_directoryStream, target, _dataStart + entry.Offset,
                    $"VPK entry '{entry.Path}'");
            }
            else
            {
                var archive = GetArchiveStream(entry.ArchiveIndex);
                RandomRead(archive, target, entry.Offset, $"VPK entry '{entry.Path}'");
            }
        }
        return result;
    }

    private FileStream GetArchiveStream(ushort archiveIndex)
    {
        if (_archiveStreams.TryGetValue(archiveIndex, out var existing))
            return existing;

        var path = $"{_archivePrefix}_{archiveIndex:000}.vpk";
        if (!File.Exists(path))
            throw new FileNotFoundException($"VPK archive chunk '{path}' was not found.", path);
        var stream = new FileStream(path, FileMode.Open, FileAccess.Read,
            FileShare.ReadWrite | FileShare.Delete, 64 * 1024, FileOptions.RandomAccess);
        _archiveStreams[archiveIndex] = stream;
        return stream;
    }

    private static string ArchivePrefixFor(string directoryPath)
    {
        const string dirSuffix = "_dir.vpk";
        if (directoryPath.EndsWith(dirSuffix, StringComparison.OrdinalIgnoreCase))
            return directoryPath[..^dirSuffix.Length];
        if (directoryPath.EndsWith(".vpk", StringComparison.OrdinalIgnoreCase))
            return directoryPath[..^4];
        return directoryPath;
    }

    private static Dictionary<string, VpkEntry> ParseTree(byte[] tree, string sourceName)
    {
        var entries = new Dictionary<string, VpkEntry>(StringComparer.OrdinalIgnoreCase);
        var pos = 0;

        string ReadCString()
        {
            if (pos >= tree.Length)
                throw new InvalidDataException($"Truncated VPK directory tree in '{sourceName}'.");
            var start = pos;
            while (pos < tree.Length && tree[pos] != 0) pos++;
            if (pos >= tree.Length)
                throw new InvalidDataException($"Unterminated string in VPK tree '{sourceName}'.");
            var value = Encoding.UTF8.GetString(tree, start, pos - start);
            pos++; // NUL
            return value;
        }

        while (true)
        {
            var extension = ReadCString();
            if (extension.Length == 0) break;
            while (true)
            {
                var directory = ReadCString();
                if (directory.Length == 0) break;
                while (true)
                {
                    var filename = ReadCString();
                    if (filename.Length == 0) break;

                    if (pos + 18 > tree.Length)
                        throw new InvalidDataException($"Truncated VPK entry metadata in '{sourceName}'.");
                    var crc = BinaryPrimitives.ReadUInt32LittleEndian(tree.AsSpan(pos));
                    var preloadBytes = BinaryPrimitives.ReadUInt16LittleEndian(tree.AsSpan(pos + 4));
                    var archiveIndex = BinaryPrimitives.ReadUInt16LittleEndian(tree.AsSpan(pos + 6));
                    var entryOffset = BinaryPrimitives.ReadUInt32LittleEndian(tree.AsSpan(pos + 8));
                    var entryLength = BinaryPrimitives.ReadUInt32LittleEndian(tree.AsSpan(pos + 12));
                    var terminator = BinaryPrimitives.ReadUInt16LittleEndian(tree.AsSpan(pos + 16));
                    pos += 18;
                    if (terminator != 0xFFFF)
                        throw new InvalidDataException($"Bad VPK entry terminator in '{sourceName}'.");
                    if (pos + preloadBytes > tree.Length)
                        throw new InvalidDataException($"Truncated VPK preload data in '{sourceName}'.");

                    var preload = tree.AsSpan(pos, preloadBytes).ToArray();
                    pos += preloadBytes;

                    var builder = new StringBuilder();
                    if (directory != " ")
                    {
                        builder.Append(directory);
                        builder.Append('/');
                    }
                    builder.Append(filename);
                    if (extension.Length > 0)
                    {
                        builder.Append('.');
                        builder.Append(extension);
                    }

                    var normalized = NormalizePath(builder.ToString());
                    if (!entries.ContainsKey(normalized))
                    {
                        entries[normalized] = new VpkEntry
                        {
                            Path = normalized,
                            Crc32 = crc,
                            ArchiveIndex = archiveIndex,
                            Offset = entryOffset,
                            Length = entryLength,
                            Preload = preload,
                        };
                    }
                }
            }
        }

        return entries;
    }

    private static string NormalizePath(string path)
    {
        var text = path.Replace('\\', '/').TrimStart('/');
        return text.ToLowerInvariant();
    }

    private static void ReadExact(FileStream stream, Span<byte> destination, long offset)
    {
        RandomRead(stream, destination, offset, stream.Name);
    }

    private static void RandomRead(FileStream stream, Span<byte> destination, long offset, string what)
    {
        var total = 0;
        while (total < destination.Length)
        {
            var read = RandomAccess.Read(stream.SafeFileHandle, destination[total..], offset + total);
            if (read <= 0)
                throw new EndOfStreamException($"Unexpected end of file while reading {what}.");
            total += read;
        }
    }

    private void ThrowIfDisposed()
    {
        if (_disposed) throw new ObjectDisposedException(nameof(VpkArchive));
    }

    public void Dispose()
    {
        if (_disposed) return;
        _disposed = true;
        foreach (var stream in _archiveStreams.Values)
            stream.Dispose();
        _archiveStreams.Clear();
        _directoryStream.Dispose();
    }
}
