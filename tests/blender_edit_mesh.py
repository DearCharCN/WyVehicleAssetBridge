"""Run with Blender --background --python-exit-code 1 --python this_file.
Optionally pass -- <folder> to use a real Max export of skinned Panel and static Hub.
"""
import json
import runpy
import sys
import tempfile
from pathlib import Path

import bmesh
import bpy

def sample(key, name, skinned):
    frame = [[1, 0, 0], [0, 1, 0], [0, 0, 1], [12, 8, 6]]
    data = {"positions": [[0, 0, 0], [10, 0, 0], [10, -10, 0], [0, -10, 0]],
            "triangles": [[0, 1, 2], [0, 2, 3]], "materialIds": [7, 7],
            "materialSlots": [{"id": 7, "name": "MI_Hub"}], "uvs": [[[0, 0]] * 6],
            "colors": [[.25, .5, .75, 1]] * 6, "normals": [[0, 0, 1]] * 6}
    if skinned: data["weights"] = [[{"bone": "Body", "weight": 1}]] * 4
    return {"id": key, "name": name, "pivot": frame, "object": frame, "cm": 1,
            "polygons": [[0, 1, 2, 5]], "bones": {"Body": None, "Door": None} if skinned else {}, "data": data}


if "--" in sys.argv:
    job = Path(sys.argv[sys.argv.index("--") + 1])
else:
    scratch = tempfile.TemporaryDirectory()
    job = Path(scratch.name)
    (job / "input.json").write_text(json.dumps({"version": 1, "rows": [sample("1", "Panel", True), sample("2", "Hub", False)]}), encoding="utf8")
script = Path(__file__).resolve().parents[1] / "3ds_plugins/WyVehicleAssetBridge/Source/VehicleBlender.py"
bridge = runpy.run_path(str(script))
bridge["start"](job)
panel = next(o for o in bpy.context.selected_objects if o.name.startswith("Panel"))
hub = next(o for o in bpy.context.selected_objects if o.name.startswith("Hub"))
assert len(bpy.context.selected_objects) == 2 and len(panel.data.polygons[0].vertices) == 4
assert bpy.ops.wy_vehicle.send_to_max() == {"FINISHED"} and not (job / "return.json").exists()
original = bridge["export_object"](panel, bpy.context.evaluated_depsgraph_get())
source = next(r for r in json.loads((job / "input.json").read_text("utf8"))["rows"] if r["id"] == original["id"])
assert all(abs(a - b) < 1.e-4 for p, q in zip(original["data"]["positions"], source["data"]["positions"]) for a, b in zip(p, q))
assert set(original["data"]["materialIds"]) == set(source["data"]["materialIds"])
panel.name = "Renamed in Blender"
panel.location.x += .125
bm = bmesh.new()
bm.from_mesh(panel.data)
bmesh.ops.subdivide_edges(bm, edges=list(bm.edges), cuts=1, use_grid_fill=True)
bm.to_mesh(panel.data)
bm.free()
verts = list(range(len(panel.data.vertices)))
assert len(verts) > len(source["data"]["positions"])
for group in panel.vertex_groups: group.remove(verts)
try:
    bridge["export_object"](panel, bpy.context.evaluated_depsgraph_get())
except ValueError as error:
    assert "没有骨骼权重" in str(error)
else:
    raise AssertionError("An unweighted new vertex was accepted")
panel.vertex_groups["Door"].add(verts, .25, "REPLACE")
panel.vertex_groups["Body"].add(verts, .75, "REPLACE")
hub.data.vertices[0].co.z += .03125
bpy.context.view_layer.update()
assert bpy.ops.wy_vehicle.send_to_max() == {"FINISHED"}
rows = json.loads((job / "return.json").read_text("utf8"))["rows"]
assert len(rows) == 2 and all(len(w) == 2 for w in next(r["data"]["weights"] for r in rows if r["id"] == original["id"]))
