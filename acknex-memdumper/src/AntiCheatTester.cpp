#include "AntiCheatTester.h"
#include "Logger.h"
namespace md {
ProbeResult AntiCheatTester::Run(DWORD pid){ProbeResult r; HANDLE h=OpenProcess(PROCESS_QUERY_INFORMATION|PROCESS_VM_READ,FALSE,pid);r.openProcess=h!=nullptr;if(!h){r.openError=GetLastError();Logger::Warn("Read-only OpenProcess denied, error="+std::to_string(r.openError));return r;} MEMORY_BASIC_INFORMATION mbi{};r.query=VirtualQueryEx(h,reinterpret_cast<LPCVOID>(0x10000),&mbi,sizeof(mbi))!=0;if(!r.query)r.queryError=GetLastError();char c;SIZE_T n=0;r.read=ReadProcessMemory(h,mbi.BaseAddress?mbi.BaseAddress:reinterpret_cast<LPCVOID>(0x10000),&c,1,&n)!=0&&n==1;if(!r.read)r.readError=GetLastError();CloseHandle(h);Logger::Info("Probe results: open="+std::to_string(r.openProcess)+" query="+std::to_string(r.query)+" read="+std::to_string(r.read));return r;}
}
