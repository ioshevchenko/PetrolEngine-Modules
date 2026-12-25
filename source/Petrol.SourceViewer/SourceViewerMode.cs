using System.Globalization;
using Petrol;
using Petrol.SourceMount;

namespace Petrol.SourceViewer;

public sealed class SourceViewerMode : GameMode
{
    private static readonly (string MountId, string GameDirectory, uint SteamAppId)[] SourceGames =
    [
        ("hl2", "hl2", 220),
        ("cstrike", "cstrike", 240),
        ("portal", "portal", 400),
        ("tf2", "tf", 440),
    ];

    private const float EyeHeight = 64f * 2.54f;
    private const float WalkRadius = 16f * 2.54f;
    private const float StepHeight = 18f * 2.54f;
    private const float WalkGravity = -1800f;
    private const float JumpSpeed = 560f;
    private const float WalkSpeed = 380f;
    private const float NoclipSpeed = 600f;

    private bool _ready;
    private SceneInstance? _instance;
    private Vec3 _position;
    private float _yawDegrees;
    private float _pitchDegrees;
    private Vec3 _velocity;
    private bool _grounded;
    private bool _walkMode = true;

    public override void OnStart()
    {
        DestroyMapInstance();
        Camera.SetFov(90f);

        var args = Environment.GetCommandLineArgs();
        var mapArg = GetOption(args, "--map") ?? Environment.GetEnvironmentVariable("PETROL_SOURCE_MAP");
        var gameDirArg = GetOption(args, "--game-dir");
        var requestedMount = GetOption(args, "--game");
        var requestedMap = NormalizeMapName(mapArg);

        var mounts = Mounts.List();
        var candidates = new List<(string MountId, string GameDirectory, uint SteamAppId)>();
        foreach (var candidate in SourceGames)
        {
            if (!string.IsNullOrWhiteSpace(requestedMount) &&
                !candidate.MountId.Equals(requestedMount, StringComparison.OrdinalIgnoreCase))
                continue;
            MountInfo? info = null;
            foreach (var mountInfo in mounts)
            {
                if (mountInfo.Id.Equals(candidate.MountId, StringComparison.OrdinalIgnoreCase))
                {
                    info = mountInfo;
                    break;
                }
            }
            if (info is not null && info.Value.Installed)
                candidates.Add(candidate);
        }

        if (candidates.Count == 0)
        {
            Engine.Log("SourceViewer: no installed Source game mount found (hl2, cstrike, portal, tf2).");
            return;
        }

        if (!string.IsNullOrWhiteSpace(gameDirArg) && string.IsNullOrWhiteSpace(requestedMount))
        {
            var explicitDir = Path.GetFullPath(gameDirArg);
            var leaf = Path.GetFileName(Path.TrimEndingDirectorySeparator(explicitDir));
            var matched = candidates.FirstOrDefault(candidate =>
                leaf.Equals(candidate.GameDirectory, StringComparison.OrdinalIgnoreCase) ||
                Directory.Exists(Path.Combine(explicitDir, candidate.GameDirectory)));
            if (matched.MountId is not null)
                candidates = [matched];
        }

        SourceFileSystem? fileSystem = null;
        string? mountId = null;
        string? gamePath = null;
        string? mapName = null;
        try
        {
            foreach (var candidate in candidates)
            {
                var path = SourceInstallLocator.FindGameDirectory(candidate.MountId,
                    candidate.GameDirectory, candidate.SteamAppId, gameDirArg);
                if (path is null) continue;
                var sharedDirectories = SourceGameMount.ResolveSharedContentDirectories(path);
                var fs = SourceFileSystem.CreateForGameDirectory(path, sharedDirectories);
                if (string.IsNullOrEmpty(requestedMap))
                {
                    fileSystem = fs;
                    mountId = candidate.MountId;
                    gamePath = path;
                    break;
                }

                if (fs.Exists("maps/" + requestedMap + ".bsp"))
                {
                    fileSystem = fs;
                    mountId = candidate.MountId;
                    gamePath = path;
                    mapName = requestedMap;
                    break;
                }
                fs.Dispose();
            }

            if (fileSystem is null)
            {
                Engine.Log($"SourceViewer: map '{requestedMap}' was not found in any installed Source game.");
                return;
            }

            if (string.IsNullOrEmpty(mapName))
            {
                var availableMaps = fileSystem.EnumerateFiles("maps", ".bsp")
                    .Select(path => Path.GetFileNameWithoutExtension(path))
                    .ToList();
                mapName = availableMaps.FirstOrDefault(name =>
                              !name.StartsWith("background", StringComparison.OrdinalIgnoreCase)) ??
                          availableMaps.FirstOrDefault();
            }
            if (string.IsNullOrEmpty(mapName))
            {
                Engine.Log($"SourceViewer: no BSP maps found in '{gamePath}'.");
                return;
            }

            if (!Mounts.IsMounted(mountId!))
            {
                if (!Mounts.Enable(mountId!))
                {
                    Engine.Log($"SourceViewer: failed to enable mount '{mountId}'.");
                    return;
                }
            }
            Engine.Log($"SourceViewer: mounted '{mountId}'.");

            // Enable HL2 as a lower-priority fallback mount for shared content (for
            // example Portal/CS:S materials and models resolved through mount://hl2).
            if (!string.Equals(mountId, "hl2", StringComparison.OrdinalIgnoreCase) &&
                mounts.Any(info => info.Id.Equals("hl2", StringComparison.OrdinalIgnoreCase) &&
                                   info.Installed) &&
                !Mounts.IsMounted("hl2"))
            {
                Mounts.Enable("hl2", priority: -1);
            }

            var mapResource = "maps/" + mapName;
            var mapUri = "mount://" + mountId + "/" + mapResource;
            var bspBytes = fileSystem.ReadAllBytes(mapResource + ".bsp");
            if (bspBytes is null)
            {
                Engine.Log($"SourceViewer: map '{mapResource}.bsp' was not found.");
                return;
            }

            BspSceneResult bspResult;
            try
            {
                bspResult = BspSceneLoader.Load(bspBytes, mapResource, fileSystem);
            }
            catch (Exception error)
            {
                Engine.Log($"SourceViewer: failed to parse '{mapResource}.bsp': {error.Message}");
                return;
            }

            DestroyMapInstance();
            _instance = Scene.Instantiate(mapUri);
            if (_instance is null)
            {
                Engine.Log($"SourceViewer: Scene.Instantiate('{mapUri}') failed.");
                return;
            }
            var loadedObjects = _instance.Objects;
            var meshCount = loadedObjects.Sum(gameObject => gameObject.MeshCount);

            // info_player_start origin is at the player's feet. _position is the camera/eye, so
            // lift it by the eye height before the first walk update grounds the player.
            _position = new Vec3(bspResult.SpawnPosition.X, bspResult.SpawnPosition.Y,
                bspResult.SpawnPosition.Z + EyeHeight);
            _yawDegrees = bspResult.SpawnYawEngineDegrees;
            _pitchDegrees = Math.Clamp(bspResult.SpawnPitchEngineDegrees, -89f, 89f);
            _velocity = default;
            _grounded = false;
            _walkMode = true;
            _ready = true;
            Input.SetMouseCapture(true);
            ApplyCamera();

            Engine.Log($"SourceViewer: loaded '{mapResource}' " +
                       $"(faces={bspResult.RenderedFaceCount}, objects={loadedObjects.Count}, " +
                       $"meshes={meshCount}, spawn={FormatVec(bspResult.SpawnPosition)}).");
        }
        finally
        {
            fileSystem?.Dispose();
        }
    }

    public override void OnUpdate(float dt)
    {
        if (!_ready) return;

        if (Input.IsKeyPressed("Escape") || Input.IsKeyPressed("Esc"))
        {
            _ready = false;
            DestroyMapInstance();
            Input.SetMouseCapture(false);
            Engine.RequestQuit();
            return;
        }

        if (Input.IsKeyPressed("V") || Input.IsKeyPressed("N"))
        {
            _walkMode = !_walkMode;
            _velocity = default;
            _grounded = false;
            Engine.Log($"SourceViewer: camera mode {(_walkMode ? "walk" : "noclip")}.");
        }

        var mouse = Input.GetMouseDelta();
        const float lookSensitivity = 0.12f;
        _yawDegrees -= mouse.X * lookSensitivity;
        _pitchDegrees = Math.Clamp(_pitchDegrees - mouse.Y * lookSensitivity, -89f, 89f);

        var rotation = QuaternionFromYawPitch(_yawDegrees, _pitchDegrees);
        var forward = Rotate(rotation, new Vec3(0f, 1f, 0f));

        if (Input.IsKeyPressed("E"))
        {
            if (Scene.TryInteract(_position, forward, 200f))
            {
                Engine.Log("SourceViewer: interacted.");
            }
            else if (Physics.Raycast(_position, forward, 200f) is { } hit)
            {
                var hitName = hit.GameObject?.Name ?? "<null>";
                var hasInteractable = hit.GameObject?.GetComponent<IInteractable>() is not null;
                Engine.Log($"SourceViewer: E hit '{hitName}' at {hit.Distance:F1}cm (interactable={hasInteractable}).");
            }
            else
            {
                Engine.Log("SourceViewer: E hit nothing within 200cm.");
            }
        }

        if (_walkMode)
            UpdateWalk(dt);
        else
            UpdateNoclip(dt, rotation);

        ApplyCamera();
    }

    private void UpdateNoclip(float dt, Quat rotation)
    {
        var forward = Rotate(rotation, new Vec3(0f, 1f, 0f));
        var right = Rotate(rotation, new Vec3(1f, 0f, 0f));
        var move = new Vec3(0f, 0f, 0f);
        if (Input.IsKeyDown("W") || Input.IsKeyDown("Up")) move = Add(move, forward);
        if (Input.IsKeyDown("S") || Input.IsKeyDown("Down")) move = Add(move, Scale(forward, -1f));
        if (Input.IsKeyDown("D") || Input.IsKeyDown("Right")) move = Add(move, right);
        if (Input.IsKeyDown("A") || Input.IsKeyDown("Left")) move = Add(move, Scale(right, -1f));
        if (Input.IsKeyDown("Space")) move = Add(move, new Vec3(0f, 0f, 1f));
        if (Input.IsKeyDown("Left Ctrl") || Input.IsKeyDown("Left Control") || Input.IsKeyDown("C"))
            move = Add(move, new Vec3(0f, 0f, -1f));

        var magnitude = MathF.Sqrt(move.X * move.X + move.Y * move.Y + move.Z * move.Z);
        if (magnitude > 1e-5f)
        {
            var speed = NoclipSpeed;
            if (Input.IsKeyDown("Left Shift") || Input.IsKeyDown("Right Shift")) speed *= 3f;
            var scale = speed * dt / magnitude;
            _position = new Vec3(_position.X + move.X * scale,
                _position.Y + move.Y * scale, _position.Z + move.Z * scale);
        }
        _velocity = default;
        _grounded = false;
    }

    private void UpdateWalk(float dt)
    {
        var yawOnly = QuaternionFromYawPitch(_yawDegrees, 0f);
        var forward = Rotate(yawOnly, new Vec3(0f, 1f, 0f));
        var right = Rotate(yawOnly, new Vec3(1f, 0f, 0f));
        var move = new Vec3(0f, 0f, 0f);
        if (Input.IsKeyDown("W") || Input.IsKeyDown("Up")) move = Add(move, forward);
        if (Input.IsKeyDown("S") || Input.IsKeyDown("Down")) move = Add(move, Scale(forward, -1f));
        if (Input.IsKeyDown("D") || Input.IsKeyDown("Right")) move = Add(move, right);
        if (Input.IsKeyDown("A") || Input.IsKeyDown("Left")) move = Add(move, Scale(right, -1f));

        var magnitude = MathF.Sqrt(move.X * move.X + move.Y * move.Y + move.Z * move.Z);
        if (magnitude > 1e-5f)
        {
            var speed = WalkSpeed;
            if (Input.IsKeyDown("Left Shift") || Input.IsKeyDown("Right Shift")) speed *= 1.8f;
            var dir = Scale(move, 1f / magnitude);
            var moveDistance = speed * dt;
            var allowed = moveDistance;
            var feetZ = _position.Z - EyeHeight;
            // Probe forward at step height (lets low steps pass) and at chest height (walls stop).
            foreach (var probeHeight in new[] { StepHeight + 2f, EyeHeight * 0.55f })
            {
                var origin = new Vec3(_position.X, _position.Y, feetZ + probeHeight);
                var hit = Physics.Raycast(origin, dir, moveDistance + WalkRadius + 0.5f);
                if (hit is not { } h) continue;
                allowed = MathF.Min(allowed, MathF.Max(0f, h.Distance - WalkRadius - 0.5f));
            }
            _position = new Vec3(_position.X + dir.X * allowed,
                _position.Y + dir.Y * allowed, _position.Z);
        }

        var oldEyeZ = _position.Z;
        var velocityZ = _velocity.Z;
        if (_grounded && Input.IsKeyPressed("Space"))
        {
            velocityZ = JumpSpeed;
            _grounded = false;
        }
        velocityZ += WalkGravity * dt;
        var nextZ = oldEyeZ + velocityZ * dt;

        if (velocityZ > 0f)
        {
            var ceiling = Physics.Raycast(_position, new Vec3(0f, 0f, 1f),
                velocityZ * dt + WalkRadius);
            if (ceiling is { } roof)
            {
                var maxEye = roof.Point.Z - WalkRadius;
                if (maxEye < nextZ)
                {
                    nextZ = MathF.Max(oldEyeZ, maxEye);
                    velocityZ = 0f;
                }
            }
        }

        var grounded = false;
        if (velocityZ <= 0f)
        {
            // Sweep from the previous eye height down past the new feet position. This catches
            // the floor even on a fast fall or step-down instead of only probing below nextZ.
            var probeLength = EyeHeight + MathF.Max(0f, oldEyeZ - nextZ) + 1f;
            var ground = Physics.Raycast(_position, new Vec3(0f, 0f, -1f), probeLength);
            if (ground is { } floor)
            {
                var groundEye = floor.Point.Z + EyeHeight;
                if (groundEye <= oldEyeZ + StepHeight + 0.5f)
                {
                    nextZ = groundEye;
                    velocityZ = 0f;
                    grounded = true;
                }
            }
        }

        _grounded = grounded;
        _velocity = new Vec3(0f, 0f, velocityZ);
        _position = new Vec3(_position.X, _position.Y, nextZ);
    }

    public override void OnSessionReset()
    {
        _ready = false;
        DestroyMapInstance();
        Input.SetMouseCapture(false);
    }

    public override void OnShutdown()
    {
        _ready = false;
        DestroyMapInstance();
        Input.SetMouseCapture(false);
    }

    private void DestroyMapInstance()
    {
        if (_instance is null) return;
        _instance.Destroy();
        _instance = null;
    }

    private void ApplyCamera()
    {
        var rotation = QuaternionFromYawPitch(_yawDegrees, _pitchDegrees);
        Camera.SetTransform(_position, rotation);
    }

    private static string? GetOption(string[] args, string option)
    {
        for (var i = 1; i < args.Length; i++)
        {
            var arg = args[i];
            if (arg.Equals(option, StringComparison.OrdinalIgnoreCase) && i + 1 < args.Length)
                return args[i + 1];
            if (arg.StartsWith(option + "=", StringComparison.OrdinalIgnoreCase))
                return arg[(option.Length + 1)..];
        }
        return null;
    }

    private static string NormalizeMapName(string? map)
    {
        if (string.IsNullOrWhiteSpace(map)) return string.Empty;
        var normalized = map.Trim().Replace('\\', '/').ToLowerInvariant();
        if (normalized.EndsWith(".bsp", StringComparison.Ordinal))
            normalized = normalized[..^4];
        if (normalized.StartsWith("maps/", StringComparison.Ordinal))
            normalized = normalized["maps/".Length..];
        return normalized.Trim('/');
    }

    private static Quat QuaternionFromYawPitch(float yawDegrees, float pitchDegrees)
    {
        var halfYaw = yawDegrees * MathF.PI / 360f;
        var halfPitch = pitchDegrees * MathF.PI / 360f;
        var qYaw = new Quat(0f, 0f, MathF.Sin(halfYaw), MathF.Cos(halfYaw));
        var qPitch = new Quat(MathF.Sin(halfPitch), 0f, 0f, MathF.Cos(halfPitch));
        return Multiply(qYaw, qPitch);
    }

    private static Quat Multiply(Quat a, Quat b) => new(
        a.W * b.X + a.X * b.W + a.Y * b.Z - a.Z * b.Y,
        a.W * b.Y - a.X * b.Z + a.Y * b.W + a.Z * b.X,
        a.W * b.Z + a.X * b.Y - a.Y * b.X + a.Z * b.W,
        a.W * b.W - a.X * b.X - a.Y * b.Y - a.Z * b.Z);

    private static Vec3 Rotate(Quat q, Vec3 v)
    {
        var qv = new Vec3(q.X, q.Y, q.Z);
        var t = Scale(Cross(qv, v), 2f);
        return Add(Add(v, Scale(t, q.W)), Cross(qv, t));
    }

    private static Vec3 Cross(Vec3 a, Vec3 b) => new(
        a.Y * b.Z - a.Z * b.Y,
        a.Z * b.X - a.X * b.Z,
        a.X * b.Y - a.Y * b.X);

    private static Vec3 Add(Vec3 a, Vec3 b) => new(a.X + b.X, a.Y + b.Y, a.Z + b.Z);
    private static Vec3 Scale(Vec3 v, float s) => new(v.X * s, v.Y * s, v.Z * s);

    private static string FormatVec(Vec3 v) => string.Create(CultureInfo.InvariantCulture,
        $"({v.X:0.0}, {v.Y:0.0}, {v.Z:0.0})");
}
