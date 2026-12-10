"""Run with 3ds Max 2025's Python in an empty, disposable scene."""
from pathlib import Path
import runpy

import pymxs
from pymxs import runtime as rt


def check():
    assert not list(rt.objects), "Run this check in an empty scene"
    tool = Path(__file__).resolve().parents[1] / "3ds_plugins/WyVehicleAssetBridge/Source/VehicleAutoSkin.py"
    skinning = runpy.run_path(str(tool))
    with pymxs.undo(False):
        root = rt.Dummy(name="Root")
        body = rt.Dummy(name="Body", parent=root)
        door = rt.Dummy(name="A_DoorFL", parent=body)
        door_bones = [door] + [rt.Dummy(name=name, parent=body)
                               for name in ("P_DoorFL", "A_DoorWindowFL", "P_Door_MirrorFL")]
        wing_bones = [rt.Dummy(name=name, parent=body)
                      for name in ("P_Spoiler", "A_Spoiler", "A_SpoilerBMUpDown", "A_SpoilerRotate")]
        lod = rt.Dummy(name="LOD0")
        chassis = rt.box(name="LOD0_Body", parent=lod)
        panel = rt.box(name="LOD0_DoorModelFL", parent=lod)
        wheels = [rt.box(name="LOD0_" + part, parent=lod) for part in
                  ("Tire_0000", "HubF_0000", "HubB_0000", "TireF_0000", "TireB_0042")]
        unknown = rt.box(name="LOD0_DoorModelBR", parent=lod)
        wing = rt.box(name="LOD0_CustomSpoiler_0100", parent=lod)

    inspect = skinning["inspect_scene"]
    apply = skinning["apply_skin"]
    plan = inspect()
    assert len(plan.targets) == 3
    assert all(len(n.modifiers) == 0 for n in (chassis, panel, *wheels, unknown))
    assert all(f"{wheel.name}　静态件" in plan.notes for wheel in wheels)

    # A failure on the second target must also remove the first target's new Skin.
    plan.targets[-1].runs[0] = (999, ("A_DoorFL",))
    try:
        apply(plan)
    except ValueError:
        pass
    else:
        raise AssertionError("Expected a point-count mismatch")
    assert not len(chassis.modifiers) and not len(panel.modifiers)
    assert apply(inspect()) == 3
    def palette(node):
        return {b.name for b in rt.skinOps.getBoneNodes(node.modifiers[0])}
    for node, bone in ((chassis, body), (panel, door), (wing, wing_bones[1])):
        skin = node.modifiers[0]
        for v in range(1, node.mesh.numverts + 1):
            assert rt.skinOps.getVertexWeightCount(skin, v) == 1
            bone_id = rt.skinOps.getVertexWeightBoneID(skin, v, 1)
            assert rt.skinOps.getBoneName(skin, bone_id, 0) == bone.name
            assert rt.skinOps.getVertexWeight(skin, v, 1) == 1.0
    assert apply(inspect()) == 0
    assert all(not len(node.modifiers) for node in (*wheels, unknown))
    rt.execute("max undo")
    assert not len(chassis.modifiers) and not len(panel.modifiers)
    rt.execute("max redo")
    assert rt.skinOps.getNumberVertices(panel.modifiers[0]) == panel.mesh.numverts
    assert palette(panel) == {b.name for b in door_bones}
    assert palette(wing) == {b.name for b in wing_bones}

    # Reproduce an old Skin with a hand-painted blend and an extra artist bone.
    rt.deleteModifier(panel, panel.modifiers[0])
    old = rt.Skin()
    rt.addModifier(panel, old)
    for b in (door, body):
        rt.skinOps.addBone(old, b, 1)
    for v in range(1, panel.mesh.numverts + 1):
        rt.skinOps.replaceVertexWeights(old, v, [1, 2], [0.75, 0.25])
    assert apply(inspect()) == 1 and panel.modifiers[0] == old
    assert palette(panel) == {b.name for b in [*door_bones, body]}
    for v in range(1, panel.mesh.numverts + 1):
        ids, weights = rt.skinOps.getVertexBoneIDsAndWeights(old, v)
        assert {rt.skinOps.getBoneNode(old, i).name: w for i, w in zip(ids, weights)} == {"A_DoorFL": 0.75, "Body": 0.25}
    assert apply(inspect()) == 0
    rt.execute("max undo")
    assert palette(panel) == {"A_DoorFL", "Body"}


if __name__ == "__main__":
    check()
