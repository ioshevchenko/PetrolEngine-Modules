using Petrol;

namespace Petrol.SourceMount;

public sealed class RotatingDoor : Component, IInteractable, ISourceInput
{
    [Property] public Vec3 Axis { get; set; } = new(0f, 0f, 1f);
    [Property] public float Distance { get; set; } = 90f;
    [Property] public float Speed { get; set; } = 100f;
    [Property] public float Wait { get; set; } = 3f;
    [Property] public int SpawnFlags { get; set; }
    [Property] public bool UseOpens { get; set; } = true;
    [Property] public string TargetName { get; set; } = string.Empty;

    public SourceDoorState State { get; private set; } = SourceDoorState.Closed;
    public bool IsOpen => State is SourceDoorState.Opening or SourceDoorState.Open;
    public bool IsMoving => State is SourceDoorState.Opening or SourceDoorState.Closing;
    public bool Locked { get; private set; }
    public float Angle => _angle;
    public float OpenAngle => MathF.Abs(Distance) < 1e-4f ? 90f : Distance;
    public Vec3 CurrentPosition => _currentPosition;
    public Quat CurrentRotation => _currentRotation;

    private Vec3 _closedPosition;
    private Quat _closedRotation = Quat.Identity;
    private Vec3 _currentPosition;
    private Quat _currentRotation = Quat.Identity;
    private float _angle;
    private bool _hasClosedPose;
    private ScheduleHandle _closeHandle;

    public override void OnStart() => CaptureClosedPose();

    public override void OnDestroy() => _closeHandle.Cancel();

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

    private void ApplyAngle(float degrees, float dt)
    {
        CaptureClosedPose();
        _angle = degrees;
        var rotation = SourceQuatMath.Multiply(_closedRotation,
            SourceQuatMath.AxisAngle(Axis, degrees));
        _currentPosition = _closedPosition;
        _currentRotation = rotation;
        if (HasLiveObject)
            GameObject.MoveKinematic(_closedPosition, rotation, dt);
    }

    public override void OnFixedUpdate(float dt)
    {
        if (!_hasClosedPose) CaptureClosedPose();
        if (!float.IsFinite(dt) || dt <= 0f) return;
        if (State is not (SourceDoorState.Opening or SourceDoorState.Closing)) return;

        var speed = MathF.Abs(Speed);
        var delta = speed * dt;
        if (!float.IsFinite(delta) || delta <= 0f) return;

        if (State == SourceDoorState.Opening)
        {
            var target = OpenAngle;
            var remaining = target - _angle;
            if (MathF.Abs(remaining) <= delta || MathF.Abs(remaining) <= 1e-4f)
            {
                ApplyAngle(target, dt);
                State = SourceDoorState.Open;
                ScheduleAutoClose();
            }
            else
            {
                ApplyAngle(_angle + MathF.Sign(remaining) * delta, dt);
            }
        }
        else
        {
            if (MathF.Abs(_angle) <= delta || MathF.Abs(_angle) <= 1e-4f)
            {
                ApplyAngle(0f, dt);
                State = SourceDoorState.Closed;
            }
            else
            {
                ApplyAngle(_angle - MathF.Sign(_angle) * delta, dt);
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

    public static void Configure(RotatingDoor door, ComponentPropertyReader reader)
    {
        if (!reader.Has("axis"))
        {
            // Source func_door_rotating spawnflags:
            //   2   = Reverse Direction
            //   64  = X Axis
            //   128 = Y Axis
            //   default = Z Axis
            var flags = door.SpawnFlags;
            if ((flags & 64) != 0) door.Axis = new Vec3(1f, 0f, 0f);
            else if ((flags & 128) != 0) door.Axis = new Vec3(0f, 1f, 0f);
            else door.Axis = new Vec3(0f, 0f, 1f);
            if ((flags & 2) != 0) door.Distance = -MathF.Abs(door.Distance);
        }
        if (!reader.Has("useOpens"))
            door.UseOpens = (door.SpawnFlags & 256) != 0 || door.SpawnFlags == 0;
    }
}
