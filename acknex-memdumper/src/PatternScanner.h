#pragma once
#include <cstdint>
#include <string>
#include <vector>
namespace md {
struct Signature { std::string label; std::vector<int> bytes; }; // -1 is wildcard
struct Match { std::string label; uint64_t offset; };
class PatternScanner { public: static std::vector<Match> Scan(const std::vector<uint8_t>& data,const std::vector<Signature>& signatures); static std::vector<Signature> BuiltinSignatures(); };
}
