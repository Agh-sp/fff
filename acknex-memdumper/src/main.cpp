#include <Windows.h>
#include <iostream>
#include <string>
#include "AntiCheatTester.h"
#include "Logger.h"
#include "MemoryDumper.h"
#include "ProcessFinder.h"
#include "PatternScanner.h"
#include "Util.h"
#include <fstream>
#include <vector>
using namespace md;
static void Usage(){std::cout<<"Acknex Memory Diagnostics (authorized testing only)\n"
 <<"  acknex-memdumper --name Game.exe [--out dump.bin] [--format raw|dmp] [--scope all|modules] [--max-mb N] [--probe] [--scan]\n"
 <<"  acknex-memdumper --title \"window title\" [options]\n";}
int main(int argc,char**argv){Logger::Init("acknex-memdumper.log");std::wstring name,title,out=L"acknex-dump.bin";bool probe=false,scan=false;DumpOptions opt;
 for(int i=1;i<argc;++i){std::string a=argv[i];auto val=[&]()->std::string{return i+1<argc?argv[++i]:"";};if(a=="--name")name=Utf8ToWide(val());else if(a=="--title")title=Utf8ToWide(val());else if(a=="--out")out=Utf8ToWide(val());else if(a=="--probe")probe=true;else if(a=="--scan")scan=true;else if(a=="--format"){auto v=val();opt.format=(v=="dmp")?DumpFormat::Structured:DumpFormat::Raw;}else if(a=="--scope"){auto v=val();opt.filter=(v=="modules")?RegionFilter::ImageOnly:RegionFilter::AllReadable;}else if(a=="--max-mb"){try{opt.maxBytes=std::stoull(val())*1024ull*1024ull;}catch(...){Usage();return 2;}}else{Usage();return 2;}}
 if(name.empty()&&title.empty()){Usage();Logger::Close();return 2;}auto pid=name.empty()?ProcessFinder::FindByWindowTitle(title):ProcessFinder::FindByName(name);if(!pid){Logger::Error("Target process not found");Logger::Close();return 3;}Logger::Info("Selected PID "+std::to_string(*pid));if(probe)AntiCheatTester::Run(*pid);
 HANDLE h=OpenProcess(PROCESS_QUERY_INFORMATION|PROCESS_VM_READ,FALSE,*pid);if(!h){Logger::Error("OpenProcess failed: "+std::to_string(GetLastError()));Logger::Close();return 4;}auto modules=ProcessFinder::EnumerateModules(*pid);Logger::Info("Enumerated modules: "+std::to_string(modules.size()));DumpStats stats;bool ok=MemoryDumper::Dump(h,modules,out,opt,stats);CloseHandle(h);if(ok&&scan){std::ifstream in(out,std::ios::binary);std::vector<uint8_t> data((std::istreambuf_iterator<char>(in)),{});auto matches=PatternScanner::Scan(data,PatternScanner::BuiltinSignatures());for(const auto&m:matches)Logger::Warn("Heuristic signature candidate: "+m.label+" at file offset 0x"+ToHex(m.offset));if(matches.empty())Logger::Info("No built-in heuristic fragments matched (not evidence of a clean process)");}Logger::Close();return ok?0:5;}
