#include "PatternScanner.h"
namespace md {
std::vector<Match> PatternScanner::Scan(const std::vector<uint8_t>& d,const std::vector<Signature>& ss){std::vector<Match> out;for(const auto&s:ss){if(s.bytes.empty()||s.bytes.size()>d.size())continue;for(size_t i=0;i+s.bytes.size()<=d.size();++i){bool ok=true;for(size_t j=0;j<s.bytes.size();++j)if(s.bytes[j]>=0&&d[i+j]!=static_cast<uint8_t>(s.bytes[j])){ok=false;break;}if(ok)out.push_back({s.label,i});}}return out;}
// Generic instruction fragments are heuristic indicators only, never proof of cheating.
std::vector<Signature> PatternScanner::BuiltinSignatures(){return { {"common timing-loop fragment",{0xF2,0x0F,0x10,-1}}, {"common memory-write fragment",{0x89,-1,-1,0x00}}, {"common relative-call fragment",{0xE8,-1,-1,-1,-1}} };}
}
