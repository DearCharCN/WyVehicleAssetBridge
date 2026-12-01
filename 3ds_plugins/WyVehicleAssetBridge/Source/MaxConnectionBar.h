#pragma once

#include <windows.h>

enum class WyConnectionState { Disconnected, Connecting, Connected };
inline constexpr UINT WyReconnectServiceMessage = WM_APP + 0x2f1;
inline constexpr UINT WyDisconnectServiceMessage = WM_APP + 0x2f2;

// Called from the Max UI thread. Repeating an unchanged state also repairs a
// bar destroyed by a workspace switch, without polling the Python interpreter.
void WyUpdateConnectionBar(WyConnectionState state, HWND serviceWindow);
void WyRemoveConnectionBar();
