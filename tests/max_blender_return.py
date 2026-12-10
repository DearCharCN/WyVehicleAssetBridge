"""Run inside an empty, disposable Max scene with the installed bridge and Blender."""
import ctypes
import json
import os
import tempfile
import time
import uuid
from ctypes import wintypes
from pathlib import Path

from pymxs import runtime as rt


def check():
    assert not list(rt.objects), "Use an empty test scene"
    name = "BridgeTest_" + uuid.uuid4().hex
    node = rt.convertToPoly(rt.box(name=name))
    rt.select(node)
    assert rt.actionMan.executeAction(0x681c4bd3, "1")
    user32 = ctypes.windll.user32
    find = user32.FindWindowExW
    find.argtypes = [wintypes.HWND, wintypes.HWND, wintypes.LPCWSTR, wintypes.LPCWSTR]
    find.restype = wintypes.HWND
    panel = None
    while True:
        panel = find(None, panel, "WyVehicleAssetBridge.NativePanel", None)
        assert panel, "The vehicle panel must be open"
        pid = wintypes.DWORD()
        user32.GetWindowThreadProcessId(panel, ctypes.byref(pid))
        if pid.value == os.getpid():
            break
    button = find(panel, None, "Button", "发送到 Blender")
    assert button
    root = Path(tempfile.gettempdir())
    before = set(root.glob("WyVehicleBlender-*"))
    user32.SendMessageW(button, 0xF5, 0, 0)
    for session in set(root.glob("WyVehicleBlender-*")) - before:
        row = json.loads((session / "input.json").read_text("utf8"))["rows"][0]
        if row["name"] == name:
            break
    else:
        raise AssertionError("The selected test node was not sent")

    # Replace the object reference while keeping the same node and identical editable-poly data.
    old_base = rt.getHandleByAnim(node.baseObject)
    clone = rt.copy(node)
    rt.instanceReplace(node, clone)
    rt.delete(clone)
    assert rt.getHandleByAnim(node.baseObject) != old_base
    data = row["data"]
    data["positions"][0][0] += 1

    def send():
        (session / "test.tmp").write_text(json.dumps({"rows": [{"id": row["id"], "data": data}]}), "utf8")
        (session / "test.tmp").replace(session / "return.json")
        reply = session / "reply.json"
        deadline = time.monotonic() + 20
        while not reply.is_file():
            assert time.monotonic() < deadline, "Max did not answer"
            rt.windows.processPostedMessages()
            time.sleep(.02)
        result = json.loads(reply.read_text("utf8"))
        reply.unlink()
        return result

    point = rt.polyop.getVert(node, 1)
    rt.polyop.setVert(node, 1, point + rt.point3(2, 0, 0))
    assert "网格" in send()["error"]
    rt.polyop.setVert(node, 1, point)
    bend = rt.Bend()
    rt.addModifier(node, bend)
    assert "修改器" in send()["error"]
    rt.deleteModifier(node, bend)
    assert send()["ok"]
    assert rt.classOf(node.baseObject) == rt.Editable_Poly
    assert rt.polyop.getNumFaces(node) == len(data["triangles"])
    assert rt.polyop.getVert(node, 1) != point
    rt.execute("max undo")
    assert rt.polyop.getVert(node, 1) == point
    return session


if __name__ == "__main__":
    check()
