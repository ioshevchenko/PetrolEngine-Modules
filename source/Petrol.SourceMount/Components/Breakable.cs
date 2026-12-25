using Petrol;

namespace Petrol.SourceMount;

public sealed class Breakable : Component, ISourceInput
{
    [Property] public string TargetName { get; set; } = string.Empty;
    [Property] public int Health { get; set; }
    public bool Broken { get; private set; }
    public bool Locked { get; private set; }

    public void Break()
    {
        if (!Enabled || Locked || Broken) return;
        Broken = true;
        if (GameObject is not null && GameObject.IsAlive)
            GameObject.Visible = false;
    }

    public void Enable() => Enabled = true;
    public void Disable() => Enabled = false;
    public void Lock() => Locked = true;
    public void Unlock() => Locked = false;
    public void CancelPending() { }

    public bool HandleInput(string input, string parameter, GameObject? activator)
    {
        switch (input.Trim().ToLowerInvariant())
        {
        case "break": Break(); return true;
        case "enable": Enable(); return true;
        case "disable": Disable(); return true;
        case "lock": Lock(); return true;
        case "unlock": Unlock(); return true;
        case "cancelpending": CancelPending(); return true;
        default: return false;
        }
    }

    public static void Configure(Breakable breakable, ComponentPropertyReader reader) { }
}
