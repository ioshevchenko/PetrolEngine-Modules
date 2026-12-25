using System.Globalization;
using Petrol;

namespace Petrol.SourceMount;

// One parsed Source entity output: "OnPressed" "door1,Open,,0.5,-1".
public sealed record BspOutput(
    string OutputName,
    string TargetName,
    string Input,
    string Parameter,
    float Delay,
    int MaxFires);

// Managed bridge from a component C# event (SourceButton.OnPressed, TriggerVolume.OnEntered,
// LogicRelay.OnTrigger, LogicTimer.OnTimer) to a target component input. Everything here is
// private to the Source mount; Petrol.Api only knows generic components and Schedule.
public sealed class SourceIoBinding : Component
{
    [Property] public string SourceEvent { get; set; } = string.Empty;
    [Property] public string TargetInput { get; set; } = string.Empty;
    [Property] public string Parameter { get; set; } = string.Empty;
    [Property] public float Delay { get; set; }
    [Property] public int MaxFires { get; set; } = -1;
    [Property] public GameObject? Target { get; set; }

    private int _remaining = -1;
    private bool _subscribed;

    public override void OnStart()
    {
        _remaining = MaxFires;
        if (_remaining == 0 || _subscribed || GameObject is null) return;
        _subscribed = true;
        switch (SourceEvent.Trim().ToLowerInvariant())
        {
        case "onpressed":
        case "onin":
        case "onout":
        case "onuse":
            if (GameObject.GetComponent<SourceButton>() is { } button)
                button.OnPressed += HandleActivator;
            break;
        case "onentered":
        case "onstarttouch":
            if (GameObject.GetComponent<TriggerVolume>() is { } triggerEnter)
                triggerEnter.OnEntered += HandleObject;
            break;
        case "onexited":
        case "onendtouch":
            if (GameObject.GetComponent<TriggerVolume>() is { } triggerExit)
                triggerExit.OnExited += HandleObject;
            break;
        case "ontrigger":
            if (GameObject.GetComponent<LogicRelay>() is { } relay)
                relay.OnTrigger += HandleActivator;
            else if (GameObject.GetComponent<TriggerVolume>() is { } trigger)
                trigger.OnEntered += HandleObject;
            break;
        case "ontimer":
            if (GameObject.GetComponent<LogicTimer>() is { } timer)
                timer.OnTimer += HandleTimer;
            break;
        }
    }

    private void HandleActivator(GameObject? activator) => Fire(activator);
    private void HandleObject(GameObject other) => Fire(other);
    private void HandleTimer() => Fire(null);

    private void Fire(GameObject? activator)
    {
        if (_remaining == 0) return;
        if (_remaining > 0) _remaining--;
        if (SceneInstance is { IsAlive: true })
        {
            SceneInstance.Schedule(MathF.Max(0f, Delay), () => Execute(activator));
            return;
        }
        Execute(activator);
    }

    private void Execute(GameObject? activator)
    {
        var target = Target ?? GameObject;
        if (target is null || !target.IsAlive) return;
        var input = TargetInput.Trim();
        if (input.Length == 0) return;
        foreach (var component in target.GetComponents<ISourceInput>())
        {
            try
            {
                component.HandleInput(input, Parameter, activator);
            }
            catch (Exception error)
            {
                Engine.Log(error.ToString());
            }
        }
    }

    public static void Configure(SourceIoBinding binding, ComponentPropertyReader reader) { }
}

public static class SourceIoWiring
{
    public static bool IsOutputKey(string key) =>
        key.Length > 2 && key.StartsWith("On", StringComparison.OrdinalIgnoreCase) &&
        !key.Equals("On", StringComparison.OrdinalIgnoreCase);

    public static IReadOnlyList<BspOutput> ParseOutputs(BspEntity entity)
    {
        ArgumentNullException.ThrowIfNull(entity);
        return ParseOutputs(entity.Pairs.Count > 0
            ? entity.Pairs
            : entity.KeyValues);
    }

    public static IReadOnlyList<BspOutput> ParseOutputs(
        IEnumerable<KeyValuePair<string, string>> keyValues)
    {
        ArgumentNullException.ThrowIfNull(keyValues);
        var result = new List<BspOutput>();
        foreach (var pair in keyValues)
        {
            if (!IsOutputKey(pair.Key)) continue;
            var parsed = ParseOutput(pair.Key, pair.Value);
            if (parsed is not null) result.Add(parsed);
        }
        return result;
    }

    public static BspOutput? ParseOutput(string name, string value)
    {
        if (string.IsNullOrWhiteSpace(value)) return null;
        // Modern BSP toolchains may emit 0x1B as the output field separator.
        var normalized = value.Replace('\x1B', ',');
        var parts = normalized.Split(',');
        if (parts.Length < 2) return null;
        var target = parts[0].Trim();
        var input = parts[1].Trim();
        if (target.Length == 0 || input.Length == 0) return null;
        var parameter = parts.Length > 2 ? parts[2].Trim() : string.Empty;
        var delay = 0f;
        if (parts.Length > 3 &&
            float.TryParse(parts[3].Trim(), NumberStyles.Float,
                CultureInfo.InvariantCulture, out var parsedDelay) &&
            float.IsFinite(parsedDelay))
            delay = parsedDelay;
        var maxFires = -1;
        if (parts.Length > 4 &&
            int.TryParse(parts[4].Trim(), NumberStyles.Integer,
                CultureInfo.InvariantCulture, out var parsedFires))
            maxFires = parsedFires;
        return new BspOutput(name.Trim(), target, input, parameter, MathF.Max(0f, delay),
            maxFires);
    }

    public static void AddBindings(SceneEntityBuilder sourceEntity, BspEntity source,
        IReadOnlyDictionary<string, List<SceneEntityBuilder>> targetsByName,
        ISet<SceneEntityBuilder>? boundEntities = null)
    {
        ArgumentNullException.ThrowIfNull(sourceEntity);
        ArgumentNullException.ThrowIfNull(source);
        foreach (var output in ParseOutputs(source))
        {
            if (!targetsByName.TryGetValue(output.TargetName, out var targets) ||
                targets.Count == 0)
                continue;
            foreach (var target in targets)
            {
                if (target is null) continue;
                var binding = sourceEntity.AddComponent("source.io_binding");
                binding.Set("sourceEvent", output.OutputName)
                    .Set("targetInput", output.Input)
                    .Set("parameter", output.Parameter)
                    .Set("delay", output.Delay)
                    .Set("maxFires", output.MaxFires)
                    .Set("target", target);
                boundEntities?.Add(target);
            }
        }
    }
}
