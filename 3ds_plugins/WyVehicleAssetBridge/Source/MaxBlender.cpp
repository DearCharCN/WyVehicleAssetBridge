#include "MaxBlender.h"
#include "MaxScene.h"
#include <commdlg.h>
#include <objbase.h>
#include <shlwapi.h>
#include <tlhelp32.h>
#include <filesystem>
#include <fstream>
#include <list>

namespace
{
namespace fs = std::filesystem;
using Json = nlohmann::json;
struct Session
{
    fs::path folder;
    Json state, reply;
    HANDLE process = nullptr;
    ~Session()
    {
        if (process) CloseHandle(process);
        std::error_code ec;
        if (folder.empty()) return;
        for (const auto* n : {L"input.json", L"opened", L"return.json", L"reply.json", L"reply.tmp", L"return.tmp"})
            fs::remove(folder / n, ec);
        fs::remove(folder, ec);
    }
};
std::list<Session> sessions;

fs::path BlenderExe(HWND owner)
{
    wchar_t path[32768]{};
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot != INVALID_HANDLE_VALUE)
    {
        PROCESSENTRY32W item{};
        item.dwSize = sizeof(item);
        for (BOOL ok = Process32FirstW(snapshot, &item); ok; ok = Process32NextW(snapshot, &item))
        {
            if (_wcsicmp(item.szExeFile, L"blender.exe")) continue;
            HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, item.th32ProcessID);
            DWORD count = ARRAYSIZE(path);
            const bool found = proc && QueryFullProcessImageNameW(proc, 0, path, &count);
            if (proc) CloseHandle(proc);
            if (found) { CloseHandle(snapshot); return path; }
        }
        CloseHandle(snapshot);
    }
    DWORD count = ARRAYSIZE(path);
    if (SUCCEEDED(AssocQueryStringW(ASSOCF_NONE, ASSOCSTR_EXECUTABLE, L".blend", L"open", path, &count)) &&
        !_wcsicmp(fs::path(path).filename().c_str(), L"blender.exe") && fs::is_regular_file(path)) return path;
    if (SearchPathW(nullptr, L"blender.exe", nullptr, ARRAYSIZE(path), path, nullptr)) return path;
    path[0] = 0;
    OPENFILENAMEW file{sizeof(file)};
    file.hwndOwner = owner; file.lpstrFile = path; file.nMaxFile = ARRAYSIZE(path);
    file.lpstrFilter = L"Blender (blender.exe)\0blender.exe\0";
    file.lpstrTitle = L"选择用于编辑的 Blender";
    file.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    return GetOpenFileNameW(&file) ? fs::path(path) : fs::path();
}
void Write(const fs::path& file, const Json& data)
{
    std::ofstream out;
    out.exceptions(std::ios::badbit | std::ios::failbit);
    out.open(file, std::ios::binary);
    out << data;
    out.close();
}
}

bool WySendToBlender(HWND owner, HMODULE plugin)
{
    Json state;
    auto rows = WyBlenderSelection(state);
    const auto exe = BlenderExe(owner);
    if (exe.empty()) return false;
    wchar_t module[MAX_PATH * 4]{};
    if (!GetModuleFileNameW(plugin, module, ARRAYSIZE(module)))
        throw std::runtime_error("无法定位 Max 插件。");
    auto script = fs::path(module).parent_path() / L"VehicleBlender.py";
    if (!fs::is_regular_file(script)) throw std::runtime_error("插件包缺少 VehicleBlender.py，请重新安装 Max 插件。");
    GUID guid{};
    wchar_t token[40]{};
    if (FAILED(CoCreateGuid(&guid)) || !StringFromGUID2(guid, token, ARRAYSIZE(token)))
        throw std::runtime_error("无法创建 Blender 会话。");
    const auto folder = fs::temp_directory_path() / (std::wstring(L"WyVehicleBlender-") + token);
    if (!fs::create_directory(folder)) throw std::runtime_error("无法建立 Blender 交换目录。");
    auto& link = sessions.emplace_back();
    link.folder = folder;
    link.state = std::move(state);
    try
    {
        Write(folder / L"input.json", {{"version", 1}, {"rows", std::move(rows)}});
        std::wstring args = L"\"" + exe.wstring() + L"\" --python \"" + script.wstring() + L"\" -- \"" + folder.wstring() + L"\"";
        STARTUPINFOW startup{sizeof(startup)};
        PROCESS_INFORMATION process{};
        if (!CreateProcessW(exe.c_str(), args.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process))
            throw std::runtime_error("无法启动 Blender，请检查 blender.exe 的路径。");
        CloseHandle(process.hThread);
        link.process = process.hProcess;
    }
    catch (...) { sessions.pop_back(); throw; }
    return true;
}

std::wstring WyPollBlender()
{
    std::wstring status;
    for (auto it = sessions.begin(); it != sessions.end();)
    {
        auto& s = *it;
        if (fs::remove(s.folder / L"opened"))
            status = L"Blender 已打开选中的模型，可在 Blender 视图顶部点击「送回 Max」。";
        const auto request = s.folder / L"return.json";
        if (s.reply.is_null() && fs::is_regular_file(request))
        {
            try
            {
                if (fs::file_size(request) > 512ull * 1024 * 1024) throw std::runtime_error("单次回传超过 512 MB，请分批发送。");
                std::ifstream file(request, std::ios::binary);
                auto payload = Json::parse(file);
                WyReceiveBlenderMeshes(s.state, payload.at("rows"));
                s.reply = {{"ok", true}, {"count", payload.at("rows").size()}};
                status = L"已将 Blender 修改写回原 Max 节点，可按 Ctrl+Z 撤销。";
            }
            catch (const std::exception& e)
            {
                s.reply = {{"ok", false}, {"error", e.what()}};
                status = L"Blender 回传未完成，详情见 Blender 的望月载具面板。";
            }
        }
        if (!s.reply.is_null())
        {
            Write(s.folder / L"reply.tmp", s.reply);
            fs::remove(request);
            fs::rename(s.folder / L"reply.tmp", s.folder / L"reply.json");
            s.reply = nullptr;
        }
        if (WaitForSingleObject(s.process, 0) == WAIT_OBJECT_0) it = sessions.erase(it);
        else ++it;
    }
    return status;
}
void WyCloseBlenderLinks() { sessions.clear(); }
