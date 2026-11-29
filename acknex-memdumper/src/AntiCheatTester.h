#pragma once
#include <Windows.h>
namespace md {
struct ProbeResult { bool openProcess=false, query=false, read=false; DWORD openError=0, queryError=0, readError=0; };
// Read-only access probes. No protection changes or writes are attempted.
class AntiCheatTester { public: static ProbeResult Run(DWORD pid); };
}
