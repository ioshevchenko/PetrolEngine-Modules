using System.Buffers.Binary;
using Microsoft.VisualStudio.TestTools.UnitTesting;
using Petrol;
using Petrol.SourceMount;

namespace Petrol.SourceMount.Tests;

[TestClass]
public sealed class BspEntityConverterTests
{
    private static byte[] BuildModelsLump(
        params (float Ox, float Oy, float Oz, int FirstFace, int FaceCount)[] models)
    {
        var lump = new byte[48 * models.Length];
        for (var i = 0; i < models.Length; i++)
        {
            var slice = lump.AsSpan(i * 48, 48);
            BinaryPrimitives.WriteSingleLittleEndian(slice.Slice(24, 4), models[i].Ox);
            BinaryPrimitives.WriteSingleLittleEndian(slice.Slice(28, 4), models[i].Oy);
            BinaryPrimitives.WriteSingleLittleEndian(slice.Slice(32, 4), models[i].Oz);
            BinaryPrimitives.WriteInt32LittleEndian(slice.Slice(40, 4), models[i].FirstFace);
            BinaryPrimitives.WriteInt32LittleEndian(slice.Slice(44, 4), models[i].FaceCount);
        }
        return lump;
    }

    [TestMethod]
    public void Converts_brush_entities_outputs_and_target_name_fanout()
    {
        var extraFaces = new (int[] Vertices, string Material, int Flags)[]
        {
            (new[] { 0, 1, 2, 3 }, "brick/brick001", 0),
            (new[] { 4, 5, 6, 7 }, "tools/toolstrigger", 0),
        };
        var models = BuildModelsLump(
            (0, 0, 0, 0, 6),
            (0, 0, 0, 6, 1),
            (0, 0, 0, 7, 1));
        var bsp = SyntheticSourceFixtures.BuildCubeRoomBspV20(
            modelsLump: models,
            extraFaces: extraFaces,
            extraEntities: """
                {
                "classname" "func_button"
                "targetname" "btn1"
                "model" "*1"
                "origin" "10 20 30"
                "wait" "1"
                "OnPressed" "door1,Open,,0.5,-1"
                }
                {
                "classname" "func_door"
                "targetname" "door1"
                "model" "*1"
                "origin" "40 0 0"
                "movedir" "1 0 0"
                "speed" "100"
                "wait" "1"
                }
                {
                "classname" "func_door"
                "targetname" "door1"
                "model" "*1"
                "origin" "80 0 0"
                "movedir" "0 1 0"
                "speed" "100"
                }
                {
                "classname" "trigger_once"
                "targetname" "trig1"
                "model" "*2"
                "origin" "0 0 50"
                "OnTrigger" "relay1,Trigger,,0.25,-1"
                }
                {
                "classname" "logic_relay"
                "targetname" "relay1"
                "OnTrigger" "break1,Break,,0,-1"
                }
                {
                "classname" "func_breakable"
                "targetname" "break1"
                "model" "*1"
                "origin" "0 0 100"
                }
                """);

        var result = BspSceneLoader.Load(bsp, "maps/entities");
        var scene = result.Scene;
        var button = scene.Entities.Single(entity => entity.Id == "btn1");
        var doors = scene.Entities.Where(entity => entity.Id == "door1").ToArray();
        var trigger = scene.Entities.Single(entity => entity.Id == "trig1");
        var relay = scene.Entities.Single(entity => entity.Id == "relay1");
        var breakable = scene.Entities.Single(entity => entity.Id == "break1");

        Assert.AreEqual(2, doors.Length);
        Assert.AreEqual(10f * BspSceneLoader.SourceUnitsToEngine, button.Position.X, 1e-3f);
        Assert.IsTrue(button.Components.Any(component => component.Type == "source.func_button"));
        foreach (var door in doors)
        {
            Assert.IsTrue(door.Components.Any(component => component.Type == "source.func_door"));
            Assert.IsTrue(door.Colliders.Any(collider => collider.Keyframed && !collider.IsTrigger));
            Assert.IsTrue(door.Meshes.Count > 0);
        }
        // One button output fans out to both doors with the same targetname.
        Assert.AreEqual(2, button.Components.Count(component => component.Type == "source.io_binding"));

        Assert.IsTrue(trigger.Colliders.Any(collider => collider.IsTrigger));
        Assert.AreEqual(0, trigger.Meshes.Count);
        Assert.IsTrue(trigger.Components.Any(component => component.Type == "source.trigger_once"));
        Assert.IsTrue(trigger.Components.Any(component => component.Type == "source.io_binding"));
        Assert.IsTrue(relay.Components.Any(component => component.Type == "source.logic_relay"));
        Assert.IsTrue(breakable.Components.Any(component => component.Type == "source.func_breakable"));
        Assert.IsTrue(relay.Components.Any(component => component.Type == "source.io_binding"));
    }

    [TestMethod]
    public void Parses_modern_escape_separator_outputs()
    {
        var parsed = SourceIoWiring.ParseOutput("OnPressed",
            "door1\u001BOpen\u001B\u001B0.5\u001B1");
        Assert.IsNotNull(parsed);
        Assert.AreEqual("door1", parsed!.TargetName);
        Assert.AreEqual("Open", parsed.Input);
        Assert.AreEqual(0.5f, parsed.Delay, 1e-4f);
        Assert.AreEqual(1, parsed.MaxFires);
    }
}
