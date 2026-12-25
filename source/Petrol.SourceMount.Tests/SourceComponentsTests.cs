using System.Buffers.Binary;
using System.Reflection;
using Microsoft.VisualStudio.TestTools.UnitTesting;
using Petrol;
using Petrol.SourceMount;

namespace Petrol.SourceMount.Tests;

[TestClass]
public sealed class SourceComponentsTests
{
    private const float FixedStep = 1f / 60f;

    private static bool Near(Vec3 a, Vec3 b, float eps = 0.05f) =>
        MathF.Abs(a.X - b.X) <= eps && MathF.Abs(a.Y - b.Y) <= eps && MathF.Abs(a.Z - b.Z) <= eps;

    [TestMethod]
    public void SlidingDoor_moves_smoothly_over_multiple_fixed_steps_and_autocloses_state_machine()
    {
        var door = new SlidingDoor
        {
            Movedir = new Vec3(0f, 0f, 1f),
            Speed = 100f,          // 254 cm/s
            Distance = 254f,
            Lip = 0f,
            Wait = -1f,
        };
        door.OnStart();
        Assert.AreEqual(SourceDoorState.Closed, door.State);
        Assert.IsTrue(door.HandleInput("Open", "", null));
        Assert.AreEqual(SourceDoorState.Opening, door.State);
        Assert.IsTrue(door.IsMoving);

        door.OnFixedUpdate(FixedStep);
        Assert.AreEqual(SourceDoorState.Opening, door.State);
        Assert.IsTrue(door.Progress > 0f && door.Progress < 1f,
            $"door teleported on first step (progress {door.Progress})");
        var afterOneStep = door.CurrentPosition.Z;
        Assert.IsTrue(afterOneStep > 0.5f && afterOneStep < 254f,
            $"unexpected first-step position {afterOneStep}");

        for (var i = 0; i < 120 && door.State != SourceDoorState.Open; ++i)
            door.OnFixedUpdate(FixedStep);
        Assert.AreEqual(SourceDoorState.Open, door.State);
        Assert.IsTrue(Near(door.CurrentPosition, new Vec3(0f, 0f, 254f)),
            $"open position {door.CurrentPosition}");

        door.Close();
        Assert.AreEqual(SourceDoorState.Closing, door.State);
        door.OnFixedUpdate(FixedStep);
        Assert.AreEqual(SourceDoorState.Closing, door.State);
        Assert.IsTrue(door.Progress > 0f && door.Progress < 1f,
            $"close teleported on first step (progress {door.Progress})");
        for (var i = 0; i < 120 && door.State != SourceDoorState.Closed; ++i)
            door.OnFixedUpdate(FixedStep);
        Assert.AreEqual(SourceDoorState.Closed, door.State);
        Assert.IsTrue(Near(door.CurrentPosition, Vec3Zero), $"closed position {door.CurrentPosition}");

        // Lip subtracts from travel distance.
        var lipped = new SlidingDoor { Speed = 254f, Distance = 200f, Lip = 50f, Wait = -1f };
        lipped.OnStart();
        lipped.Open();
        for (var i = 0; i < 120 && lipped.State != SourceDoorState.Open; ++i)
            lipped.OnFixedUpdate(FixedStep);
        Assert.IsTrue(Near(lipped.CurrentPosition, new Vec3(0f, 0f, 150f)),
            $"lip travel {lipped.CurrentPosition}");
    }

    private static readonly Vec3 Vec3Zero = new(0f, 0f, 0f);

    [TestMethod]
    public void RotatingDoor_interpolates_angle_and_respects_lock_and_cancel()
    {
        var door = new RotatingDoor
        {
            Axis = new Vec3(0f, 0f, 1f),
            Speed = 90f,
            Distance = 90f,
            Wait = -1f,
        };
        door.OnStart();
        door.Lock();
        door.Open();
        Assert.AreEqual(SourceDoorState.Closed, door.State);
        door.Unlock();
        Assert.IsTrue(door.HandleInput("Open", "", null));
        Assert.AreEqual(SourceDoorState.Opening, door.State);
        door.OnFixedUpdate(FixedStep);
        Assert.IsTrue(door.Angle > 0.1f && door.Angle < 90f,
            $"rotating door teleported on first step (angle {door.Angle})");
        for (var i = 0; i < 120 && door.State != SourceDoorState.Open; ++i)
            door.OnFixedUpdate(FixedStep);
        Assert.AreEqual(SourceDoorState.Open, door.State);
        Assert.AreEqual(90f, door.Angle, 1e-3f);
        door.CancelPending();
        door.Close();
        door.OnFixedUpdate(FixedStep);
        Assert.IsTrue(door.Angle > 0f && door.Angle < 90f);
        for (var i = 0; i < 120 && door.State != SourceDoorState.Closed; ++i)
            door.OnFixedUpdate(FixedStep);
        Assert.AreEqual(SourceDoorState.Closed, door.State);
        Assert.AreEqual(0f, door.Angle, 1e-3f);
    }

    [TestMethod]
    public void ISourceInput_works_on_buttons_relay_timer_trigger_and_breakable()
    {
        var button = new SourceButton();
        var presses = 0;
        button.OnPressed += _ => presses++;
        Assert.IsTrue(button.HandleInput("Lock", "", null));
        button.Press();
        Assert.AreEqual(0, presses);
        Assert.IsTrue(button.HandleInput("Unlock", "", null));
        Assert.IsTrue(button.HandleInput("Press", "", null));
        Assert.AreEqual(1, presses);
        Assert.IsTrue(button.HandleInput("Disable", "", null));
        button.Press();
        Assert.AreEqual(1, presses);
        Assert.IsTrue(button.HandleInput("Enable", "", null));
        button.Press();
        Assert.AreEqual(2, presses);

        // LogicRelay: re-entrant Trigger from an output handler must not recurse synchronously.
        var relay = new LogicRelay();
        var relayFires = 0;
        relay.OnTrigger += _ =>
        {
            relayFires++;
            if (relayFires < 5) relay.Trigger(null);
        };
        relay.Trigger(null);
        Assert.AreEqual(1, relayFires);
        Assert.IsTrue(relay.HasPendingRetrigger);
        relay.CancelPending();
        Assert.IsFalse(relay.HasPendingRetrigger);
        relay.Disable();
        relay.Trigger(null);
        Assert.AreEqual(1, relayFires);
        relay.Enable();
        Assert.IsTrue(relay.HandleInput("Lock", "", null));
        relay.Trigger(null);
        Assert.AreEqual(1, relayFires);
        relay.Unlock();
        relay.Trigger(null);
        Assert.AreEqual(2, relayFires);

        var timer = new LogicTimer { RefireTime = 1f };
        Assert.IsTrue(timer.HandleInput("Disable", "", null));
        Assert.IsFalse(timer.Enabled);
        Assert.IsTrue(timer.HandleInput("Enable", "", null));
        Assert.IsTrue(timer.Enabled);
        Assert.IsTrue(timer.HandleInput("Lock", "", null));
        Assert.IsTrue(timer.Locked);
        Assert.IsTrue(timer.HandleInput("Unlock", "", null));
        Assert.IsFalse(timer.Locked);
        Assert.IsTrue(timer.HandleInput("CancelPending", "", null));

        var trigger = new TriggerVolume();
        var enters = 0;
        trigger.OnEntered += _ => enters++;
        trigger.Lock();
        trigger.OnTriggerEnter(null!);
        Assert.AreEqual(0, enters);
        trigger.Unlock();
        trigger.CancelPending();
        trigger.Disable();
        Assert.IsFalse(trigger.Enabled);
        Assert.IsTrue(trigger.HandleInput("Enable", "", null));
        Assert.IsTrue(trigger.HandleInput("Lock", "", null));
        Assert.IsTrue(trigger.HandleInput("Unlock", "", null));
        Assert.IsTrue(trigger.HandleInput("Disable", "", null));
        Assert.IsTrue(trigger.HandleInput("Enable", "", null));

        var breakable = new Breakable();
        breakable.Lock();
        breakable.Break();
        Assert.IsFalse(breakable.Broken);
        breakable.Unlock();
        Assert.IsTrue(breakable.HandleInput("Break", "", null));
        Assert.IsTrue(breakable.Broken);
        Assert.IsTrue(breakable.HandleInput("CancelPending", "", null));
    }

    [TestMethod]
    public void Bsp_parentname_uses_ParentLocalId_and_drops_SourceParentFollower()
    {
        var models = BuildModelsLump(
            (0f, 0f, 0f, 0f, 0f, 0f, 0f, 0f, 0f, 0, 6),
            (-50f, -50f, -10f, 50f, 50f, 10f, 0f, 0f, 0f, 6, 1),
            (0f, 0f, 0f, 0f, 0f, 0f, 0f, 0f, 0f, 7, 1));
        var extraFaces = new (int[] Vertices, string Material, int Flags)[]
        {
            (new[] { 0, 1, 2, 3 }, "brick/brick001", 0),
            (new[] { 4, 5, 6, 7 }, "tools/toolstrigger", 0),
        };
        var bsp = SyntheticSourceFixtures.BuildCubeRoomBspV20(
            modelsLump: models,
            extraFaces: extraFaces,
            extraEntities: """
                {
                "classname" "func_button"
                "targetname" "parent_panel"
                "model" "*1"
                "origin" "10 0 0"
                }
                {
                "classname" "func_door"
                "targetname" "child_door"
                "model" "*1"
                "origin" "40 0 0"
                "movedir" "0 0 0"
                "speed" "100"
                "lip" "2"
                "parentname" "parent_panel"
                }
                """);

        var result = BspSceneLoader.Load(bsp, "maps/parents");
        var parent = result.Scene.Entities.Single(entity => entity.Id == "parent_panel");
        var childDoor = result.Scene.Entities.Single(entity => entity.Id == "child_door");
        Assert.AreNotEqual(0u, parent.LocalId);
        Assert.AreEqual(parent.LocalId, childDoor.ParentLocalId);
        Assert.IsFalse(result.Scene.Entities.Any(entity =>
            entity.Components.Any(component => component.Type == "source.parent_follow")));

        // Automatic func_door distance = submodel AABB projection on movedir (100 in -> 254 cm).
        var doorComponent = childDoor.Components.Single(component => component.Type == "source.func_door");
        var properties = ReadComponentProperties(doorComponent);
        Assert.IsTrue(properties.TryGetValue("distance", out var distance));
        Assert.AreEqual(254f, Convert.ToSingle(distance), 0.01f);

        // Spawn metadata is exposed through the neutral built-in component.
        var worldSpawn = result.Scene.Entities[0];
        Assert.IsTrue(worldSpawn.Components.Any(component => component.Type == "engine.spawn_point"));
    }

    private static Dictionary<string, object?> ReadComponentProperties(SceneComponentBuilder component)
    {
        var result = new Dictionary<string, object?>(StringComparer.OrdinalIgnoreCase);
        var property = typeof(SceneComponentBuilder).GetProperty("Properties",
            BindingFlags.Instance | BindingFlags.NonPublic);
        Assert.IsNotNull(property);
        var entries = (System.Collections.IEnumerable)property!.GetValue(component)!;
        foreach (var entry in entries)
        {
            var type = entry!.GetType();
            var name = (string)type.GetProperty("Name")!.GetValue(entry)!;
            var boolValue = type.GetProperty("BoolValue")!.GetValue(entry);
            var intValue = type.GetProperty("Int64Value")!.GetValue(entry);
            var floatValue = type.GetProperty("FloatValue")!.GetValue(entry);
            var stringValue = type.GetProperty("StringValue")!.GetValue(entry);
            var kind = type.GetProperty("Kind")!.GetValue(entry)!.ToString();
            result[name] = kind switch
            {
                "Bool" => boolValue,
                "Int64" => intValue,
                "Float" => floatValue,
                "String" => stringValue,
                _ => floatValue,
            };
        }
        return result;
    }

    private static byte[] BuildModelsLump(params (float MinX, float MinY, float MinZ,
        float MaxX, float MaxY, float MaxZ, float Ox, float Oy, float Oz,
        int FirstFace, int FaceCount)[] models)
    {
        var lump = new byte[48 * models.Length];
        for (var i = 0; i < models.Length; i++)
        {
            var slice = lump.AsSpan(i * 48, 48);
            BinaryPrimitives.WriteSingleLittleEndian(slice.Slice(0, 4), models[i].MinX);
            BinaryPrimitives.WriteSingleLittleEndian(slice.Slice(4, 4), models[i].MinY);
            BinaryPrimitives.WriteSingleLittleEndian(slice.Slice(8, 4), models[i].MinZ);
            BinaryPrimitives.WriteSingleLittleEndian(slice.Slice(12, 4), models[i].MaxX);
            BinaryPrimitives.WriteSingleLittleEndian(slice.Slice(16, 4), models[i].MaxY);
            BinaryPrimitives.WriteSingleLittleEndian(slice.Slice(20, 4), models[i].MaxZ);
            BinaryPrimitives.WriteSingleLittleEndian(slice.Slice(24, 4), models[i].Ox);
            BinaryPrimitives.WriteSingleLittleEndian(slice.Slice(28, 4), models[i].Oy);
            BinaryPrimitives.WriteSingleLittleEndian(slice.Slice(32, 4), models[i].Oz);
            BinaryPrimitives.WriteInt32LittleEndian(slice.Slice(40, 4), models[i].FirstFace);
            BinaryPrimitives.WriteInt32LittleEndian(slice.Slice(44, 4), models[i].FaceCount);
        }
        return lump;
    }
}
