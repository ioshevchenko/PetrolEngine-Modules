using System.IO.Compression;

namespace Petrol.SourceMount;

// Read-only virtual filesystem for a Source game install:
//   loose files (highest priority) > embedded BSP pakfile ZIPs > *_dir.vpk archives.
// Paths are normalized to lowercase forward-slash strings, matching how PetrolEngine hashes
// resource paths.
public sealed class SourceFileSystem : IDisposable
{
    private readonly object _lock = new();
    private readonly Dictionary<string, string> _loose = new(StringComparer.OrdinalIgnoreCase);
    private readonly List<VpkArchive> _archives = new();
    private readonly List<EmbeddedPak> _paks = new();
    // Map-local LUMP_PAKFILE override owned by the most recently loaded BSP of this
    // mount. Replacing it keeps two maps from leaking same-named embedded resources
    // into each other instead of accumulating stale paks in the shared filesystem.
    private EmbeddedPak? _mapPak;
    private bool _disposed;

    public int LooseFileCount
    {
        get { lock (_lock) return _loose.Count; }
    }

    public int ArchiveCount
    {
        get { lock (_lock) return _archives.Count; }
    }

    public int PakCount
    {
        get { lock (_lock) return _paks.Count; }
    }

    public static string Normalize(string path)
    {
        ArgumentNullException.ThrowIfNull(path);
        var normalized = path.Replace('\\', '/').Trim();
        while (normalized.Contains("//", StringComparison.Ordinal))
            normalized = normalized.Replace("//", "/", StringComparison.Ordinal);
        return normalized.TrimStart('/').ToLowerInvariant();
    }

    public static SourceFileSystem CreateForGameDirectory(string gameDirectory,
        IEnumerable<string>? extraDirectories = null)
    {
        ArgumentException.ThrowIfNullOrWhiteSpace(gameDirectory);
        if (!Directory.Exists(gameDirectory))
            throw new DirectoryNotFoundException($"Source game directory not found: '{gameDirectory}'.");

        var fs = new SourceFileSystem();
        try
        {
            fs.IndexDirectory(gameDirectory, recurseLoose: true, indexVpks: true);
            if (extraDirectories is not null)
            {
                foreach (var extra in extraDirectories)
                {
                    if (!string.IsNullOrWhiteSpace(extra) && Directory.Exists(extra) &&
                        !Path.GetFullPath(extra).Equals(Path.GetFullPath(gameDirectory),
                            StringComparison.OrdinalIgnoreCase))
                    {
                        fs.IndexDirectory(extra, recurseLoose: true, indexVpks: true);
                    }
                }
            }
            return fs;
        }
        catch
        {
            fs.Dispose();
            throw;
        }
    }

    public void IndexDirectory(string directory, bool recurseLoose = true, bool indexVpks = true)
    {
        ArgumentException.ThrowIfNullOrWhiteSpace(directory);
        var root = Path.GetFullPath(directory);

        if (indexVpks)
        {
            var vpkFiles = Directory.EnumerateFiles(root, "*_dir.vpk", SearchOption.TopDirectoryOnly)
                .OrderBy(path => path, StringComparer.OrdinalIgnoreCase)
                .ToArray();
            foreach (var vpk in vpkFiles)
            {
                lock (_lock)
                {
                    if (_archives.Any(existing => existing.SourcePath.Equals(vpk,
                            StringComparison.OrdinalIgnoreCase)))
                        continue;
                }
                AddVpkArchive(VpkArchive.Open(vpk));
            }
        }

        var options = new EnumerationOptions
        {
            RecurseSubdirectories = recurseLoose,
            IgnoreInaccessible = true,
            AttributesToSkip = FileAttributes.ReparsePoint,
        };
        foreach (var file in Directory.EnumerateFiles(root, "*", options))
        {
            if (file.EndsWith(".vpk", StringComparison.OrdinalIgnoreCase))
                continue;
            var relative = Path.GetRelativePath(root, file);
            AddLooseFile(relative, file);
        }
    }

    public void AddLooseFile(string logicalPath, string diskPath)
    {
        ArgumentException.ThrowIfNullOrWhiteSpace(logicalPath);
        ArgumentException.ThrowIfNullOrWhiteSpace(diskPath);
        lock (_lock)
        {
            _loose.TryAdd(Normalize(logicalPath), Path.GetFullPath(diskPath));
        }
    }

    public void AddVpkArchive(VpkArchive archive)
    {
        ArgumentNullException.ThrowIfNull(archive);
        lock (_lock)
        {
            if (!_archives.Contains(archive))
                _archives.Add(archive);
        }
    }

    public void AddVpk(string directoryVpkPath) => AddVpkArchive(VpkArchive.Open(directoryVpkPath));

    // Adds an embedded LUMP_PAKFILE ZIP (usually from a loaded BSP map). Map pakfiles are
    // searched before the game VPKs and after loose files; the newest map wins.
    public void AddPakFile(byte[] zipBytes)
    {
        ArgumentNullException.ThrowIfNull(zipBytes);
        if (zipBytes.Length == 0) return;
        EmbeddedPak? pak = null;
        try
        {
            pak = new EmbeddedPak(zipBytes);
        }
        catch (InvalidDataException)
        {
            return; // Empty/malformed pakfile lumps are common in maps.
        }
        catch (ArgumentException)
        {
            return;
        }

        lock (_lock)
        {
            if (_disposed) { pak.Dispose(); return; }
            _paks.Insert(0, pak);
        }
    }

    // Replaces the single map-local pakfile for this mount. Used by BSP loading so a
    // previously loaded map's embedded overrides cannot leak into a later map.
    public void SetMapPakFile(byte[] zipBytes)
    {
        ArgumentNullException.ThrowIfNull(zipBytes);
        EmbeddedPak? pak = null;
        if (zipBytes.Length > 0)
        {
            try
            {
                pak = new EmbeddedPak(zipBytes);
            }
            catch (InvalidDataException)
            {
                pak = null; // Empty/malformed pakfile lumps are common in maps.
            }
            catch (ArgumentException)
            {
                pak = null;
            }
        }

        EmbeddedPak? previous = null;
        lock (_lock)
        {
            if (_disposed) { pak?.Dispose(); return; }
            previous = _mapPak;
            _mapPak = pak;
        }
        previous?.Dispose();
    }

    public void ClearMapPakFile() => SetMapPakFile(Array.Empty<byte>());

    public bool Exists(string path)
    {
        var key = Normalize(path);
        lock (_lock)
        {
            if (_loose.ContainsKey(key)) return true;
        }
        if (TryReadPakEntry(key) is not null) return true;

        List<VpkArchive> archives;
        lock (_lock) archives = _archives.ToList();
        foreach (var archive in archives)
        {
            if (archive.Contains(key)) return true;
        }
        return false;
    }

    public byte[]? ReadAllBytes(string path)
    {
        var key = Normalize(path);

        string? diskPath;
        lock (_lock)
        {
            _loose.TryGetValue(key, out diskPath);
        }
        if (diskPath is not null)
        {
            return File.Exists(diskPath) ? File.ReadAllBytes(diskPath) : null;
        }

        var pakBytes = TryReadPakEntry(key);
        if (pakBytes is not null) return pakBytes;

        List<VpkArchive> archives;
        lock (_lock) archives = _archives.ToList();
        foreach (var archive in archives)
        {
            if (archive.TryGetEntry(key, out var entry))
                return archive.ReadEntry(entry);
        }
        return null;
    }

    public IEnumerable<string> EnumerateFiles(string? directoryPrefix = null, string? extension = null)
    {
        var prefix = string.IsNullOrEmpty(directoryPrefix) ? string.Empty : Normalize(directoryPrefix);
        if (prefix.Length > 0 && !prefix.EndsWith('/')) prefix += "/";
        var ext = string.IsNullOrEmpty(extension) ? null : extension.StartsWith('.') ? extension : "." + extension;
        ext = ext?.ToLowerInvariant();

        var paths = new HashSet<string>(StringComparer.OrdinalIgnoreCase);

        lock (_lock)
        {
            foreach (var path in _loose.Keys) paths.Add(path);
            foreach (var archive in _archives)
                foreach (var path in archive.FilePaths)
                    paths.Add(path);
            if (_mapPak is not null)
                foreach (var path in _mapPak.Paths)
                    paths.Add(path);
            foreach (var pak in _paks)
                foreach (var path in pak.Paths)
                    paths.Add(path);
        }

        return paths
            .Where(path => prefix.Length == 0 || path.StartsWith(prefix, StringComparison.OrdinalIgnoreCase))
            .Where(path => ext is null || path.EndsWith(ext, StringComparison.OrdinalIgnoreCase))
            .OrderBy(path => path, StringComparer.Ordinal)
            .ToArray();
    }

    public SourceFileSystem CreatePakOverlay(byte[] zipBytes)
    {
        // Non-owning view that searches `this` and then the overlay pakfile. Useful to
        // inspect a map's embedded content without mutating the shared mount filesystem.
        var overlay = new SourceFileSystem();
        overlay.AddLooseLookup(this);
        var pak = new EmbeddedPak(zipBytes);
        lock (overlay._lock)
        {
            overlay._paks.Add(pak);
        }
        return overlay;
    }

    private readonly List<SourceFileSystem> _parents = new();

    private void AddLooseLookup(SourceFileSystem parent)
    {
        lock (_lock) _parents.Add(parent);
    }

    private byte[]? TryReadPakEntry(string normalizedPath)
    {
        EmbeddedPak? mapPak;
        List<EmbeddedPak> paks;
        lock (_lock)
        {
            mapPak = _mapPak;
            paks = _paks.ToList();
        }
        if (mapPak is not null && mapPak.TryRead(normalizedPath, out var mapBytes))
            return mapBytes;
        foreach (var pak in paks)
        {
            if (pak.TryRead(normalizedPath, out var bytes)) return bytes;
        }

        List<SourceFileSystem> parents;
        lock (_lock) parents = _parents.ToList();
        foreach (var parent in parents)
        {
            var bytes = parent.ReadAllBytes(normalizedPath);
            if (bytes is not null) return bytes;
        }
        return null;
    }

    public void Dispose()
    {
        if (_disposed) return;
        _disposed = true;
        List<VpkArchive> archives;
        List<EmbeddedPak> paks;
        EmbeddedPak? mapPak;
        List<SourceFileSystem> parents;
        lock (_lock)
        {
            archives = _archives.ToList();
            _archives.Clear();
            paks = _paks.ToList();
            _paks.Clear();
            mapPak = _mapPak;
            _mapPak = null;
            parents = _parents.ToList();
            _parents.Clear();
            _loose.Clear();
        }
        foreach (var archive in archives) archive.Dispose();
        mapPak?.Dispose();
        foreach (var pak in paks) pak.Dispose();
        // Overlay children own the pak; parents are not owned.
        _ = parents;
    }

    private sealed class EmbeddedPak : IDisposable
    {
        private readonly MemoryStream _stream;
        private readonly ZipArchive _archive;
        private readonly Dictionary<string, ZipArchiveEntry> _entries =
            new(StringComparer.OrdinalIgnoreCase);
        private readonly object _sync = new();

        public EmbeddedPak(byte[] bytes)
        {
            _stream = new MemoryStream(bytes, writable: false);
            _archive = new ZipArchive(_stream, ZipArchiveMode.Read, leaveOpen: false);
            foreach (var entry in _archive.Entries)
            {
                var name = Normalize(entry.FullName);
                if (name.Length == 0 || name.EndsWith('/')) continue;
                _entries.TryAdd(name, entry);
            }
        }

        public IEnumerable<string> Paths => _entries.Keys;

        public bool TryRead(string normalizedPath, out byte[] bytes)
        {
            lock (_sync)
            {
                if (!_entries.TryGetValue(normalizedPath, out var entry))
                {
                    bytes = Array.Empty<byte>();
                    return false;
                }
                using var input = entry.Open();
                using var output = new MemoryStream();
                input.CopyTo(output);
                bytes = output.ToArray();
                return true;
            }
        }

        public void Dispose()
        {
            _archive.Dispose();
            _stream.Dispose();
        }
    }
}
