"""Blender side of the selected-mesh editing window launched by 3ds Max."""
import hashlib
import json
import math
import sys
from pathlib import Path

import bpy
from mathutils import Matrix, Vector


folder = None
sources = {}
accepted = {}
sent = {}
pending = False
message = ""


def frame(rows, cm):
    matrix = Matrix([list(r) + [0.0] for r in rows[:3]] + [[v * cm * .01 for v in rows[3]] + [1.0]])
    return matrix.transposed()


def material_slots(obj, data, materials):
    names = {s["id"]: s["name"] for s in data["materialSlots"]}
    ids = sorted(set(names) | set(data["materialIds"]))
    for i in ids:
        key = (i, names.get(i, f"Max ID {i + 1}"))
        mat = materials.get(key)
        if mat is None:
            mat = materials[key] = bpy.data.materials.new(key[1])
            mat["wy_max_material_id"] = i
        obj.data.materials.append(mat)
    return ids


def import_object(row, collection, materials):
    key, data = row["id"], row["data"]
    mesh = bpy.data.meshes.new(row["name"])
    obj = bpy.data.objects.new(row["name"], mesh)
    collection.objects.link(obj)
    obj["wy_max_session"], obj["wy_max_node"] = folder.name, key
    original = frame(row["object"], row["cm"])
    obj.matrix_world = frame(row["pivot"], row["cm"])
    bpy.context.view_layer.update()
    local = obj.matrix_world.inverted() @ original
    normal_matrix = local.to_3x3().inverted().transposed()
    verts = [local @ Vector((x * .01, -y * .01, z * .01)) for x, y, z in data["positions"]]
    triangles = data["triangles"]
    corners = row["polygons"] or [range(i * 3, i * 3 + 3) for i in range(len(triangles))]
    mesh.from_pydata(verts, [], [[triangles[c // 3][c % 3] for c in poly] for poly in corners])
    mesh.update()
    ids = material_slots(obj, data, materials)
    slot = {mid: i for i, mid in enumerate(ids)}
    for face, poly in zip(mesh.polygons, corners):
        face.material_index = slot[data["materialIds"][poly[0] // 3]]
        face.use_smooth = True
    flat = [c for poly in corners for c in poly]
    for i, uvs in enumerate(data["uvs"]):
        layer = mesh.uv_layers.new(name=f"UV{i + 1}", do_init=False)
        layer.data.foreach_set("uv", [v for c in flat for v in (uvs[c][0], 1.0 - uvs[c][1])])
    colors = mesh.color_attributes.new("Max RGBA", "FLOAT_COLOR", "CORNER")
    colors.data.foreach_set("color", [v for c in flat for v in data["colors"][c]])
    normals = data["normals"]
    mesh.normals_split_custom_set([(normal_matrix @ Vector((normals[c][0], -normals[c][1], normals[c][2]))).normalized()
                                   for c in flat])
    groups = {name: obj.vertex_groups.new(name=name) for name in row["bones"]}
    for i, weights in enumerate(data.get("weights", ())):
        for w in weights:
            groups[w["bone"]].add([i], w["weight"], "REPLACE")
    if "dq" in data:
        layer = mesh.attributes.new("Max DQ", "FLOAT", "POINT")
        layer.data.foreach_set("value", data["dq"])
    sources[key] = (original, set(ids), {g.name: name for name, g in groups.items()}, bool(row["polygons"]), "dq" in data)
    return obj


def export_object(obj, graph):
    key = obj["wy_max_node"]
    original, allowed, groups, was_poly, dq = sources[key]
    evaluated = obj.evaluated_get(graph)
    mesh = evaluated.to_mesh(preserve_all_data_layers=True, depsgraph=graph)
    try:
        transform = original.inverted() @ evaluated.matrix_world
        rotation = transform.to_3x3()
        if abs(rotation.determinant()) < 1.e-12:
            raise ValueError(f"{obj.name} 的缩放为零。")
        normal_matrix = rotation.inverted().transposed()
        positions = []
        for vert in mesh.vertices:
            x, y, z = transform @ vert.co
            positions.append((100 * x, -100 * y, 100 * z))
        mesh.calc_loop_triangles()
        if not mesh.loop_triangles:
            raise ValueError(f"{obj.name} 没有可送回的面。")
        triangles, edges, ids, flat = [], [], [], []
        order = (0, 2, 1) if rotation.determinant() < 0 else (0, 1, 2)
        for triangle in mesh.loop_triangles:
            poly = mesh.polygons[triangle.polygon_index]
            mid = None
            if poly.material_index < len(evaluated.material_slots):
                mat = evaluated.material_slots[poly.material_index].material
                if mat: mid = mat.get("wy_max_material_id")
            if mid not in allowed:
                raise ValueError(f"{obj.name} 的面 {poly.index + 1} 没有对应的 Max 材质 ID，请指定原材质槽。")
            ids.append(mid)
            loops = [triangle.loops[c] for c in order]
            triangles.append([mesh.loops[c].vertex_index for c in loops])
            edges.append(sum(1 << j for j in range(3) if abs(loops[j] - loops[(j + 1) % 3]) in (1, poly.loop_total - 1)))
            flat.extend(loops)
        normals = []
        for c in flat:
            x, y, z = (normal_matrix @ mesh.corner_normals[c].vector).normalized()
            normals.append((x, -y, z))
        data = {"positions": positions, "triangles": triangles, "materialIds": ids, "normals": normals}
        if was_poly or any(mask != 7 for mask in edges):
            data["edges"] = edges
        data["uvs"] = [[(layer.data[c].uv.x, 1 - layer.data[c].uv.y) for c in flat] for layer in mesh.uv_layers]
        color = mesh.color_attributes.get("Max RGBA") or mesh.color_attributes.active_color
        if color:
            data["colors"] = [tuple(color.data[c if color.domain == "CORNER" else mesh.loops[c].vertex_index].color) for c in flat]
        if groups:
            data["weights"] = []
            for vert in mesh.vertices:
                weights = []
                for g in vert.groups:
                    if g.weight <= 0: continue
                    name = evaluated.vertex_groups[g.group].name
                    if name not in groups:
                        raise ValueError(f"{obj.name} 顶点 {vert.index + 1} 的顶点组「{name}」不在原 Skin 中。")
                    weights.append({"bone": groups[name], "weight": g.weight})
                total = sum(w["weight"] for w in weights)
                if not math.isfinite(total) or total <= 0:
                    raise ValueError(f"{obj.name} 顶点 {vert.index + 1} 没有骨骼权重，请先分配。")
                for w in weights: w["weight"] /= total
                data["weights"].append(weights)
            if dq:
                layer = mesh.attributes.get("Max DQ")
                if not layer or layer.domain != "POINT" or layer.data_type != "FLOAT":
                    raise ValueError(f"{obj.name} 缺少原来的 Max DQ 顶点属性。")
                data["dq"] = [v.value for v in layer.data]
        return {"id": key, "data": data}
    finally:
        evaluated.to_mesh_clear()


def notify(text):
    global message
    message = text
    for window in bpy.context.window_manager.windows:
        for area in window.screen.areas:
            if area.type == "VIEW_3D": area.tag_redraw()


def signature(row):
    return hashlib.sha256(json.dumps(row, separators=(",", ":"), allow_nan=False).encode()).digest()


def poll_reply():
    global pending
    path = folder / "reply.json"
    if not (folder / "input.json").is_file():
        pending = False
        notify("原 Max 会话已关闭。可保存此 Blender 文件。")
        return None
    if not path.is_file(): return .5
    try:
        reply = json.loads(path.read_text(encoding="utf-8"))
        path.unlink()
        if reply["ok"]: accepted.update(sent)
        notify(f"Max 已更新 {reply['count']} 个模型。" if reply["ok"] else reply["error"])
        if not reply["ok"]:
            bpy.context.window_manager.popup_menu(lambda self, _: self.layout.label(text=message), title="Max 回传失败", icon="ERROR")
    except (OSError, ValueError, KeyError) as error:
        notify(str(error))
    pending = False
    return None


class WY_OT_send_to_max(bpy.types.Operator):
    bl_idname = "wy_vehicle.send_to_max"
    bl_label = "送回 Max"
    bl_description = "将选中的来源模型及其当前顶点组权重写回原 Max 节点"

    @classmethod
    def poll(cls, context):
        return not pending and bool(context.selected_objects)

    def execute(self, context):
        global pending
        try:
            if not (folder / "input.json").is_file(): raise ValueError("原 Max 会话已关闭。")
            objects = list(context.selected_objects)
            for obj in objects:
                if obj.get("wy_max_session") != folder.name or obj.get("wy_max_node") not in sources:
                    raise ValueError(f"{obj.name} 没有对应的原 Max 节点，请只选择从 Max 接收的模型。")
                if obj.mode == "EDIT": obj.update_from_editmode()
            keys = [obj["wy_max_node"] for obj in objects]
            if len(set(keys)) != len(keys): raise ValueError("所选对象中有同一个 Max 模型的复制件，请只选一个版本。")
            graph = context.evaluated_depsgraph_get()
            rows = []
            sent.clear()
            for obj in objects:
                row = export_object(obj, graph)
                digest = signature(row)
                if digest != accepted[row["id"]]:
                    rows.append(row)
                    sent[row["id"]] = digest
            if not rows:
                notify("所选模型没有新修改。")
                self.report({"INFO"}, message)
                return {"FINISHED"}
            tmp = folder / "return.tmp"
            with tmp.open("w", encoding="utf-8") as f:
                json.dump({"rows": rows}, f, ensure_ascii=False, allow_nan=False, separators=(",", ":"))
            tmp.replace(folder / "return.json")
            pending = True
            notify("正在等待 Max 接收…")
            bpy.app.timers.register(poll_reply, first_interval=.3)
            return {"FINISHED"}
        except (OSError, ValueError, RuntimeError, KeyError) as error:
            notify(str(error))
            self.report({"ERROR"}, str(error))
            return {"CANCELLED"}


def header(self, context):
    self.layout.operator(WY_OT_send_to_max.bl_idname, icon="EXPORT")


class WY_PT_max(bpy.types.Panel):
    bl_label = "望月载具工具"
    bl_idname = "WY_PT_vehicle_max"
    bl_space_type = "VIEW_3D"
    bl_region_type = "UI"
    bl_category = "望月载具"

    def draw(self, context):
        self.layout.operator(WY_OT_send_to_max.bl_idname, icon="EXPORT")
        if message: self.layout.label(text=message)


def start(path):
    global folder
    folder = path
    payload = json.loads((folder / "input.json").read_text(encoding="utf-8"))
    if payload["version"] != 1: raise ValueError("不支持的 Max 交换格式。")
    scene = bpy.data.scenes.new("望月载具 · Max")
    bpy.context.window.scene = scene
    scene.unit_settings.system = "METRIC"
    materials = {}
    objects = [import_object(row, scene.collection, materials) for row in payload["rows"]]
    for obj in objects: obj.select_set(True)
    bpy.context.view_layer.objects.active = objects[0]
    bpy.context.view_layer.update()
    graph = bpy.context.evaluated_depsgraph_get()
    for obj in objects:
        accepted[obj["wy_max_node"]] = signature(export_object(obj, graph))
    points = [obj.matrix_world @ Vector(p) for obj in objects for p in obj.bound_box]
    low, high = (Vector([op(p[i] for p in points) for i in range(3)]) for op in (min, max))
    for area in bpy.context.screen.areas:
        if area.type == "VIEW_3D":
            view = area.spaces.active
            view.region_3d.view_location = (low + high) * .5
            view.region_3d.view_distance = max((high - low).length, .05)
    bpy.utils.register_class(WY_OT_send_to_max)
    bpy.utils.register_class(WY_PT_max)
    bpy.types.VIEW3D_HT_header.append(header)
    notify(f"已从 Max 接收 {len(objects)} 个模型。")


if __name__ == "__main__":
    try:
        start(Path(sys.argv[sys.argv.index("--") + 1]))
        (folder / "opened").touch()
    except Exception as error:
        message = str(error)
        bpy.context.window_manager.popup_menu(lambda self, _: self.layout.label(text=message), title="从 Max 接收失败", icon="ERROR")
        raise
