using Petrol;

namespace Petrol.SourceMount;

public sealed class LogicTimer : Component, ISourceInput
{
    [Property] public float RefireTime { get; set; } = 1f;
    [Property] public string TargetName { get; set; } = string.Empty;
    public event Action? OnTimer;
    public bool Locked { get; private set; }

    private int _generation;
    private bool _scheduled;
    private ScheduleHandle _pendingHandle;

    public override void OnStart() => EnsureScheduled();

    public override void OnEnabled() => EnsureScheduled();

    public override void OnDisabled() => CancelPending();

    public override void OnDestroy()
    {
        _generation++;
        _scheduled = false;
        _pendingHandle.Cancel();
    }

    public void Enable()
    {
        Enabled = true;
        EnsureScheduled();
    }

    public void Disable()
    {
        Enabled = false;
        CancelPending();
    }

    public void Lock() => Locked = true;
    public void Unlock() => Locked = false;

    public void CancelPending()
    {
        _generation++;
        _scheduled = false;
        _pendingHandle.Cancel();
        _pendingHandle = default;
    }

    private void EnsureScheduled()
    {
        if (!Enabled || _scheduled) return;
        if (SceneInstance is not { IsAlive: true } instance) return;
        if (RefireTime <= 0f)
        {
            Fire();
            return;
        }
        _scheduled = true;
        var generation = _generation;
        _pendingHandle = instance.Schedule(RefireTime, () =>
        {
            _scheduled = false;
            _pendingHandle = default;
            if (!Enabled || generation != _generation) return;
            Fire();
            EnsureScheduled();
        });
        if (!_pendingHandle.IsActive)
        {
            _scheduled = false;
            _pendingHandle = default;
        }
    }

    private void Fire()
    {
        if (!Enabled || Locked) return;
        OnTimer?.Invoke();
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
        case "reset": CancelPending(); EnsureScheduled(); return true;
        default: return false;
        }
    }

    public static void Configure(LogicTimer timer, ComponentPropertyReader reader)
    {
        if (reader.Has("enabled") && !reader.GetBool("enabled")) timer.Enabled = false;
        if (reader.Has("startDisabled") && reader.GetBool("startDisabled"))
            timer.Enabled = false;
    }
}
