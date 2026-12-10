// The supported build's identity and the regions of its code: the part of
// game.hpp the runtime needs too (no tool headers, no std::format).
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "regions.hpp"

namespace qilin::game {

inline constexpr std::string_view kTitle = "Grabbed by the Ghoulies";

// SHA-256 of the supported default.xbe (USA), lower-case hex. `qilin info`
// prints a file's; every command refuses another build unless given
// --any-build.
// (Not constexpr: code that asks whether it is recorded must not be a
// constant condition to the compiler.)
inline const std::string kSha256 = "a2a5bbe51ecc11392612bad30ee4238b796d4d0ed7262e7d23dc4120388294b1";

// .text by region (docs/code-analysis.md): which are lifted, and the names
// reports use. Shared by the CFG (coverage) and the runtime (reports).
inline const std::vector<TextRegion> kTextRegions = {
    {"game", 0x11000, 0x14A840, true},       {"xapi", 0x14A840, 0x152780, false},
    {"rare-libs", 0x152780, 0x165C00, true}, {"crt", 0x165C00, 0x1707B0, false},
    {"eh-funclets", 0x1707B0, 0x171020, true},
};

}  // namespace qilin::game
