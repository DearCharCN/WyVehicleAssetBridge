"""Author the standard vehicle material IDs and inspect a Max scene at its export frame."""
from collections import Counter, defaultdict
import json
import math
import re

import pymxs
from pymxs import runtime as rt


SLOTS = ("MI_CarPaint", "MI_Body", "MI_Interior", "MI_Hub",
         "MI_Glass", "MI_Light", "MI_Carbon", "MI_Common", "MI_Seat", "MI_SteerWheel")
COLORS = ((195, 179, 0), (44, 110, 53), (165, 123, 50), (150, 56, 19),
          (13, 13, 239), (134, 134, 134), (0, 225, 42), (255, 254, 254),
          (116, 52, 163), (255, 43, 43))
SIDES = ("FL", "FR", "BL", "BR")
PARENTS = {
    "Body": "Root", "Wheel": "Root", "Door": "Body", "P_FrontKit": "Body", "P_Hood": "Body",
    "P_RearKit": "Body", "P_Spoiler": "Body", "D_SteerWheel": "Body", "A_RearBumper": "Body",
    "A_RearFender": "Body", "A_Spoiler": "P_Spoiler", "A_SpoilerBMUpDown": "A_Spoiler",
    "A_SpoilerRotate": "A_Spoiler",
}
for side in SIDES:
    PARENTS["D_Brake" + side] = "Wheel"
    PARENTS["D_Wheel" + side] = "D_Brake" + side
for side in ("FL", "FR"):
    PARENTS["P_Door" + side] = "Door"
    PARENTS["A_Door" + side] = "P_Door" + side
    PARENTS["A_DoorWindow" + side] = PARENTS["P_Door_Mirror" + side] = "A_Door" + side


def _rows(material):
    if material is None or rt.classOf(material) != rt.Multimaterial:
        return []
    return list(zip(material.materialIDList, material.materialList, material.mapEnabled))


def create_material():
    # Prefer the selected vehicle's own shaders and maps. Do not share edited submaterials.
    candidates = [n.material for n in rt.selection if rt.isProperty(n, "material")]
    candidates += list(rt.sceneMaterials)
    def score(m):
        names = {sub.name for _, sub, _ in _rows(m) if sub is not None}
        return len(names.intersection(SLOTS))
    source = max(candidates, key=score, default=None)
    originals = {}
    for old_id, sub, _ in sorted(_rows(source), key=lambda row: (row[0] != 2, row[0])):
        if sub is not None and (sub.name != "MI_Body" or old_id == 2):
            originals.setdefault(sub.name, sub)
    material = rt.Multimaterial(name="M_Vehicle_Standard", numsubs=len(SLOTS))
    for i, name in enumerate(SLOTS):
        if name in originals:
            sub = rt.copy(originals[name])
        else:
            sub = rt.Standardmaterial(diffuse=rt.color(*COLORS[i]))
            if name in ("MI_Glass", "MI_Light"):
                sub.glossiness = 30
                sub.specularLevel = 50 if name == "MI_Glass" else 80
                sub.opacity = 33 if name == "MI_Glass" else 100
        sub.name = name
        material.materialIDList[i] = i + 1
        material.materialList[i] = sub
        material.names[i] = name
    return material


def show_material():
    import qtmax
    from PySide6 import QtWidgets

    material = create_material()
    rt.matEditor.open()
    if rt.matEditor.mode == rt.Name("advanced"):
        view = rt.sme.GetView(rt.sme.activeView)
        x = max((view.GetNode(i).position.x for i in range(1, view.GetNumNodes() + 1)), default=-240)
        view.CreateNode(material, rt.Point2(x + 240, 0))
        rt.sme.SetMtlInParamEditor(material)
    else:
        rt.setMeditMaterial(rt.medit.GetActiveMtlSlot(), material)
    QtWidgets.QMessageBox.information(qtmax.GetQMaxMainWindow(), "标准多维子材质",
                                      "已将 M_Vehicle_Standard 放入材质编辑器。赋给网格前请核对旧面 ID，"
                                      "参考车 M_Sports_006 的旧 ID 8、9、10、11、12 分别对应新 ID 9、10、7、2、8。")


def _bone_issues(node):
    world = node.transform
    if node.name in ("Root", "Body") and max(abs(v) for v in world.row4) > float(rt.units.decodeValue("0.01cm")):
        yield f"世界坐标 {world.row4}，参考要求 [0,0,0]（容差 0.01 cm）。"
    local = world * rt.inverse(node.parent.transform) if node.parent is not None else world
    axes = (local.row1, local.row2, local.row3)
    scales = [rt.length(axis) for axis in axes]
    if not all(math.isfinite(v) for axis in (*axes, local.row4) for v in axis) or min(scales) < 1e-8:
        yield "变换含无效数值或零缩放，请修复绑定姿势。"
        return
    unit = [axis / scale for axis, scale in zip(axes, scales)]
    if rt.dot(rt.cross(unit[0], unit[1]), unit[2]) < 0:
        yield "局部坐标轴镜像，请核对绑定姿势的轴向和负缩放。"
    if max(abs(rt.dot(unit[i], unit[j])) for i, j in ((0, 1), (0, 2), (1, 2))) > 1e-5:
        yield "局部轴不正交，UE 无法表示剪切，请修正父级或绑定姿势。"
    if max(abs(s - 1) for s in scales) > 0.001:
        yield f"局部缩放为 {tuple(round(s, 4) for s in scales)}，参考要求 [1,1,1]。"
    deviation = max(math.degrees(math.acos(max(-1, min(1, tuple(axis)[i])))) for i, axis in enumerate(unit))
    if deviation > 0.1:
        yield f"局部轴向偏离参考 {deviation:.2f}°，请核对第 0 帧旋转及 XYZ 朝向（容差 0.1°）。"


def _material_issues(material, used):
    if not _rows(material):
        yield f"请指定车辆标准 {len(SLOTS)} 槽 Multi/Sub-Object 材质。"
        return
    rows = _rows(material)
    if not re.fullmatch(r"M_[A-Za-z0-9_]+", str(material.name)):
        yield f"多维材质名 {material.name} 不符合参考命名，请使用 M_ 前缀和英文、数字或下划线。"
    ids = [i for i, _, _ in rows]
    if ids != list(range(1, len(SLOTS) + 1)):
        yield f"当前材质 ID 为 {ids}，标准顺序为 1–{len(SLOTS)}。调整已有 ID 时，请按旧子材质名重映射面 ID。"
    by_id = {i: (sub, enabled) for i, sub, enabled in rows}
    mismatches = []
    for i, expected in enumerate(SLOTS, 1):
        sub, enabled = by_id.get(i, (None, False))
        if sub is None or sub.name != expected or not enabled:
            mismatches.append(f"{i}→{expected}")
    if mismatches:
        yield "需修正的子材质 ID / 名称或启用状态：" + "、".join(mismatches)
    invalid = sorted(i for i in used if i < 1 or i > len(SLOTS) or i not in by_id or
                     by_id[i][0] is None or not by_id[i][1] or by_id[i][0].name != SLOTS[i-1])
    if invalid:
        yield f"面实际使用的 ID {invalid} 未引用对应的标准子材质，请按面重新分配。"


NATIVE_FIXES = {
    "has no Skin modifier": "请运行自动蒙皮或添加 Skin，并检查顶点权重。",
    "Static mesh unexpectedly has Skin": "静态轮胎、轮毂和刹车件应移除 Skin。",
    "Skin weights must sum to one": "请在 Skin 中归一化各顶点权重。",
    "Skin influence is outside Root": "请将影响骨骼放入 Root 层级后重新绑定。",
    "Skin point count differs": "请检查 Skin 下方的拓扑和顶点数量。",
    "reference pose at frame zero": "请恢复第 0 帧的 Skin 绑定姿势。",
    "tangent": "请检查 UV、法线、退化面和切线。",
    "share one vehicle parent": "请将 Root、LOD0 和 BodyCollider 放在同一父节点下。",
    "Duplicate": "请消除同名节点或重复索引。",
}


def inspect_scene(native):
    issues = []
    def add(level, node, message):
        issues.append((level, str(node), str(message)))
    for node, message in native.get("errors", []):
        fix = next((hint for text, hint in NATIVE_FIXES.items() if text in message), "")
        add("导出错误", node, (message + "　" + fix).strip())
    for field, label in (("type", "载具类型"), ("name", "载具名"), ("variant", "变体")):
        if "vehicle" in native:
            value = native["vehicle"].get(field, "")
            if not value or re.search(r'[\s./\\:*?"<>|,\[\]]', value):
                add("导出错误", "载具信息", f"请在面板填写可用作 UE 目录名的{label}，当前值为「{value}」。")
    nodes = list(rt.objects)
    by_name = defaultdict(list)
    for n in nodes:
        by_name[str(n.name).casefold()].append(n)
    def exact(name):
        return [n for n in by_name[name.casefold()] if n.name == name]
    def ancestors(n):
        while n.parent is not None:
            n = n.parent
            yield str(n.name)
    roots = exact("Root")
    if len(roots) != 1:
        add("导出错误", "Root", f"需要唯一且大小写匹配的 Root，当前 {len(roots)} 个。")
    bone_names = set()
    with pymxs.attime(0):
        stack = list(roots)
        while stack:
            bone = stack.pop()
            name = str(bone.name)
            bone_names.add(name)
            stack.extend(bone.children)
            if len(by_name[name.casefold()]) > 1:
                add("导出错误", name, "场景存在同名或仅大小写不同的节点，请消除重名。")
            if name in PARENTS and (bone.parent is None or bone.parent.name != PARENTS[name]):
                add("规范", name, f"参考骨架的父节点为 {PARENTS[name]}，请核对层级。")
            if name not in PARENTS and name != "Root":
                level = "提示" if re.fullmatch(r"[A-Za-z][A-Za-z0-9_]*", name) else "规范"
                add(level, name, "参考骨架中没有此名称，请核对大小写及自定义骨骼用途。")
            try:
                for reason in _bone_issues(bone):
                    add("规范", name, reason)
            except RuntimeError as error:
                add("导出错误", name, f"无法分解父子变换，请检查零缩放：{error}")
        if "Body" not in bone_names:
            add("导出错误", "Body", "请在 Root 下建立名称为 Body 的车身骨骼。")
        # MaxScript enumerates TriMesh faces locally when the native export fails before returning its IDs.
        face_ids = rt.execute("(fn wyVehicleUsedIds n = (local m=n.mesh; local ids=#{}; "
                              "for f=1 to m.numfaces do ids[getFaceMatID m f]=true; ids as array))")
        recognized = native.get("meshes", {})
        geom_names = set()
        lods = defaultdict(set)
        for node in nodes:
            if rt.superClassOf(node) != rt.GeometryClass or node.name in bone_names:
                continue
            name = str(node.name)
            chain = list(ancestors(node))
            group = next((p for p in chain if re.fullmatch(r"LOD\d+", p, re.I)), None)
            if not group and not name.upper().startswith("LOD"):
                if not any("collid" in p.lower() or p == "TargetPoints" for p in chain):
                    add("提示", name, "网格位于 LOD 组以外。若需导入，请移入 LOD0–LOD7 并按部件命名。")
                continue
            match = re.fullmatch(r"(LOD[0-7])_(.+)", name)
            if len(by_name[name.casefold()]) > 1:
                add("导出错误", name, "LOD 部件重名，请为每个导入目标保留唯一节点。")
            if not match or group != match[1]:
                add("规范", name, f"请核对 LOD0–LOD7 前缀及同名父组，当前在 {group or '场景根层级'}。")
            elif name not in recognized and "vehicle" in native:
                add("规范", name, "桥接未识别此部件。请核对部件名、大小写和四位变体编号。")
            else:
                geom_names.add(name)
                part = match[2]
                asset = part if re.fullmatch(r"(Hub|Tire)[FB]?_[0-9]{4}|Brake[FRB]", part) else "车身骨骼网格"
                lods[asset].add(int(match[1][-1]))
            try:
                used = recognized.get(name)
                for reason in _material_issues(node.material, face_ids(node) if used is None else used):
                    add("规范", name, reason)
            except RuntimeError as error:
                add("导出错误", name, f"无法读取网格材质 ID：{error}")
        for asset, levels in lods.items():
            missing = sorted(set(range(max(levels))) - levels)
            if missing:
                add("首次创建", asset, f"LOD 序号缺少 {missing}，新资产需从 LOD0 连续创建。")
    requirements = set()
    for part in ("Hub", "Tire"):
        common = f"LOD0_{part}_0000"
        for axle in ("F", "B"):
            specific = f"LOD0_{part}{axle}_0000"
            if specific not in geom_names and common not in geom_names:
                requirements.add(f"{specific} 或 {common}")
    if 0 not in lods["车身骨骼网格"]:
        requirements.add("LOD0 车身骨骼网格")
    requirements.update({f"D_{part}{side}" for part in ("Wheel", "Brake") for side in SIDES} - bone_names)
    if requirements:
        add("首次创建", "车辆蓝图", "整车首次创建还需要 " + "、".join(sorted(requirements)))
    return issues


def show_preflight(report):
    from PySide6 import QtWidgets
    import qtmax

    native = json.loads(report)
    issues = inspect_scene(native)
    dialog = QtWidgets.QDialog(qtmax.GetQMaxMainWindow())
    dialog.setWindowTitle("导入 UE 前检查 · 第 0 帧")
    dialog.resize(880, 500)
    layout = QtWidgets.QVBoxLayout(dialog)
    counts = Counter(row[0] for row in issues)
    summary = "，".join(f"{key} {counts[key]} 项" for key in ("导出错误", "规范", "首次创建", "提示") if counts[key])
    layout.addWidget(QtWidgets.QLabel(f"已检查 {len(native['meshes'])} 个桥接网格。{summary or '全部通过。'}"))
    table = QtWidgets.QTreeWidget()
    table.setHeaderLabels(["类型", "对象", "检查结果与处理方式"])
    table.setRootIsDecorated(False)
    for row in issues:
        table.addTopLevelItem(QtWidgets.QTreeWidgetItem(list(row)))
    table.resizeColumnToContents(0)
    table.resizeColumnToContents(1)
    table.setWordWrap(True)
    def select_node(item, _column):
        name = item.text(1)
        node = rt.getNodeByName(name, exact=True)
        if node is not None:
            rt.select(node)
    table.itemDoubleClicked.connect(select_node)
    table.setToolTip("双击问题行可在 Max 中选中对应节点。")
    layout.addWidget(table)
    close = QtWidgets.QPushButton("关闭")
    close.clicked.connect(dialog.accept)
    layout.addWidget(close)
    dialog.exec()
