#include "MemoryDumper.h"
#include "Logger.h"
#include "Util.h"
#include <algorithm>
#include <fstream>
#include <cstdint>
namespace md {
#pragma pack(push,1)
struct Header { char magic[8]; uint32_t version; uint32_t pid; uint64_t records; };
struct Record { uint64_t address; uint64_t size; uint32_t protection; uint32_t type; };
#pragma pack(pop)
static bool readable(DWORD p) { if (p & PAGE_GUARD || p & PAGE_NOACCESS) return false; DWORD b=p&0xff; return b==PAGE_READONLY||b==PAGE_READWRITE||b==PAGE_WRITECOPY||b==PAGE_EXECUTE_READ||b==PAGE_EXECUTE_READWRITE||b==PAGE_EXECUTE_WRITECOPY; }
static bool inImage(uint64_t a,uint64_t n,const std::vector<ModuleInfo>& ms){ for(const auto&m:ms) if(a<m.baseAddress+m.size && a+n>m.baseAddress)return true; return false; }
static std::string ownerOf(uint64_t a,uint64_t n,const std::vector<ModuleInfo>& ms){ for(const auto&m:ms) if(a<m.baseAddress+m.size && a+n>m.baseAddress) return WideToUtf8(m.name); return "(no enumerated module; private/mapped allocation)"; }
static const char* typeName(DWORD t){ switch(t){case MEM_IMAGE:return "image";case MEM_MAPPED:return "mapped";case MEM_PRIVATE:return "private allocation";default:return "unknown";} }
bool MemoryDumper::Dump(HANDLE process,const std::vector<ModuleInfo>& modules,const std::wstring& path,const DumpOptions& o,DumpStats& st){
 std::ofstream f(path,std::ios::binary|std::ios::trunc); if(!f){Logger::Error("Cannot create dump output");return false;}
 Header h{{'A','C','K','D','M','P','1','\0'},1,GetProcessId(process),0}; if(o.format==DumpFormat::Structured) f.write(reinterpret_cast<char*>(&h),sizeof(h));
 SYSTEM_INFO si{}; GetSystemInfo(&si); uint64_t cursor= reinterpret_cast<uint64_t>(si.lpMinimumApplicationAddress), end=reinterpret_cast<uint64_t>(si.lpMaximumApplicationAddress); std::vector<char> buf(1024*1024); uint64_t consumed=0;
 while(cursor<end && consumed<o.maxBytes){ MEMORY_BASIC_INFORMATION mbi{}; if(!VirtualQueryEx(process,reinterpret_cast<LPCVOID>(cursor),&mbi,sizeof(mbi)))break; uint64_t base=reinterpret_cast<uint64_t>(mbi.BaseAddress), size=mbi.RegionSize; if(!size||base+size<=cursor)break;
  bool selected=mbi.State==MEM_COMMIT&&readable(mbi.Protect)&&(o.filter==RegionFilter::AllReadable||((mbi.Type==MEM_IMAGE)&&inImage(base,size,modules)));
  if(selected){ Logger::Info("Region 0x"+ToHex(base)+" size=0x"+ToHex(size)+" category="+typeName(mbi.Type)+" owner="+ownerOf(base,size,modules)+" protection=0x"+ToHex(mbi.Protect)); uint64_t off=0; while(off<size&&consumed<o.maxBytes){ SIZE_T want=static_cast<SIZE_T>(std::min<uint64_t>(buf.size(),std::min(size-off,o.maxBytes-consumed))), got=0; if(!ReadProcessMemory(process,reinterpret_cast<LPCVOID>(base+off),buf.data(),want,&got)||got==0){++st.errors; Logger::Warn("ReadProcessMemory failed at 0x"+ToHex(base+off)+" err="+std::to_string(GetLastError())); off+=want; continue; }
    if(o.format==DumpFormat::Structured){Record r{base+off,got,mbi.Protect,mbi.Type};f.write(reinterpret_cast<char*>(&r),sizeof(r));} f.write(buf.data(),got);if(!f){Logger::Error("Writing dump failed");return false;} ++st.regions;st.bytes+=got;consumed+=got;off+=got; }
  }else ++st.skipped; cursor=base+size;
 }
 if(o.format==DumpFormat::Structured){h.records=st.regions; f.seekp(0);f.write(reinterpret_cast<char*>(&h),sizeof(h));} f.flush(); if(!f){Logger::Error("Finalizing dump failed");return false;} Logger::Info("Dump complete: bytes="+std::to_string(st.bytes)+" chunks="+std::to_string(st.regions)+" errors="+std::to_string(st.errors));return true;
}
}
