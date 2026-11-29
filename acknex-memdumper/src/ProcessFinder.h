#pragma once
// Finding the target process and enumerating its modules.

#include <Windows.h>

#include <optional>
#include <string>
#include <vector>

namespace md {

struct ModuleInfo {
    std::wstring name;        // e.g. L"Game.exe" or L"engine.dll"
    std::wstring path;        // full path on disk
    uint64_t     baseAddress = 0;
    uint64_t     size = 0;
    bool         isExe = false; // true for the main executable (first module)
};

class ProcessFinder {
public:
    // Find a PID by executable name, e.g. L"Game.exe".
    static std::optional<DWORD> FindByName(const std::wstring& processName);

    // Find a PID by top-level window title (substring match, visible windows only).
    static std::optional<DWORD> FindByWindowTitle(const std::wstring& titleSubstring);

    // Enumerate all modules (exe + DLLs) loaded in the process.
    // NOTE: build this tool as x86 when the target is a 32-bit Acknex game;
    //       module enumeration across architectures can be unreliable.
    static std::vector<ModuleInfo> EnumerateModules(DWORD pid);

    // The main executable module (first in the list), if any.
    static std::optional<ModuleInfo> GetMainModule(DWORD pid);
};

} // namespace md
