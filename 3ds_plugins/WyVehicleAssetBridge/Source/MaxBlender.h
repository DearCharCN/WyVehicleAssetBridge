#pragma once
#include <windows.h>
#include <string>

bool WySendToBlender(HWND owner, HMODULE plugin);
std::wstring WyPollBlender();
void WyCloseBlenderLinks();
