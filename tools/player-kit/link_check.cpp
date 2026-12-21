// Stands in for the code qilin lift makes from default.xbe (an empty table
// and the one function the start-up calls by name), so the player kit can be
// linked without it: CI builds this to show that libghoulies_kit.a and its
// system libraries are complete.
#include "guest.hpp"

namespace qilin::gen {
extern const Entry kFunctions[] = {{0u, nullptr}};
extern const size_t kFunctionCount = 0;
const Entry* lookup(uint32_t) { return nullptr; }
extern const XdkSymbolEntry kXdkSymbols[] = {{0u, "", ""}};
extern const size_t kXdkSymbolCount = 0;
extern const BuildAddress kBuildAddresses[] = {{"", 0u}};
extern const size_t kBuildAddressCount = 0;
extern const BuildRegion kBuildRegions[] = {{"", 0u, 0u}};
extern const size_t kBuildRegionCount = 0;
extern const char kBuildName[] = "";
extern const char kBuildSha256[] = "";
}  // namespace qilin::gen
