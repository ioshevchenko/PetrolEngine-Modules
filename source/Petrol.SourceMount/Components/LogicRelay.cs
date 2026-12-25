using Petrol;

namespace Petrol.SourceMount;

public sealed class LogicRelay : Component, ISourceInput
{
    [Property] public string TargetName { get; set; } = string.Empty;
    public event Action<GameObject?>? OnTrigger;
    public bool Locked { get; private set; }
    public bool HasPendingRetrigger => _pendingRetrigger || _pendingHandle.IsActive;

    private bool _dispatching;
    private bool _pendingRetrigger;
    private GameObject? _pendingActivator;
    private ScheduleHandle _pendingHandle;

    public void Trigger(GameObject? activator)
    {
        if (!Enabled || Locked) return;
        if (_dispatching)
        {
            // Never recurse synchronously through OnTrigger/output bindings: defer the
            // retrigger to the next Schedule tick (0 seconds).
            _pendingActivator = activator ?? _pendingActivator;
            if (_pendingRetrigger) return;
            _pendingRetrigger = true;
            if (SceneInstance is { IsAlive: true } instance)
            {
                _pendingHandle = instance.Schedule(0f, () =>
                {
                    _pendingRetrigger = false;
                    _pendingHandle = default;
                    if (!Enabled || Locked) return;
                    var nextActivator = _pendingActivator;
                    _pendingActivator = null;
                    Trigger(nextActivator);
                });
                if (!_pendingHandle.IsActive)
                {
                    _pendingRetrigger = false;
                    _pendingActivator = null;
                }
            }
            return;
        }
        _dispatching = true;
        try
        {
            OnTrigger?.Invoke(activator);
        }
        finally
        {
            _dispatching = false;
        }
    }

    public void Enable() => Enabled = true;
    public void Disable() => Enabled = false;
    public void Lock() => Locked = true;
    public void Unlock() => Locked = false;

    public void CancelPending()
    {
        _pendingHandle.Cancel();
        _pendingHandle = default;
        _pendingRetrigger = false;
        _pendingActivator = null;
    }

    public bool HandleInput(string input, string parameter, GameObject? activator)
    {
        switch (input.Trim().ToLowerInvariant())
        {
        case "trigger": Trigger(activator); return true;
        case "enable": Enable(); return true;
        case "disable": Disable(); return true;
        case "lock": Lock(); return true;
        case "unlock": Unlock(); return true;
        case "cancelpending": CancelPending(); return true;
        default: return false;
        }
    }

    public static void Configure(LogicRelay relay, ComponentPropertyReader reader)
    {
        if (reader.Has("startDisabled") && reader.GetBool("startDisabled"))
            relay.Enabled = false;
    }
}
