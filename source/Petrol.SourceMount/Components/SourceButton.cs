using Petrol;

namespace Petrol.SourceMount;

public sealed class SourceButton : Component, IInteractable, ISourceInput
{
    [Property] public float Wait { get; set; } = 1f;
    [Property] public string TargetName { get; set; } = string.Empty;
    public event Action<GameObject?>? OnPressed;
    public bool Locked { get; private set; }

    public void Press() => Press(null);

    public void Press(GameObject? activator)
    {
        if (!Enabled || Locked) return;
        OnPressed?.Invoke(activator);
    }

    public void Interact(GameObject? activator) => Press(activator);

    public void Enable() => Enabled = true;
    public void Disable() => Enabled = false;
    public void Lock() => Locked = true;
    public void Unlock() => Locked = false;
    public void CancelPending() { }

    public bool HandleInput(string input, string parameter, GameObject? activator)
    {
        switch (input.Trim().ToLowerInvariant())
        {
        case "press": Press(activator); return true;
        case "enable": Enable(); return true;
        case "disable": Disable(); return true;
        case "lock": Lock(); return true;
        case "unlock": Unlock(); return true;
        case "cancelpending": CancelPending(); return true;
        default: return false;
        }
    }

    public static void Configure(SourceButton button, ComponentPropertyReader reader) { }
}
