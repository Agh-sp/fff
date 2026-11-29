#pragma once
#include <Windows.h>
#include <string>
#include <vector>
#include "ProcessFinder.h"
namespace md {
enum class DumpFormat { Raw, Structured };
enum class RegionFilter { AllReadable, ImageOnly };
struct DumpOptions { RegionFilter filter = RegionFilter::AllReadable; DumpFormat format = DumpFormat::Raw; size_t maxBytes = 1024ull * 1024ull * 1024ull; };
struct DumpStats { uint64_t regions=0, bytes=0, skipped=0, errors=0; };
class MemoryDumper {
public:
 static bool Dump(HANDLE process, const std::vector<ModuleInfo>& modules, const std::wstring& path, const DumpOptions& options, DumpStats& stats);
};
}
