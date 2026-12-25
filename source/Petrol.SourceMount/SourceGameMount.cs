using Petrol;

namespace Petrol.SourceMount;

// Base GameMount for Source-engine games. Mounting only indexes the VPK directory trees and
// loose files; VTF/VMT/BSP parsing stays lazy behind resource loaders.
public abstract class SourceGameMount : BaseGameMount
{
    private string? _gameDirectory;
    private SourceFileSystem? _fileSystem;
    // Read-only lookup overlay used while parsing BSP content: it can see shared
    // HL2/platform files (for prop models and VMTs) without registering them as
    // resources owned by this mount, so runtime dependencies still resolve through
    // mount://hl2 with canonical identity.
    private SourceFileSystem? _parseFileSystem;
    private volatile bool _unmounted;

    protected abstract string GameDirectory { get; }

    public override string? InstallDirectory => _gameDirectory;

    public override void Initialize(InitializeContext context)
    {
        ArgumentNullException.ThrowIfNull(context);
        var overrideDir = context.GetOverrideDirectory(Ident);
        var appDir = context.GetAppDirectory(SteamAppId);
        _gameDirectory = ResolveGameDirectory(overrideDir, appDir, GameDirectory);
    }

    // Resolves the content folder (e.g. ".../Half-Life 2/hl2") from an override path or the
    // Steam application folder, accepting either the app root with the game subfolder or a
    // direct content folder path.
    public static string? ResolveGameDirectory(string? overrideDirectory, string? appDirectory,
        string gameDirectory)
    {
        ArgumentException.ThrowIfNullOrWhiteSpace(gameDirectory);
        foreach (var candidate in new[] { overrideDirectory, appDirectory })
        {
            if (string.IsNullOrWhiteSpace(candidate)) continue;
            if (!Directory.Exists(candidate)) continue;

            var subfolder = Path.Combine(candidate, gameDirectory);
            if (Directory.Exists(subfolder))
                return Path.GetFullPath(subfolder);

            var trimmed = Path.TrimEndingDirectorySeparator(Path.GetFullPath(candidate));
            var leaf = Path.GetFileName(trimmed);
            if (leaf.Equals(gameDirectory, StringComparison.OrdinalIgnoreCase))
                return trimmed;

            // Also accept a direct content directory with an arbitrary folder name.
            var hasMaps = Directory.Exists(Path.Combine(trimmed, "maps"));
            var hasVpk = Directory.EnumerateFiles(trimmed, "*_dir.vpk",
                SearchOption.TopDirectoryOnly).Any();
            if (hasMaps || hasVpk)
                return trimmed;
        }
        return null;
    }

    // Source games mount shared base content from sibling "platform" and "hl2" folders
    // (for example Portal and Counter-Strike: Source load HL2 prop models from ../hl2).
    public static IReadOnlyList<string> ResolveSharedContentDirectories(string gameDirectory)
    {
        ArgumentException.ThrowIfNullOrWhiteSpace(gameDirectory);
        var extraDirectories = new List<string>();
        var parent = Directory.GetParent(gameDirectory)?.FullName;
        if (string.IsNullOrEmpty(parent)) return extraDirectories;
        var gameFullPath = Path.GetFullPath(gameDirectory);
        foreach (var sharedName in new[] { "platform", "hl2" })
        {
            var shared = Path.Combine(parent, sharedName);
            if (!Directory.Exists(shared)) continue;
            if (Path.GetFullPath(shared).Equals(gameFullPath, StringComparison.OrdinalIgnoreCase))
                continue;
            extraDirectories.Add(shared);
        }
        return extraDirectories;
    }

    // Directories that belong intrinsically to this game content (shared platform base).
    // Sibling game content such as "hl2" is intentionally owned by its own mount so
    // Portal/CS:S dependencies fall back to mount://hl2 with canonical identity instead of
    // duplicating HL2 files inside every game mount.
    public static IReadOnlyList<string> ResolveMountedContentDirectories(string gameDirectory)
    {
        ArgumentException.ThrowIfNullOrWhiteSpace(gameDirectory);
        var result = new List<string>();
        foreach (var shared in ResolveSharedContentDirectories(gameDirectory))
        {
            var leaf = Path.GetFileName(Path.TrimEndingDirectorySeparator(shared));
            if (leaf.Equals("hl2", StringComparison.OrdinalIgnoreCase)) continue;
            result.Add(shared);
        }
        return result;
    }

    public override void Mount(MountContext context)
    {
        ArgumentNullException.ThrowIfNull(context);
        if (string.IsNullOrEmpty(_gameDirectory) || !Directory.Exists(_gameDirectory))
            throw new InvalidOperationException($"Source mount '{Ident}' is not initialized or installed.");

        _unmounted = false;
        RegisterSourceComponents(context);
        var gameDirectory = _gameDirectory;
        var extraDirectories = ResolveMountedContentDirectories(gameDirectory);

        var fileSystem = SourceFileSystem.CreateForGameDirectory(gameDirectory, extraDirectories);
        _fileSystem = fileSystem;
        try
        {
            var parseFileSystem = SourceFileSystem.CreateForGameDirectory(
                gameDirectory, ResolveSharedContentDirectories(gameDirectory));
            _parseFileSystem = parseFileSystem;
            foreach (var logicalPath in fileSystem.EnumerateFiles())
            {
                if (logicalPath.EndsWith(".vtf", StringComparison.Ordinal))
                {
                    var resourcePath = logicalPath[..^4];
                    var sourcePath = logicalPath;
                    context.RegisterResourceLoader(ResourceType.Texture, resourcePath, () =>
                        LoadTexture(fileSystem, sourcePath));
                }
                else if (logicalPath.EndsWith(".vmt", StringComparison.Ordinal))
                {
                    var resourcePath = logicalPath[..^4];
                    context.RegisterResourceLoader(ResourceType.Material, resourcePath, () =>
                        LoadMaterial(fileSystem, resourcePath));
                }
                else if (logicalPath.StartsWith("maps/", StringComparison.Ordinal) &&
                         logicalPath.EndsWith(".bsp", StringComparison.Ordinal))
                {
                    var resourcePath = logicalPath[..^4];
                    var bspPath = logicalPath;
                    context.RegisterResourceLoader(ResourceType.Scene, resourcePath, () =>
                        LoadScene(parseFileSystem, resourcePath));
                    context.RegisterResourceLoader(ResourceType.Texture, resourcePath + "_lightmap", () =>
                        LoadLightmapTexture(parseFileSystem, resourcePath, bspPath));
                }
                else if (logicalPath.EndsWith(".mdl", StringComparison.Ordinal))
                {
                    var resourcePath = logicalPath[..^4];
                    var mdlPath = logicalPath;
                    context.RegisterResourceLoader(ResourceType.Model, resourcePath, () =>
                        LoadModel(fileSystem, mdlPath));
                }
            }
        }
        catch
        {
            fileSystem.Dispose();
            _fileSystem = null;
            _parseFileSystem?.Dispose();
            _parseFileSystem = null;
            throw;
        }
    }

    private static void RegisterSourceComponents(MountContext context)
    {
        context.RegisterComponent<SlidingDoor>("source.func_door", SlidingDoor.Configure);
        context.RegisterComponent<SlidingDoor>("source.sliding_door", SlidingDoor.Configure);
        context.RegisterComponent<RotatingDoor>("source.func_door_rotating",
            RotatingDoor.Configure);
        context.RegisterComponent<RotatingDoor>("source.rotating_door", RotatingDoor.Configure);
        context.RegisterComponent<SourceButton>("source.func_button", SourceButton.Configure);
        context.RegisterComponent<SourceButton>("source.button", SourceButton.Configure);
        context.RegisterComponent<TriggerVolume>("source.trigger_once",
            (component, reader) =>
            {
                component.Once = true;
                TriggerVolume.Configure(component, reader);
            });
        context.RegisterComponent<TriggerVolume>("source.trigger_multiple",
            TriggerVolume.Configure);
        context.RegisterComponent<TriggerVolume>("source.trigger_volume",
            TriggerVolume.Configure);
        context.RegisterComponent<LogicRelay>("source.logic_relay", LogicRelay.Configure);
        context.RegisterComponent<LogicTimer>("source.logic_timer", LogicTimer.Configure);
        context.RegisterComponent<Breakable>("source.func_breakable", Breakable.Configure);
        context.RegisterComponent<Breakable>("source.breakable", Breakable.Configure);
        context.RegisterComponent<SourceIoBinding>("source.io_binding", SourceIoBinding.Configure);
        context.RegisterComponent<SourceIoBinding>("source.io", SourceIoBinding.Configure);
    }

    private BuiltResource? LoadTexture(SourceFileSystem fileSystem, string vtfPath)
    {
        if (_unmounted) return null;
        var bytes = fileSystem.ReadAllBytes(vtfPath)
            ?? throw new FileNotFoundException($"VTF '{vtfPath}' was not found.");
        return VtfDecoder.Decode(bytes).Build();
    }

    private BuiltResource? LoadMaterial(SourceFileSystem fileSystem, string materialResourcePath)
    {
        if (_unmounted) return null;
        return VmtParser.LoadMaterial(fileSystem, materialResourcePath, materialResourcePath).Build();
    }

    private BuiltResource? LoadScene(SourceFileSystem fileSystem, string mapResourcePath)
    {
        if (_unmounted) return null;
        var bytes = fileSystem.ReadAllBytes(mapResourcePath + ".bsp")
            ?? throw new FileNotFoundException($"BSP '{mapResourcePath}.bsp' was not found.");
        return BspSceneLoader.Load(bytes, mapResourcePath, fileSystem).Scene.Build();
    }

    private BuiltResource? LoadLightmapTexture(SourceFileSystem fileSystem,
        string mapResourcePath, string bspPath)
    {
        if (_unmounted) return null;
        var bytes = fileSystem.ReadAllBytes(bspPath);
        return bytes is null ? null : BspSceneLoader.LoadLightmapTexture(bytes, mapResourcePath);
    }

    private BuiltResource? LoadModel(SourceFileSystem fileSystem, string mdlPath)
    {
        if (_unmounted) return null;
        return MdlLoader.LoadModel(fileSystem, mdlPath).Build();
    }

    public override void Unmount()
    {
        _unmounted = true;
        _fileSystem?.Dispose();
        _fileSystem = null;
        _parseFileSystem?.Dispose();
        _parseFileSystem = null;
    }
}

public sealed class HalfLife2Mount : SourceGameMount
{
    public override string Ident => "hl2";
    public override string Title => "Half-Life 2";
    public override uint SteamAppId => 220;
    protected override string GameDirectory => "hl2";
}

public sealed class CounterStrikeSourceMount : SourceGameMount
{
    public override string Ident => "cstrike";
    public override string Title => "Counter-Strike: Source";
    public override uint SteamAppId => 240;
    protected override string GameDirectory => "cstrike";
}

public sealed class PortalMount : SourceGameMount
{
    public override string Ident => "portal";
    public override string Title => "Portal";
    public override uint SteamAppId => 400;
    protected override string GameDirectory => "portal";
}

public sealed class TeamFortress2Mount : SourceGameMount
{
    public override string Ident => "tf2";
    public override string Title => "Team Fortress 2";
    public override uint SteamAppId => 440;
    protected override string GameDirectory => "tf";
}
