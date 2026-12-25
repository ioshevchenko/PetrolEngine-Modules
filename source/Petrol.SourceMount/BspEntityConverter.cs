using System.Globalization;
using Petrol;

namespace Petrol.SourceMount;

// Converts parsed LUMP_ENTITIES records into neutral SceneBuilder entities/components and
// wires Source entity outputs into managed component events via SourceIoBinding.
public static class BspEntityConverter
{
    private static readonly HashSet<string> LogicOnlyClasses = new(StringComparer.OrdinalIgnoreCase)
    {
        "logic_relay",
        "logic_timer",
        "logic_auto",
    };

    private static readonly HashSet<string> BrushInteractiveClasses =
        new(StringComparer.OrdinalIgnoreCase)
        {
            "func_door",
            "func_door_rotating",
            "func_movelinear",
            "func_button",
            "func_rot_button",
            "func_breakable",
            "trigger_once",
            "trigger_multiple",
            "func_wall",
            "func_brush",
        };

    private static readonly HashSet<string> LogicalClasses = new(StringComparer.OrdinalIgnoreCase)
    {
        "func_door",
        "func_door_rotating",
        "func_movelinear",
        "func_button",
        "func_rot_button",
        "func_breakable",
        "trigger_once",
        "trigger_multiple",
        "logic_relay",
        "logic_timer",
    };

    public static bool TryGetModelIndex(string? model, out int modelIndex)
    {
        modelIndex = -1;
        if (string.IsNullOrWhiteSpace(model)) return false;
        var text = model.Trim();
        if (!text.StartsWith('*')) return false;
        return int.TryParse(text.AsSpan(1), NumberStyles.Integer, CultureInfo.InvariantCulture,
            out modelIndex) && modelIndex > 0;
    }

    public static bool IsLogicalEntity(string className) => LogicalClasses.Contains(className);

    public static bool IsLogicOnlyEntity(string className) => LogicOnlyClasses.Contains(className);

    public static bool IsBrushInteractiveClass(string className) =>
        BrushInteractiveClasses.Contains(className);

    public static IReadOnlyList<BspOutput> ParseOutputs(BspEntity entity) =>
        SourceIoWiring.ParseOutputs(entity);

    public static SceneEntityBuilder ConvertEntity(SceneBuilder scene, BspEntity source,
        int index = 0)
    {
        ArgumentNullException.ThrowIfNull(scene);
        ArgumentNullException.ThrowIfNull(source);
        var entity = CreatePlainEntity(scene, source, index);
        ConfigureEntity(entity, source);
        return entity;
    }

    public static IReadOnlyList<SceneEntityBuilder> Convert(SceneBuilder scene,
        IReadOnlyList<BspEntity> entities,
        Func<BspEntity, int, SceneEntityBuilder?>? createBrushEntity = null,
        IReadOnlyDictionary<string, List<SceneEntityBuilder>>? extraTargets = null,
        bool includeLogicEntities = true,
        Func<BspEntity, float>? computeDoorDistance = null) =>
        ConvertEntities(scene, entities, createBrushEntity, extraTargets, includeLogicEntities,
            computeDoorDistance);

    public static string EntityId(BspEntity entity, int index)
    {
        ArgumentNullException.ThrowIfNull(entity);
        if (entity.KeyValues.TryGetValue("targetname", out var targetName) &&
            !string.IsNullOrWhiteSpace(targetName))
            return targetName.Trim();
        var className = string.IsNullOrWhiteSpace(entity.ClassName)
            ? "entity" : entity.ClassName.ToLowerInvariant();
        return $"{className}_{index}";
    }

    // Converts brush entities and logic/interactive entities. The optional callback builds
    // the geometry/collider entity for a brush entity (model "*N"); when it is null a plain
    // entity with the Source origin is created.
    public static IReadOnlyList<SceneEntityBuilder> ConvertEntities(
        SceneBuilder scene,
        IReadOnlyList<BspEntity> entities,
        Func<BspEntity, int, SceneEntityBuilder?>? createBrushEntity = null,
        IReadOnlyDictionary<string, List<SceneEntityBuilder>>? extraTargets = null,
        bool includeLogicEntities = true,
        Func<BspEntity, float>? computeDoorDistance = null)
    {
        ArgumentNullException.ThrowIfNull(scene);
        ArgumentNullException.ThrowIfNull(entities);
        var created = new List<SceneEntityBuilder>();
        var allBuilders = new List<(BspEntity Source, SceneEntityBuilder Builder)>();

        for (var i = 0; i < entities.Count; i++)
        {
            var source = entities[i];
            if (source is null) continue;
            var className = source.ClassName;
            if (className.Equals("worldspawn", StringComparison.OrdinalIgnoreCase)) continue;
            if (className.StartsWith("prop_", StringComparison.OrdinalIgnoreCase) ||
                className.Equals("light", StringComparison.OrdinalIgnoreCase) ||
                className.Equals("light_environment", StringComparison.OrdinalIgnoreCase) ||
                className.StartsWith("info_", StringComparison.OrdinalIgnoreCase) ||
                className.StartsWith("env_", StringComparison.OrdinalIgnoreCase) ||
                className.Equals("func_detail", StringComparison.OrdinalIgnoreCase))
                continue;

            var hasBrushModel = source.KeyValues.TryGetValue("model", out var modelText) &&
                                TryGetModelIndex(modelText, out _);
            SceneEntityBuilder? builder = null;
            if (hasBrushModel)
            {
                builder = createBrushEntity is not null
                    ? createBrushEntity(source, i)
                    : CreatePlainEntity(scene, source, i);
            }
            else if (includeLogicEntities &&
                     (IsLogicalEntity(className) || IsLogicOnlyEntity(className)))
            {
                builder = CreatePlainEntity(scene, source, i);
            }
            else if (!includeLogicEntities && IsLogicalEntity(className))
            {
                builder = CreatePlainEntity(scene, source, i);
            }
            if (builder is null) continue;
            created.Add(builder);
            allBuilders.Add((source, builder));
            ConfigureEntity(builder, source, computeDoorDistance);
        }

        var targetsByName = new Dictionary<string, List<SceneEntityBuilder>>(
            StringComparer.OrdinalIgnoreCase);
        void AddTarget(string? name, SceneEntityBuilder builder)
        {
            if (string.IsNullOrWhiteSpace(name)) return;
            var key = name.Trim();
            if (!targetsByName.TryGetValue(key, out var list))
            {
                list = new List<SceneEntityBuilder>();
                targetsByName[key] = list;
            }
            if (!list.Contains(builder)) list.Add(builder);
        }
        if (extraTargets is not null)
        {
            foreach (var pair in extraTargets)
            {
                if (string.IsNullOrWhiteSpace(pair.Key)) continue;
                foreach (var targetBuilder in pair.Value)
                    AddTarget(pair.Key, targetBuilder);
            }
        }
        foreach (var pair in allBuilders)
        {
            if (pair.Source.KeyValues.TryGetValue("targetname", out var targetName))
                AddTarget(targetName, pair.Builder);
        }
        foreach (var builder in scene.Entities)
        {
            if (!string.IsNullOrWhiteSpace(builder.Id))
                AddTarget(builder.Id, builder);
        }

        foreach (var (source, builder) in allBuilders)
        {
            SourceIoWiring.AddBindings(builder, source, targetsByName);
            if (source.KeyValues.TryGetValue("parentname", out var parentName) &&
                !string.IsNullOrWhiteSpace(parentName) &&
                targetsByName.TryGetValue(parentName.Trim(), out var parents))
            {
                foreach (var parent in parents)
                {
                    if (parent is null || ReferenceEquals(parent, builder) || parent.LocalId == 0)
                        continue;
                    builder.ParentLocalId = parent.LocalId;
                    break;
                }
            }
        }
        return created;
    }

    private static SceneEntityBuilder CreatePlainEntity(SceneBuilder scene, BspEntity source,
        int index)
    {
        var entity = scene.AddEntity(EntityId(source, index));
        entity.SourcePath = "entities/" + (source.ClassName ?? "entity");
        var origin = source.Origin ?? ParseVec3(Get(source, "origin")) ?? default;
        var angles = source.Angles ?? ParseVec3(Get(source, "angles")) ?? default;
        var position = new Vec3(origin.X * BspSceneLoader.SourceUnitsToEngine,
            origin.Y * BspSceneLoader.SourceUnitsToEngine,
            origin.Z * BspSceneLoader.SourceUnitsToEngine);
        entity.Position = position;
        entity.Root.Position = position;
        entity.Rotation = QuatFromSourceAngles(angles);
        entity.Root.Rotation = entity.Rotation;
        return entity;
    }

    public static Vec3 ComputeMovedir(BspEntity source)
    {
        var movedirAngles = ParseVec3(Get(source, "movedir")) ??
                            ParseVec3(Get(source, "angles")) ?? new Vec3(-90f, 0f, 0f);
        return DirectionFromSourceAngles(movedirAngles);
    }

    public static void ConfigureEntity(SceneEntityBuilder entity, BspEntity source,
        Func<BspEntity, float>? computeDoorDistance = null)
    {
        ArgumentNullException.ThrowIfNull(entity);
        ArgumentNullException.ThrowIfNull(source);
        var className = source.ClassName.ToLowerInvariant();
        var targetName = Get(source, "targetname") ?? string.Empty;
        switch (className)
        {
        case "func_door":
        case "func_movelinear":
        {
            var component = entity.AddComponent("source.func_door");
            component.Set("targetname", targetName);
            component.Set("movedir", ComputeMovedir(source));
            component.Set("speed", ParseFloat(Get(source, "speed"), 100f));
            component.Set("lip", ParseFloat(Get(source, "lip"), 0f) * BspSceneLoader.SourceUnitsToEngine);
            component.Set("wait", ParseFloat(Get(source, "wait"), 3f));
            var spawnFlags = ParseInt(Get(source, "spawnflags"), 0);
            component.Set("spawnflags", spawnFlags);
            component.Set("useOpens", true);
            if (TryGet(source, "movedistance", out var moveDist))
                component.Set("distance", ParseFloat(moveDist, 100f) * BspSceneLoader.SourceUnitsToEngine);
            else if (TryGet(source, "distance", out var distance))
                component.Set("distance", ParseFloat(distance, 100f));
            else if (computeDoorDistance is not null)
            {
                var computed = computeDoorDistance(source);
                if (computed > 0f) component.Set("distance", computed);
            }
            break;
        }
        case "func_door_rotating":
        case "prop_door_rotating":
        {
            var component = entity.AddComponent("source.func_door_rotating");
            component.Set("targetname", targetName);
            component.Set("distance", ParseFloat(Get(source, "distance"), 90f));
            component.Set("speed", ParseFloat(Get(source, "speed"), 100f));
            component.Set("wait", ParseFloat(Get(source, "wait"), 3f));
            var spawnFlags = ParseInt(Get(source, "spawnflags"), 0);
            component.Set("spawnflags", spawnFlags);
            component.Set("useOpens", true);
            break;
        }
        case "func_button":
        case "func_rot_button":
        {
            var component = entity.AddComponent("source.func_button");
            component.Set("targetname", targetName);
            component.Set("wait", ParseFloat(Get(source, "wait"), 1f));
            component.Set("spawnflags", ParseInt(Get(source, "spawnflags"), 0));
            break;
        }
        case "func_breakable":
        {
            var component = entity.AddComponent("source.func_breakable");
            component.Set("targetname", targetName);
            component.Set("health", ParseInt(Get(source, "health"), 0));
            component.Set("spawnflags", ParseInt(Get(source, "spawnflags"), 0));
            break;
        }
        case "trigger_once":
        case "trigger_multiple":
        {
            var component = entity.AddComponent(
                className == "trigger_once" ? "source.trigger_once" : "source.trigger_multiple");
            component.Set("targetname", targetName);
            component.Set("once", className == "trigger_once");
            component.Set("wait", ParseFloat(Get(source, "wait"), 0f));
            break;
        }
        case "logic_relay":
        {
            var component = entity.AddComponent("source.logic_relay");
            component.Set("targetname", targetName);
            component.Set("startDisabled", ParseBool(Get(source, "StartDisabled"), false));
            break;
        }
        case "logic_timer":
        {
            var component = entity.AddComponent("source.logic_timer");
            component.Set("targetname", targetName);
            component.Set("refireTime",
                ParseFloat(Get(source, "refiretime") ?? Get(source, "refire_time"), 1f));
            component.Set("startDisabled", ParseBool(Get(source, "StartDisabled"), false));
            break;
        }
        }
    }

    private static bool TryGet(BspEntity entity, string key, out string value) =>
        entity.KeyValues.TryGetValue(key, out value!);

    private static string? Get(BspEntity entity, string key) =>
        entity.KeyValues.TryGetValue(key, out var value) ? value : null;

    private static float ParseFloat(string? text, float fallback) =>
        !string.IsNullOrWhiteSpace(text) &&
        float.TryParse(text.Trim(), NumberStyles.Float, CultureInfo.InvariantCulture,
            out var value) && float.IsFinite(value)
            ? value
            : fallback;

    private static int ParseInt(string? text, int fallback) =>
        !string.IsNullOrWhiteSpace(text) &&
        int.TryParse(text.Trim(), NumberStyles.Integer, CultureInfo.InvariantCulture,
            out var value)
            ? value
            : fallback;

    private static bool ParseBool(string? text, bool fallback)
    {
        if (string.IsNullOrWhiteSpace(text)) return fallback;
        var trimmed = text.Trim();
        if (int.TryParse(trimmed, NumberStyles.Integer, CultureInfo.InvariantCulture,
                out var number))
            return number != 0;
        return trimmed.Equals("true", StringComparison.OrdinalIgnoreCase) ||
               trimmed.Equals("yes", StringComparison.OrdinalIgnoreCase);
    }

    private static Vec3? ParseVec3(string? text)
    {
        if (string.IsNullOrWhiteSpace(text)) return null;
        var parts = text.Split((char[]?)null, StringSplitOptions.RemoveEmptyEntries);
        if (parts.Length < 3) return null;
        if (!float.TryParse(parts[0], NumberStyles.Float, CultureInfo.InvariantCulture, out var x) ||
            !float.TryParse(parts[1], NumberStyles.Float, CultureInfo.InvariantCulture, out var y) ||
            !float.TryParse(parts[2], NumberStyles.Float, CultureInfo.InvariantCulture, out var z))
            return null;
        return float.IsFinite(x) && float.IsFinite(y) && float.IsFinite(z)
            ? new Vec3(x, y, z) : null;
    }

    private static Vec3 DirectionFromSourceAngles(Vec3 angles)
    {
        const float degToRad = MathF.PI / 180f;
        var pitch = angles.X * degToRad;
        var yaw = angles.Y * degToRad;
        var cp = MathF.Cos(pitch);
        var sp = MathF.Sin(pitch);
        var cy = MathF.Cos(yaw);
        var sy = MathF.Sin(yaw);
        return new Vec3(cp * cy, cp * sy, -sp);
    }

    private static Quat QuatFromSourceAngles(Vec3 angles)
    {
        const float degToRad = MathF.PI / 180f;
        var pitch = angles.X * degToRad;
        var yaw = angles.Y * degToRad;
        var roll = angles.Z * degToRad;
        var cp = MathF.Cos(pitch);
        var sp = MathF.Sin(pitch);
        var cy = MathF.Cos(yaw);
        var sy = MathF.Sin(yaw);
        var cr = MathF.Cos(roll);
        var sr = MathF.Sin(roll);
        var forward = new Vec3(cp * cy, cp * sy, -sp);
        var left = new Vec3(sr * sp * cy - cr * sy, sr * sp * sy + cr * cy, sr * cp);
        var up = new Vec3(cr * sp * cy + sr * sy, cr * sp * sy - sr * cy, cr * cp);
        var trace = forward.X + left.Y + up.Z;
        float x, y, z, w;
        if (trace > 0f)
        {
            var s = 0.5f / MathF.Sqrt(trace + 1f);
            w = 0.25f / s;
            x = (left.Z - up.Y) * s;
            y = (up.X - forward.Z) * s;
            z = (forward.Y - left.X) * s;
        }
        else if (forward.X > left.Y && forward.X > up.Z)
        {
            var s = 2f * MathF.Sqrt(1f + forward.X - left.Y - up.Z);
            w = (left.Z - up.Y) / s;
            x = 0.25f * s;
            y = (left.X + forward.Y) / s;
            z = (up.X + forward.Z) / s;
        }
        else if (left.Y > up.Z)
        {
            var s = 2f * MathF.Sqrt(1f + left.Y - forward.X - up.Z);
            w = (up.X - forward.Z) / s;
            x = (left.X + forward.Y) / s;
            y = 0.25f * s;
            z = (up.Y + left.Z) / s;
        }
        else
        {
            var s = 2f * MathF.Sqrt(1f + up.Z - forward.X - left.Y);
            w = (forward.Y - left.X) / s;
            x = (up.X + forward.Z) / s;
            y = (up.Y + left.Z) / s;
            z = 0.25f * s;
        }
        var length = MathF.Sqrt(x * x + y * y + z * z + w * w);
        if (!float.IsFinite(length) || length <= 1e-6f) return Quat.Identity;
        return new Quat(x / length, y / length, z / length, w / length);
    }
}
