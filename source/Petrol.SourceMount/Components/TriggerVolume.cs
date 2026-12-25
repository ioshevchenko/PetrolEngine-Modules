using Petrol;

namespace Petrol.SourceMount;

public sealed class TriggerVolume : Component, ITriggerListener, ISourceInput
{
    [Property] public bool Once { get; set; }
    [Property] public float Wait { get; set; }
    [Property] public string TargetName { get; set; } = string.Empty;
    public event Action<GameObject>? OnEntered;
    public event Action<GameObject>? OnExited;
    public bool Locked { get; private set; }

    private bool _fired;
    private bool _entered;
    private float _nextAllowedTime;

    public void OnTriggerEnter(GameObject other)
    {
        if (!Enabled || Locked) return;
        if (Once && _fired) return;
        if (!Once && Wait > 0f && Time.Now < _nextAllowedTime) return;
        _fired = true;
        _entered = true;
        if (Wait > 0f) _nextAllowedTime = Time.Now + Wait;
        OnEntered?.Invoke(other);
    }

    public void OnTriggerExit(GameObject other)
    {
        if (!_entered) return;
        _entered = false;
        OnExited?.Invoke(other);
    }

    public void Enable() => Enabled = true;
    public void Disable() => Enabled = false;
    public void Lock() => Locked = true;
    public void Unlock() => Locked = false;

    public void CancelPending()
    {
        _entered = false;
        _nextAllowedTime = 0f;
        _fired = false;
    }

    public bool HandleInput(string input, string parameter, GameObject? activator)
    {
        switch (input.Trim().ToLowerInvariant())
        {
        case "enable": Enable(); return true;
        case "disable": Disable(); return true;
        case "lock": Lock(); return true;
        case "unlock": Unlock(); return true;
        case "cancelpending": CancelPending(); return true;
        default: return false;
        }
    }

    public static void Configure(TriggerVolume trigger, ComponentPropertyReader reader) { }
}
