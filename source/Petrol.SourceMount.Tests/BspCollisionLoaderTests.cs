using Microsoft.VisualStudio.TestTools.UnitTesting;
using Petrol;
using Petrol.SourceMount;

namespace Petrol.SourceMount.Tests;

[TestClass]
public sealed class BspCollisionLoaderTests
{
    [TestMethod]
    public void Cube_room_produces_static_worldspawn_triangle_mesh_colliders()
    {
        var bsp = SyntheticSourceFixtures.BuildCubeRoomBspV20();
        using var fs = new SourceFileSystem();
        var result = BspSceneLoader.Load(bsp, "maps/room", fs);

        var colliders = result.Scene.Entities[0].Colliders;
        Assert.AreEqual(1, colliders.Count);
        var collider = colliders[0];
        Assert.AreEqual("worldspawn_collision", collider.Name);
        Assert.IsFalse(collider.Dynamic);
        Assert.IsFalse(collider.Keyframed);
        Assert.IsFalse(collider.IsTrigger);
        Assert.IsTrue(collider.CollidesWithMover);
        Assert.IsTrue(collider.Shapes.Count >= 1);
        Assert.IsTrue(collider.Shapes.All(shape => shape.Shape == SceneColliderShape.TriangleMesh));
        var geometry = collider.Shapes[0].Geometry;
        Assert.IsNotNull(geometry);
        // Visible floor + four solid walls (five faces, ten triangles); tools/nodraw ceiling skipped.
        Assert.AreEqual(30, geometry.Indices.Count);
        Assert.AreEqual(8, geometry.Positions.Count);
        var scale = BspSceneLoader.SourceUnitsToEngine;
        Assert.IsTrue(geometry.Positions.Any(p =>
            MathF.Abs(p.X - 128f * scale) < 1e-3f));
        Assert.IsTrue(geometry.Positions.Any(p => MathF.Abs(p.Z - 128f * scale) < 1e-3f));
    }

    [TestMethod]
    public void Includes_clip_brushes_and_skips_trigger_skybox_water_and_non_solid_surfaces()
    {
        var extraFaces = new (int[] Vertices, string Material, int Flags)[]
        {
            (new[] { 0, 1, 2, 3 }, "tools/toolsclip", 0),
            (new[] { 4, 5, 6, 7 }, "tools/toolsplayerclip", 0),
            (new[] { 0, 1, 2, 3 }, "tools/toolstrigger", 0),
            (new[] { 4, 5, 6, 7 }, "tools/toolsskybox", 0),
            (new[] { 0, 1, 2, 3 }, "tools/toolshint", 0),
            (new[] { 4, 5, 6, 7 }, "tools/toolsskip", 0),
            (new[] { 0, 1, 2, 3 }, "water/water_canal", 0),
            (new[] { 4, 5, 6, 7 }, "brick/brick_warp", 0x8), // SURF_WARP water
        };
        var bsp = SyntheticSourceFixtures.BuildCubeRoomBspV20(extraFaces: extraFaces);
        using var fs = new SourceFileSystem();
        var result = BspSceneLoader.Load(bsp, "maps/room", fs);

        var collider = result.Scene.Entities[0].Colliders.Single();
        Assert.IsTrue(collider.Shapes.All(shape => shape.Shape == SceneColliderShape.TriangleMesh));
        var geometry = collider.Shapes[0].Geometry!;
        // Five visible solid faces + two clip faces = seven faces = fourteen triangles.
        Assert.AreEqual(14 * 3, geometry.Indices.Count);
    }

    [TestMethod]
    public void Classifies_solid_and_non_solid_materials()
    {
        Assert.IsTrue(BspCollisionLoader.IsSolidMaterial("brick/brick001"));
        Assert.IsTrue(BspCollisionLoader.IsSolidMaterial("tools/toolsclip"));
        Assert.IsTrue(BspCollisionLoader.IsSolidMaterial("tools/toolsplayerclip"));
        Assert.IsFalse(BspCollisionLoader.IsSolidMaterial("tools/toolstrigger"));
        Assert.IsFalse(BspCollisionLoader.IsSolidMaterial("tools/toolsbox"));
        Assert.IsFalse(BspCollisionLoader.IsSolidMaterial("tools/toolsskybox"));
        Assert.IsFalse(BspCollisionLoader.IsSolidMaterial("tools/toolsnodraw"));
        Assert.IsFalse(BspCollisionLoader.IsSolidMaterial("water/water_canal"));
        Assert.IsFalse(BspCollisionLoader.IsSolidMaterial("brick/brick_warp", 0x8));

        var bsp = SyntheticSourceFixtures.BuildCubeRoomBspV20();
        var colliders = BspCollisionLoader.LoadWorldColliders(bsp, "maps/room");
        Assert.AreEqual(1, colliders.Count);
        Assert.IsTrue(colliders[0].Shapes.All(shape => shape.Shape == SceneColliderShape.TriangleMesh));
        Assert.AreEqual(30, colliders[0].Shapes[0].Geometry!.Indices.Count);
    }
}
