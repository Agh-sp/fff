#include "ProcessFinder.h"

#include <TlHelp32.h>

#include "Logger.h"
#include "Util.h"

namespace md {

// ---------------------------------------------------------------------------
// Find by executable name (CreateToolhelp32Snapshot + Process32First/Next).
// ---------------------------------------------------------------------------
std::optional<DWORD> ProcessFinder::FindByName(const std::wstring& processName) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) {
        Logger::Error("CreateToolhelp32Snapshot failed: " + std::to_string(GetLastError()));
        return std::nullopt;
    }

    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    std::optional<DWORD> result;
    if (Process32FirstW(snap, &entry)) {
        do {
            if (processName == entry.szExeFile) {
                result = entry.th32ProcessID;
                break;
            }
        } while (Process32NextW(snap, &entry));
    }
    CloseHandle(snap);
    return result;
}

// ---------------------------------------------------------------------------
// Find by window title (EnumWindows + GetWindowTextW).
// ---------------------------------------------------------------------------
namespace {

struct WindowSearchCtx {
    std::wstring substring;
    DWORD        pid = 0;
};

BOOL CALLBACK EnumWindowsProc(HWND hwnd, LPARAM lParam) {
    auto* ctx = reinterpret_cast<WindowSearchCtx*>(lParam);
    if (!IsWindowVisible(hwnd)) return TRUE;
    wchar_t title[512];
    const int len = GetWindowTextW(hwnd, title, 512);
    if (len > 0 && std::wstring(title).find(ctx->substring) != std::wstring::npos) {
        GetWindowThreadProcessId(hwnd, &ctx->pid);
        return FALSE; // stop enumeration
    }
    return TRUE;
}

} // namespace

std::optional<DWORD> ProcessFinder::FindByWindowTitle(const std::wstring& titleSubstring) {
    WindowSearchCtx ctx{ titleSubstring, 0 };
    EnumWindows(EnumWindowsProc, reinterpret_cast<LPARAM>(&ctx));
    if (ctx.pid != 0) return ctx.pid;
    return std::nullopt;
}

// ---------------------------------------------------------------------------
// Module enumeration (CreateToolhelp32Snapshot + Module32First/Next).
// The first module in the list is the main executable.
// ---------------------------------------------------------------------------
std::vector<ModuleInfo> ProcessFinder::EnumerateModules(DWORD pid) {
    std::vector<ModuleInfo> modules;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
    if (snap == INVALID_HANDLE_VALUE) {
        Logger::Error("Module snapshot failed for PID " + std::to_string(pid) +
                      " (err " + std::to_string(GetLastError()) + ")");
        return modules;
    }

    MODULEENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    bool first = true;
    while (first ? Module32FirstW(snap, &entry) : Module32NextW(snap, &entry)) {
        first = false;
        ModuleInfo info;
        info.name        = entry.szModule;
        info.path        = entry.szExePath;
        info.baseAddress = reinterpret_cast<uint64_t>(entry.modBaseAddr);
        info.size        = entry.modBaseSize;
        info.isExe       = modules.empty(); // first entry = main exe
        modules.push_back(info);
    }
    CloseHandle(snap);
    return modules;
}

std::optional<ModuleInfo> ProcessFinder::GetMainModule(DWORD pid) {
    auto modules = EnumerateModules(pid);
    if (modules.empty()) return std::nullopt;
    return modules.front();
}

} // namespace md
