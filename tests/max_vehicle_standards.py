"""Run in an isolated 3ds Max 2025 process with SportCar_106_06 open."""
from pathlib import Path
import runpy

import pymxs
from pymxs import runtime as rt

tool = runpy.run_path(str(Path(__file__).resolve().parents[1] /
                          "3ds_plugins/WyVehicleAssetBridge/Source/VehicleStandards.py"))
source = next(m for m in rt.sceneMaterials if m.name == "M_Sports_006")
reference = {i: s for i, s in zip(source.materialIDList, source.materialList)}
# Distinguish the two otherwise-identical source shaders without saving the reference file.
previous = reference[11].diffuse
try:
    reference[11].diffuse = rt.color(5, 6, 7)
    mat = tool["create_material"]()
    assert list(mat.materialIDList) == list(range(1, 11))
    assert list(mat.names) == list(tool["SLOTS"])
    assert [s.name for s in mat.materialList] == list(tool["SLOTS"])
    assert mat.materialList[1] != reference[2]
    assert mat.materialList[1].diffuse == reference[2].diffuse
    assert mat.materialList[1].diffuseMap.filename == reference[2].diffuseMap.filename
    assert mat.materialList[4].opacity == reference[5].opacity
    for new_id, old_id, name in ((9, 8, "MI_Seat"), (10, 9, "MI_SteerWheel")):
        sub = mat.materialList[new_id - 1]
        assert sub.name == reference[old_id].name == name
        assert sub != reference[old_id] and sub.diffuse == reference[old_id].diffuse
        assert sub.diffuseMap.filename == reference[old_id].diffuseMap.filename
finally:
    reference[11].diffuse = previous
assert list(tool["_material_issues"](mat, [1, 5, 9, 10])) == []
assert any("[11]" in msg for msg in tool["_material_issues"](mat, [10, 11]))
legacy = rt.copy(mat)
legacy.numsubs = 8
legacy_issues = list(tool["_material_issues"](legacy, [2, 8]))
assert any("9→MI_Seat" in msg and "10→MI_SteerWheel" in msg for msg in legacy_issues)
assert not any("面实际使用" in msg for msg in legacy_issues)
mat.mapEnabled[4] = False
assert any("面实际使用" in msg for msg in tool["_material_issues"](mat, [5]))
root = rt.getNodeByName("Root")
body = rt.getNodeByName("Body")
with pymxs.attime(0):
    assert not list(tool["_bone_issues"](root))
    assert not list(tool["_bone_issues"](body))
    original = body.transform
    try:
        body.transform = rt.scaleMatrix(rt.Point3(-2, 1, 1)) * rt.rotateZMatrix(15) * rt.transMatrix(rt.Point3(0, 0, 1))
        warnings = list(tool["_bone_issues"](body))
        for text in ("世界坐标", "镜像", "局部缩放", "局部轴向"):
            assert any(text in warning for warning in warnings), warnings
    finally:
        body.transform = original
