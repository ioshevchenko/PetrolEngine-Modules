using System.Text.RegularExpressions;
using Microsoft.Win32;

namespace Petrol.SourceMount;

// Standalone Steam discovery helper for the SourceViewer mode (which runs outside the mount
// host and therefore has no InitializeContext). Mirrors the SteamGameDiscovery rules enough
// to find an app folder and its game content subdirectory.
public static partial class SourceInstallLocator
{
    [GeneratedRegex("\"([^\"]+)\"\\s+\"([^\"]*)\"")]
    private static partial Regex VdfPairRegex();

    public static string? FindGameDirectory(string mountId, string gameDirectory, uint steamAppId,
        string? explicitDirectory = null)
    {
        if (!string.IsNullOrWhiteSpace(explicitDirectory))
        {
            var resolved = SourceGameMount.ResolveGameDirectory(explicitDirectory, null, gameDirectory);
            if (resolved is not null) return resolved;
        }

        var envSpecific = Environment.GetEnvironmentVariable(
            $"PETROL_SOURCE_{mountId.ToUpperInvariant()}_DIR");
        if (!string.IsNullOrWhiteSpace(envSpecific))
        {
            var resolved = SourceGameMount.ResolveGameDirectory(envSpecific, null, gameDirectory);
            if (resolved is not null) return resolved;
        }
        var envGeneric = Environment.GetEnvironmentVariable("PETROL_SOURCE_DIR");
        if (!string.IsNullOrWhiteSpace(envGeneric))
        {
            var resolved = SourceGameMount.ResolveGameDirectory(envGeneric, null, gameDirectory);
            if (resolved is not null) return resolved;
        }

        foreach (var library in SteamLibraryRoots())
        {
            var installDirectory = ReadAppInstallDirectory(library, steamAppId);
            if (!string.IsNullOrEmpty(installDirectory))
            {
                var appDirectory = Path.Combine(library, "steamapps", "common", installDirectory);
                var resolved = SourceGameMount.ResolveGameDirectory(null, appDirectory, gameDirectory);
                if (resolved is not null) return resolved;
            }

            var common = Path.Combine(library, "steamapps", "common");
            if (!Directory.Exists(common)) continue;
            try
            {
                foreach (var gameFolder in Directory.EnumerateDirectories(common))
                {
                    var leaf = Path.GetFileName(Path.TrimEndingDirectorySeparator(gameFolder));
                    if (leaf.Equals(gameDirectory, StringComparison.OrdinalIgnoreCase))
                        return Path.GetFullPath(gameFolder);
                    var sub = Path.Combine(gameFolder, gameDirectory);
                    if (Directory.Exists(sub))
                        return Path.GetFullPath(sub);
                }
            }
            catch (IOException)
            {
            }
            catch (UnauthorizedAccessException)
            {
            }
        }
        return null;
    }

    public static IEnumerable<string> SteamLibraryRoots()
    {
        var roots = new HashSet<string>(StringComparer.OrdinalIgnoreCase);

        void AddRoot(string? candidate)
        {
            if (string.IsNullOrWhiteSpace(candidate)) return;
            try
            {
                var full = Path.GetFullPath(candidate.Trim().Trim('"'));
                if (Directory.Exists(Path.Combine(full, "steamapps")) || Directory.Exists(full))
                    roots.Add(full);
            }
            catch (Exception)
            {
            }
        }

        if (OperatingSystem.IsWindows())
        {
            try
            {
                AddRoot(Registry.GetValue(@"HKEY_CURRENT_USER\Software\Valve\Steam", "SteamPath", null) as string);
                AddRoot(Registry.GetValue(@"HKEY_LOCAL_MACHINE\SOFTWARE\WOW6432Node\Valve\Steam",
                    "InstallPath", null) as string);
                AddRoot(Registry.GetValue(@"HKEY_LOCAL_MACHINE\SOFTWARE\Valve\Steam",
                    "InstallPath", null) as string);
            }
            catch (Exception)
            {
            }
            AddRoot(Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ProgramFilesX86),
                "Steam"));
        }
        else if (OperatingSystem.IsLinux())
        {
            var home = Environment.GetFolderPath(Environment.SpecialFolder.UserProfile);
            AddRoot(Path.Combine(home, ".local", "share", "Steam"));
            AddRoot(Path.Combine(home, ".steam", "steam"));
        }
        else if (OperatingSystem.IsMacOS())
        {
            var home = Environment.GetFolderPath(Environment.SpecialFolder.UserProfile);
            AddRoot(Path.Combine(home, "Library", "Application Support", "Steam"));
        }

        foreach (var root in roots.ToArray())
        {
            var vdf = Path.Combine(root, "steamapps", "libraryfolders.vdf");
            if (!File.Exists(vdf)) continue;
            string text;
            try
            {
                text = File.ReadAllText(vdf);
            }
            catch (IOException)
            {
                continue;
            }
            foreach (Match match in VdfPairRegex().Matches(text))
            {
                var key = match.Groups[1].Value;
                var value = match.Groups[2].Value;
                if (key.Equals("path", StringComparison.OrdinalIgnoreCase) ||
                    int.TryParse(key, out _))
                {
                    AddRoot(value);
                }
            }
        }

        return roots;
    }

    private static string? ReadAppInstallDirectory(string library, uint appId)
    {
        if (appId == 0) return null;
        var manifest = Path.Combine(library, "steamapps", $"appmanifest_{appId}.acf");
        if (!File.Exists(manifest)) return null;
        try
        {
            foreach (Match match in VdfPairRegex().Matches(File.ReadAllText(manifest)))
            {
                if (match.Groups[1].Value.Equals("installdir", StringComparison.OrdinalIgnoreCase))
                    return match.Groups[2].Value;
            }
        }
        catch (IOException)
        {
        }
        return null;
    }
}
