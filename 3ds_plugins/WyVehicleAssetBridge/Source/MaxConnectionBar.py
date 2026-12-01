import ctypes
from ctypes import wintypes

from PySide6 import QtCore, QtGui, QtWidgets
import qtmax
import shiboken6


_property = 'WyVehicleAssetBridge.ConnectionBar'
_user32 = ctypes.WinDLL('user32', use_last_error=True)
_user32.SetPropW.argtypes = [wintypes.HWND, wintypes.LPCWSTR, wintypes.HANDLE]
_user32.GetPropW.argtypes = [wintypes.HWND, wintypes.LPCWSTR]
_user32.GetPropW.restype = wintypes.HANDLE
_user32.RemovePropW.argtypes = [wintypes.HWND, wintypes.LPCWSTR]
_user32.RemovePropW.restype = wintypes.HANDLE
_user32.PostMessageW.argtypes = [wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM]

_widget = None
_state_label = None
_button = None
_disconnect = None
_labels = ('UE 未连接', 'UE 正在连接', 'UE 已连接')


def _clear_marker(host, marker):
    if _user32.GetPropW(host, _property) == marker:
        _user32.RemovePropW(host, _property)


def update(state, host, reconnect_message, disconnect_message):
    global _widget, _state_label, _button, _disconnect
    if QtWidgets.QApplication.closingDown():
        return
    if _widget is None or not shiboken6.isValid(_widget):
        main = qtmax.GetQMaxMainWindow()
        if main is None:
            return
        bar = main.findChild(QtWidgets.QStatusBar, '', QtCore.Qt.FindDirectChildrenOnly)
        if bar is None:
            return
        widget = QtWidgets.QWidget(bar)
        widget.setObjectName('WyVehicleAssetBridgeConnectionBar')
        layout = QtWidgets.QVBoxLayout(widget)
        layout.setContentsMargins(2, 0, 2, 0)
        layout.setSpacing(0)
        _state_label = QtWidgets.QLabel(widget)
        _state_label.setObjectName('WyVehicleAssetBridgeConnectionState')
        _state_label.setAlignment(QtCore.Qt.AlignCenter)
        _state_label.setAccessibleName('望月载具工具 UE 连接状态')
        _button = QtWidgets.QToolButton(widget)
        _button.setObjectName('WyVehicleAssetBridgeReconnect')
        _button.setText('重新连接')
        _button.setToolTip('重新连接望月 UE 编辑器')
        _button.setFocusPolicy(QtCore.Qt.NoFocus)
        _disconnect = QtWidgets.QToolButton(widget)
        _disconnect.setObjectName('WyVehicleAssetBridgeDisconnect')
        _disconnect.setText('断开连接')
        _disconnect.setToolTip('断开与望月 UE 编辑器的连接')
        _disconnect.setFocusPolicy(QtCore.Qt.NoFocus)
        layout.addWidget(_state_label)
        actions = QtWidgets.QHBoxLayout()
        actions.setSpacing(2)
        actions.setAlignment(QtCore.Qt.AlignCenter)
        actions.addWidget(_button)
        actions.addWidget(_disconnect)
        layout.addLayout(actions)
        bar.addPermanentWidget(widget)
        _widget = widget
        marker = id(widget)
        # A workspace change may destroy the status bar. In that case the
        # service will attach once more to the new main window's status bar.
        widget.destroyed.connect(lambda *_: _clear_marker(host, marker))
        _button.clicked.connect(lambda: _user32.PostMessageW(host, reconnect_message, 0, 0)
                                if _user32.GetPropW(host, _property) == marker else None)
        _disconnect.clicked.connect(lambda: _user32.PostMessageW(host, disconnect_message, 0, 0)
                                    if _user32.GetPropW(host, _property) == marker else None)
        _user32.SetPropW(host, _property, marker)
    _state_label.setText(_labels[state])
    palette = _state_label.palette()
    dark = palette.color(QtGui.QPalette.Window).lightness() < 128
    colors = ('#efc76d', '#b6c9eb', '#8dd29b') if dark else ('#805700', '#335584', '#196435')
    palette.setColor(QtGui.QPalette.WindowText, QtGui.QColor(colors[state]))
    _state_label.setPalette(palette)
    _button.setEnabled(state != 1)
    _disconnect.setVisible(state == 2)


def remove():
    global _widget, _state_label, _button, _disconnect
    if _widget is not None and shiboken6.isValid(_widget) and not QtWidgets.QApplication.closingDown():
        _widget.parentWidget().removeWidget(_widget)
        _widget.deleteLater()
    _widget = _state_label = _button = _disconnect = None
