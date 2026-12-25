using Petrol;

namespace Petrol.SourceMount;

public sealed class SlidingDoor : Component, IInteractable, ISourceInput
{
    [Property] public Vec3 Movedir { get; set; } = new(0f, 0f, 1f);
    [Property] public float Speed { get; set; } = 100f;
    [Property] public float Lip { get; set; }
    [Property] public float Wait { get; set; } = 3f;
    [Property] public int SpawnFlags { get; set; }
    [Property] public bool UseOpens { get; set; } = true;
    [Property] public float Distance { get; set; } = 100f;
    [Property] public string TargetName { get; set; } = string.Empty;

    public SourceDoorState State { get; private set; } = SourceDoorState.Closed;
    public bool IsOpen => State is SourceDoorState.Opening or SourceDoorState.Open;
    public bool IsMoving => State is SourceDoorState.Opening or SourceDoorState.Closing;
    public bool Locked { get; private set; }
    public float Progress { get; private set; }
    public Vec3 ClosedPosition => _closedPosition;
    public Quat ClosedRotation => _closedRotation;
    public Vec3 CurrentPosition => _currentPosition;
    public Quat CurrentRotation => _currentRotation;

    private Vec3 _closedPosition;
    private Quat _closedRotation = Quat.Identity;
    private Vec3 _currentPosition;
    private Quat _currentRotation = Quat.Identity;
    private bool _hasClosedPose;
    private ScheduleHandle _closeHandle;

    public override void OnStart() => CaptureClosedPose();

    public override void OnDestroy()
    {
        _closeHandle.Cancel();
    }

    private bool HasLiveObject => GameObject is not null && GameObject.IsAlive;

    private void CaptureClosedPose()
    {
        if (_hasClosedPose) return;
        if (HasLiveObject)
        {
            _closedPosition = Transform.Position;
            _closedRotation = Transform.Rotation;
        }
        _currentPosition = _closedPosition;
        _currentRotation = _closedRotation;
        _hasClosedPose = true;
    }

    private static Vec3 NormalizeDirection(Vec3 value)
    {
        var direction = SourceQuatMath.Normalize(value);
        if (direction.X == 0f && direction.Y == 0f && direction.Z == 0f)
            direction = new Vec3(0f, 0f, 1f);
        return direction;
    }

    private float TravelDistance => MathF.Max(1f, Distance - MathF.Max(0f, Lip));

    private void ApplyPose(Vec3 position, Quat rotation, float dt)
    {
        _currentPosition = position;
        _currentRotation = rotation;
        if (HasLiveObject)
            GameObject.MoveKinematic(position, rotation, dt);
    }

    private void ApplyProgressPose(float dt)
    {
        var direction = NormalizeDirection(Movedir);
        var target = SourceQuatMath.Add(_closedPosition,
            SourceQuatMath.Multiply(direction, TravelDistance * Progress));
        ApplyPose(target, _closedRotation, dt);
    }

    public override void OnFixedUpdate(float dt)
    {
        if (!_hasClosedPose) CaptureClosedPose();
        if (!float.IsFinite(dt) || dt <= 0f) return;
        if (State is not (SourceDoorState.Opening or SourceDoorState.Closing)) return;

        var travel = TravelDistance;
        var speed = MathF.Max(0f, Speed) * 2.54f;
        var deltaProgress = speed * dt / travel;
        if (!float.IsFinite(deltaProgress) || deltaProgress <= 0f) return;

        if (State == SourceDoorState.Opening)
        {
            Progress = MathF.Min(1f, Progress + deltaProgress);
            ApplyProgressPose(dt);
            if (Progress >= 1f - 1e-5f)
            {
                Progress = 1f;
                State = SourceDoorState.Open;
                ApplyProgressPose(0f);
                ScheduleAutoClose();
            }
        }
        else
        {
            Progress = MathF.Max(0f, Progress - deltaProgress);
            ApplyProgressPose(dt);
            if (Progress <= 1e-5f)
            {
                Progress = 0f;
                State = SourceDoorState.Closed;
                ApplyProgressPose(0f);
            }
        }
    }

    private void ScheduleAutoClose()
    {
        _closeHandle.Cancel();
        if (Wait <= 0f) return;
        if (SceneInstance is { IsAlive: true } instance)
            _closeHandle = instance.Schedule(Wait, Close);
    }

    public void Open()
    {
        if (Locked) return;
        if (State is SourceDoorState.Opening or SourceDoorState.Open) return;
        CaptureClosedPose();
        _closeHandle.Cancel();
        State = SourceDoorState.Opening;
    }

    public void Close()
    {
        if (State is SourceDoorState.Closing or SourceDoorState.Closed) return;
        CaptureClosedPose();
        _closeHandle.Cancel();
        State = SourceDoorState.Closing;
    }

    public void Toggle()
    {
        if (State is SourceDoorState.Opening or SourceDoorState.Open) Close();
        else Open();
    }

    public void Lock() => Locked = true;
    public void Unlock() => Locked = false;
    public void CancelPending() => _closeHandle.Cancel();
    public void Enable() => Enabled = true;

    public void Disable()
    {
        _closeHandle.Cancel();
        Enabled = false;
    }

    public void Interact(GameObject? activator)
    {
        if (UseOpens) Toggle();
    }

    public bool HandleInput(string input, string parameter, GameObject? activator)
    {
        switch (input.Trim().ToLowerInvariant())
        {
        case "open": Open(); return true;
        case "close": Close(); return true;
        case "toggle": Toggle(); return true;
        case "lock": Lock(); return true;
        case "unlock": Unlock(); return true;
        case "enable": Enable(); return true;
        case "disable": Disable(); return true;
        case "cancelpending": CancelPending(); return true;
        default: return false;
        }
    }

    public static void Configure(SlidingDoor door, ComponentPropertyReader reader)
    {
        if (!reader.Has("useOpens"))
            door.UseOpens = (door.SpawnFlags & 256) != 0 || door.SpawnFlags == 0;
    }
}
