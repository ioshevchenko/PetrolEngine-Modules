using Petrol;

namespace Petrol.SourceMount;

public interface ISourceInput
{
    bool HandleInput(string input, string parameter, GameObject? activator);
}

public enum SourceDoorState
{
    Closed,
    Opening,
    Open,
    Closing,
}

internal static class SourceQuatMath
{
    public static Vec3 Normalize(Vec3 v)
    {
        var length = MathF.Sqrt(v.X * v.X + v.Y * v.Y + v.Z * v.Z);
        if (!float.IsFinite(length) || length <= 1e-6f) return default;
        return new Vec3(v.X / length, v.Y / length, v.Z / length);
    }

    public static Vec3 Multiply(Vec3 v, float scale) => new(v.X * scale, v.Y * scale, v.Z * scale);

    public static Vec3 Add(Vec3 a, Vec3 b) => new(a.X + b.X, a.Y + b.Y, a.Z + b.Z);

    public static Quat Multiply(Quat a, Quat b) => new(
        a.W * b.X + a.X * b.W + a.Y * b.Z - a.Z * b.Y,
        a.W * b.Y - a.X * b.Z + a.Y * b.W + a.Z * b.X,
        a.W * b.Z + a.X * b.Y - a.Y * b.X + a.Z * b.W,
        a.W * b.W - a.X * b.X - a.Y * b.Y - a.Z * b.Z);

    public static Vec3 Subtract(Vec3 a, Vec3 b) => new(a.X - b.X, a.Y - b.Y, a.Z - b.Z);

    public static Vec3 Rotate(Quat q, Vec3 v)
    {
        var tx = 2f * (q.Y * v.Z - q.Z * v.Y);
        var ty = 2f * (q.Z * v.X - q.X * v.Z);
        var tz = 2f * (q.X * v.Y - q.Y * v.X);
        return new Vec3(
            v.X + q.W * tx + (q.Y * tz - q.Z * ty),
            v.Y + q.W * ty + (q.Z * tx - q.X * tz),
            v.Z + q.W * tz + (q.X * ty - q.Y * tx));
    }

    public static Quat AxisAngle(Vec3 axis, float degrees)
    {
        var n = Normalize(axis);
        if (n.X == 0f && n.Y == 0f && n.Z == 0f) n = new Vec3(0f, 0f, 1f);
        var half = degrees * (MathF.PI / 180f) * 0.5f;
        var s = MathF.Sin(half);
        return new Quat(n.X * s, n.Y * s, n.Z * s, MathF.Cos(half));
    }
}
