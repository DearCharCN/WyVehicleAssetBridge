"""3ds Max 2025 vehicle skinning. Run Script opens a read-only preview."""
from collections import Counter
from dataclasses import dataclass, field
import hashlib
import re
import struct

import pymxs
from pymxs import runtime as rt


RIGID = {
    **dict.fromkeys(("Body", "Engine", "Interior", "SeatFL", "SeatFR", "Sidepedals"), "Body"),
    "DoorModelFL": "A_DoorFL", "DoorModelFR": "A_DoorFR",
    "DoorWindowFL": "A_DoorWindowFL", "DoorWindowFR": "A_DoorWindowFR",
    "MirrorFL": "P_Door_MirrorFL", "MirrorFR": "P_Door_MirrorFR",
    "Hood": "P_Hood", "FrontKit": "P_FrontKit", "RearKit": "P_RearKit",
    "SteerWheel": "D_SteerWheel",
}

# Ordered vertex runs measured from SportCar_106_06.max. Each run ends at its 1-based index.
_UP, _BASE, _ROT = ("A_SpoilerBMUpDown",), ("A_Spoiler",), ("A_SpoilerRotate",)
_BLEND = (*_ROT, *_UP, *_BASE, "P_Spoiler")  # Each of the four influences is 0.25.
# Skin's bone list includes editable influences even when they have no painted vertices.
REFERENCE_BONES = {
    "DoorModelFL": ("P_Door_MirrorFL", "A_DoorWindowFL", "A_DoorFL", "P_DoorFL"),
    "DoorModelFR": ("P_Door_MirrorFR", "A_DoorWindowFR", "A_DoorFR", "P_DoorFR"),
    "Spoiler": _BLEND,
}
SPOILERS = {
    "435f4575a301518d61c6877ec158f1d734012bf75bdacc3c58817b07c2efaa4d":
        [(230, _UP), (359, _BASE), (742, _UP), (875, _BASE), (892, _UP), (1098, _BASE)],
    "6187269d1a827506c0e8b33abbc5653507022b9f59e17e72807cd8db20bbdc8b":
        [(221, _BASE), (371, _UP), (391, _BASE), (589, _UP), (609, _BASE), (657, _UP)],
    "40abdabe13c11f0c8212318501d1bae2c39eff825baa4173dd1215f81e1ab978":
        [(36, _ROT), (37, _BLEND), (38, _ROT), (42, _BLEND), (78, _ROT), (82, _BLEND),
         (83, _ROT), (84, _BLEND), (427, _ROT)],
}


@dataclass
class SkinTarget:
    node: object
    skin: object
    bones: dict
    runs: list


@dataclass
class SkinPlan:
    targets: list = field(default_factory=list)
    notes: list = field(default_factory=list)


def _topology(mesh):
    digest = hashlib.sha256(struct.pack("<I", mesh.numverts))
    for index in range(1, mesh.numfaces + 1):
        digest.update(struct.pack("<III", *map(int, rt.getFace(mesh, index))))
    return digest.hexdigest()


def inspect_scene():
    plan = SkinPlan()
    nodes = list(rt.objects)
    names = Counter(str(node.name) for node in nodes)
    roots = [node for node in nodes if str(node.name) == "Root"]
    if len(roots) != 1:
        raise ValueError(f"需要唯一的 Root 骨骼，当前有 {len(roots)} 个。")
    root = roots[0]
    bones = {}
    pending = [root]
    while pending:
        bone = pending.pop()
        if bone.name in bones:
            raise ValueError(f"Root 下骨骼重名：{bone.name}")
        bones[str(bone.name)] = bone
        pending.extend(bone.children)

    with pymxs.attime(0):
        for node in sorted(nodes, key=lambda n: str(n.name)):
            name = str(node.name)
            match = re.fullmatch(r"(LOD[0-7])_(.+)", name)
            if not match:
                continue
            group, part = match.groups()
            parent = node.parent
            while parent is not None and parent.name != group:
                parent = parent.parent
            if parent is None or parent.parent != root.parent:
                plan.notes.append(f"{name}　检查 {group} 与 Root 的层级")
                continue
            if re.fullmatch(r"(Tire|Hub)[FB]?_[0-9]{4}|Brake[FRB]", part):
                plan.notes.append(f"{name}　静态件")
                continue
            base = re.sub(r"_[0-9]{4}$", "", part)
            if "spoiler" in base.lower():
                base = "Spoiler"
            if base not in RIGID and base != "Spoiler":
                plan.notes.append(f"{name}　参考车无此部件映射")
                continue
            if names[name] != 1 or rt.superClassOf(node) != rt.GeometryClass:
                plan.notes.append(f"{name}　重名或不是网格")
                continue
            modifiers = list(node.modifiers)
            skin = modifiers[0] if len(modifiers) == 1 and rt.classOf(modifiers[0]) == rt.Skin else None
            if modifiers and skin is None:
                plan.notes.append(f"{name}　请检查现有修改器栈")
                continue
            if skin is not None and base not in REFERENCE_BONES:
                plan.notes.append(f"{name}　保留已有 Skin")
                continue
            if rt.InstanceMgr.GetInstances(node, pymxs.byref(None))[0] != 1:
                plan.notes.append(f"{name}　请先确认共享实例的处理方式")
                continue
            required = REFERENCE_BONES[base] if base in REFERENCE_BONES else (RIGID[base],)
            missing = set(required) - bones.keys()
            if missing:
                plan.notes.append(f"{name}　缺少骨骼：{', '.join(sorted(missing))}")
                continue
            runs = []
            if skin is not None:
                existing = list(rt.skinOps.getBoneNodes(skin))
                if any(b.name in required and b != bones[b.name] for b in existing):
                    plan.notes.append(f"{name}　Skin 使用了 Root 骨架外的同名骨骼，请核对")
                    continue
                absent = [b for b in required if bones[b] not in existing]
                if not absent:
                    plan.notes.append(f"{name}　参考骨骼已齐全，保留已有 Skin")
                    continue
                if any(n != node and skin in list(n.modifiers) for n in rt.refs.dependentNodes(skin)):
                    plan.notes.append(f"{name}　多个网格共用同一个 Skin，请先确认实例")
                    continue
                note = "保留权重，补齐 " + ", ".join(absent)
            else:
                mesh = node.mesh
                if not mesh.numverts or not mesh.numfaces:
                    plan.notes.append(f"{name}　空网格")
                    continue
                note = "→　" + ", ".join(required)
                if base == "Spoiler":
                    runs = SPOILERS.get(_topology(mesh))
                    if runs is None:
                        runs = [(mesh.numverts, _BASE)]
                        note += "（新拓扑，100% 初绑 A_Spoiler，需手调）"
                else:
                    runs = [(mesh.numverts, (RIGID[base],))]
            plan.targets.append(SkinTarget(node, skin, {b: bones[b] for b in required}, runs))
            plan.notes.append(f"{name}　{note}")
    return plan


def _vertex_weights(skin, vertex, handles):
    ids, weights = rt.skinOps.getVertexBoneIDsAndWeights(skin, vertex)
    return {handles[i - 1]: w for i, w in zip(ids, weights) if w}


def _register_bones(skin, bones):
    existing = list(rt.skinOps.getBoneNodes(skin))
    for bone in bones.values():
        if bone not in existing:
            rt.skinOps.addBone(skin, bone, 1)
    registered = list(rt.skinOps.getBoneNodes(skin))
    if any(b not in registered for b in bones.values()):
        raise ValueError("Skin 未能登记全部参考骨骼。")
    return registered


def _repair_skin(target):
    skin = target.skin
    handles = [b.handle for b in rt.skinOps.getBoneNodes(skin)]
    count = rt.skinOps.getNumberVertices(skin)
    before = [_vertex_weights(skin, v, handles) for v in range(1, count + 1)]
    handles = [b.handle for b in _register_bones(skin, target.bones)]
    ids = {h: i for i, h in enumerate(handles, 1)}
    # Adding an envelope can redistribute unpainted vertices. Leave unaffected rows untouched.
    for v, saved in enumerate(before, 1):
        if _vertex_weights(skin, v, handles) != saved:
            rt.skinOps.replaceVertexWeights(skin, v, [ids[h] for h in saved], list(saved.values()))
            actual = _vertex_weights(skin, v, handles)
            if actual.keys() != saved.keys() or any(abs(actual[h] - saved[h]) > 1e-6 for h in saved):
                raise ValueError(f"{target.node.name} 顶点 {v} 原权重无法保留，已撤销本次操作。")


def apply_skin(plan):
    if not plan.targets:
        return 0
    # Keep the vertex loop inside Max. SkinOps addresses influences by bone ID, not list order.
    assign = rt.execute("""(fn wySetSkinRun skin first last ids weights = (
        for v = first to last do (
            if (skinOps.ReplaceVertexWeights skin v ids weights) == false do
                throw ("SkinOps failed on vertex " + v as string)
        )
    ))""")
    failure = None
    with pymxs.undo(True, "载具自动蒙皮"), pymxs.attime(0), pymxs.animate(False):
        try:
            for target in plan.targets:
                node, runs = target.node, target.runs
                if list(node.modifiers) != ([target.skin] if target.skin is not None else []):
                    raise ValueError(f"{node.name} 的修改器栈已更改，请重新检查。")
                if target.skin is not None:
                    _repair_skin(target)
                    continue
                skin = rt.Skin()
                rt.addModifier(node, skin)
                registered = _register_bones(skin, target.bones)
                if rt.skinOps.getNumberVertices(skin) != runs[-1][0]:
                    raise ValueError(f"{node.name} 的 Skin 顶点数与基网格不一致。")
                ids = {b.name: i for i, b in enumerate(registered, 1)}
                first = 1
                for last, names in runs:
                    assign(skin, first, last, [ids[n] for n in names], [1.0 / len(names)] * len(names))
                    first = last + 1
        except Exception as error:
            # pymxs rolls back the undo block and suppresses its exception.
            failure = error
            raise
    if failure is not None:
        raise failure
    return len(plan.targets)


def show():
    import qtmax
    from PySide6 import QtWidgets

    window = qtmax.GetQMaxMainWindow()
    try:
        plan = inspect_scene()
        box = QtWidgets.QMessageBox(window)
        box.setWindowTitle("载具自动蒙皮")
        repairs = sum(t.skin is not None for t in plan.targets)
        box.setText(f"可新建蒙皮 {len(plan.targets) - repairs} 件，补齐已有蒙皮骨骼 {repairs} 件。")
        box.setInformativeText("展开详细信息可核对逐件映射。")
        box.setDetailedText("\n".join(plan.notes) or "未找到 LOD 部件。")
        apply = box.addButton("应用蒙皮修正", box.ButtonRole.AcceptRole)
        apply.setEnabled(bool(plan.targets))
        close = box.addButton("关闭", box.ButtonRole.RejectRole)
        box.setDefaultButton(close)
        box.exec()
        if box.clickedButton() == apply:
            count = apply_skin(plan)
            QtWidgets.QMessageBox.information(window, "载具自动蒙皮", f"已处理 {count} 个部件，可使用 Ctrl+Z 撤销。")
    except Exception as error:
        QtWidgets.QMessageBox.critical(window, "载具自动蒙皮", str(error))


if __name__ == "__main__":
    show()
