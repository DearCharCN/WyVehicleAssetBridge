#include "MaxConnectionBar.h"
#include <max.h>
#include <maxscript/maxscript.h>
#include <string>

namespace
{
constexpr wchar_t BarProperty[] = L"WyVehicleAssetBridge.ConnectionBar";
constexpr wchar_t ModuleName[] = L"_wy_vehicle_bridge_connection_bar";
HWND Host = nullptr;
WyConnectionState LastState = WyConnectionState::Disconnected;
ULONGLONG RetryAt = 0;
bool ModuleLoaded = false;

// Used for both a Python string literal and its enclosing MAXScript string.
std::wstring Quote(const std::wstring& value, wchar_t delimiter)
{
    std::wstring text(1, delimiter);
    for (wchar_t c : value)
    {
        if (c == L'\n') text += L"\\n";
        else if (c != L'\r')
        {
            if (c == delimiter || c == L'\\') text += L'\\';
            text += c;
        }
    }
    text += delimiter;
    return text;
}

bool ExecutePython(const std::wstring& code)
{
    const std::wstring script = L"if (python.execute " + Quote(code, L'"') + L") == #success then 1 else 0";
    FPValue result;
    return ExecuteMAXScriptScript(script.c_str(), MAXScript::ScriptSource::NonEmbedded, TRUE, &result)
        && static_cast<int>(result.type) == TYPE_INT && result.i == 1;
}

bool LoadPythonModule(int resourceId, const wchar_t* moduleName)
{
    // PySide6 and qtmax ship with Max 2025. Embed the UI in the GUP so that
    // running it requires neither an external script path nor a second Qt SDK.
    HMODULE module;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            BarProperty, &module))
        return false;
    HRSRC resource = FindResourceW(module, MAKEINTRESOURCEW(resourceId), RT_RCDATA);
    if (!resource) return false;
    const auto* bytes = static_cast<const char*>(LockResource(LoadResource(module, resource)));
    const int size = static_cast<int>(SizeofResource(module, resource));
    const int count = bytes ? MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes, size, nullptr, 0) : 0;
    if (!count) return false;
    std::wstring source(count, L'\0');
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes, size, source.data(), count))
        return false;
    const auto name = Quote(moduleName, L'\'');
    return ExecutePython(L"import sys as _wy_sys, types as _wy_types\n"
                         L"_wy_module = _wy_types.ModuleType(" + name + L")\n"
                         L"exec(" + Quote(source, L'\'') + L", _wy_module.__dict__)\n"
                         L"_wy_sys.modules[" + name + L"] = _wy_module\n"
                         L"del _wy_module, _wy_sys, _wy_types");
}
}

void WyUpdateConnectionBar(WyConnectionState state, HWND serviceWindow)
{
    if (!serviceWindow || !IsWindow(serviceWindow)) return;
    if (Host && serviceWindow != Host) WyRemoveConnectionBar();
    const bool attached = GetPropW(serviceWindow, BarProperty) != nullptr;
    if (attached && state == LastState) return;
    if (GetTickCount64() < RetryAt) return;
    Host = serviceWindow;
    RetryAt = GetTickCount64() + 2000;
    if (!ModuleLoaded) ModuleLoaded = LoadPythonModule(19761, ModuleName);
    if (!ModuleLoaded) return;
    const auto call = L"__import__(" + Quote(ModuleName, L'\'') + L").update("
        + std::to_wstring(static_cast<int>(state)) + L", "
        + std::to_wstring(reinterpret_cast<UINT_PTR>(serviceWindow)) + L", "
        + std::to_wstring(WyReconnectServiceMessage) + L", " + std::to_wstring(WyDisconnectServiceMessage) + L")";
    if (ExecutePython(call) && GetPropW(Host, BarProperty))
    {
        LastState = state;
        RetryAt = 0;
    }
}

void WyRemoveConnectionBar()
{
    if (Host) RemovePropW(Host, BarProperty);
    if (ModuleLoaded)
        ExecutePython(L"__import__('sys').modules.pop(" + Quote(ModuleName, L'\'') + L").remove()");
    Host = nullptr;
    ModuleLoaded = false;
    RetryAt = 0;
}

bool WyShowAutoSkin()
{
    return LoadPythonModule(19762, L"_wy_vehicle_auto_skin") &&
           ExecutePython(L"__import__('_wy_vehicle_auto_skin').show()");
}

bool WyCreateStandardMaterial()
{
    return LoadPythonModule(19763, L"_wy_vehicle_standards") &&
           ExecutePython(L"__import__('_wy_vehicle_standards').show_material()");
}

bool WyShowPreflight(const std::wstring& nativeReport)
{
    return LoadPythonModule(19763, L"_wy_vehicle_standards") &&
           ExecutePython(L"__import__('_wy_vehicle_standards').show_preflight(" + Quote(nativeReport, L'\'') + L")");
}
