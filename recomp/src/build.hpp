// The supported build's identity and the regions of its code: the part of
// game.hpp the runtime needs too (no tool headers, no std::format).
#pragma once

#include <cstdint>
#include <span>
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

// The releases of the game, each a build description. A pinned one has its
// SHA-256 recorded and every fact game.hpp holds is its own, checked when it
// is lifted. An unchecked one is known by its certificate (title ID and
// game region) and, once recorded, its timestamp: `qilin lift` finds what it
// can of it by shape (shape.hpp, anchors.inc: XDK symbols and byte patterns)
// and stops naming what it couldn't find, and what the runtime still holds
// only the pinned build's address for (game.hpp, kRuntimePinned).
// Europe/Australia shares the USA layout. The Japan/Asia revision needs
// relocated code, data and runtime structure offsets.
struct BuildDescription {
    std::string_view name;    // "USA"
    std::string_view title;   // "Grabbed by the Ghoulies (USA)"
    uint32_t title_id = 0;    // the certificate's
    uint32_t regions = 0;     // the certificate's game regions: 1 North America, 2 Japan, 4 the rest of the world
    uint32_t timestamp = 0;   // the XBE header's; 0: not recorded
    std::string_view sha256;  // empty: not pinned
    bool reference_layout = true;  // shares the USA executable's virtual addresses
    bool pinned() const { return !sha256.empty(); }
};
inline constexpr BuildDescription kBuilds[] = {
    {"USA", "Grabbed by the Ghoulies (USA)", 0x4D530053u, 1, 1064426049u, "a2a5bbe51ecc11392612bad30ee4238b796d4d0ed7262e7d23dc4120388294b1"},
    {"Europe", "Grabbed by the Ghoulies (Europe, Australia)", 0x4D530053u, 4, 1064426049u, "d4dbd77b4c15560ac907493926f49ad1e6391d595b0dbc8f978a4f258fd23249"},
    {"Japan", "Grabbed by the Ghoulies (Japan, Asia)", 0x4D530053u, 2, 1069151685u, "ca63ba526a1a41823bbabbf6bc4c3cced1f3b67ad45c70b27805632bba052d17", false},
};

enum class BuildMatch { Pinned, Unchecked, None };
struct SelectedBuild {
    const BuildDescription* build = nullptr;
    BuildMatch match = BuildMatch::None;
};

// Which description an executable is: by SHA-256 first (a pinned build),
// then by title ID, region and timestamp (the timestamp only where one is
// recorded). The pinned build's certificate with another hash (a modified
// executable) is that build unchecked. `builds` is kBuilds but in the tests
// (identify's, which describe their own executables).
inline SelectedBuild select_build(std::span<const BuildDescription> builds, std::string_view sha256, uint32_t title_id, uint32_t regions,
                                  uint32_t timestamp) {
    for (const BuildDescription& b : builds)
        if (b.pinned() && sha256 == b.sha256) return {&b, BuildMatch::Pinned};
    for (const BuildDescription& b : builds)
        if (title_id == b.title_id && (regions & b.regions) && (!b.timestamp || timestamp == b.timestamp))
            return {&b, BuildMatch::Unchecked};
    return {};
}
inline SelectedBuild select_build(std::string_view sha256, uint32_t title_id, uint32_t regions, uint32_t timestamp) {
    return select_build(kBuilds, sha256, title_id, regions, timestamp);
}

// .text by region (docs/code-analysis.md): which are lifted, and the names
// reports use. Shared by the CFG (coverage) and the runtime (reports).
inline const std::vector<TextRegion> kTextRegions = {
    {"game", 0x11000, 0x14A840, true},       {"xapi", 0x14A840, 0x152780, false},
    {"rare-libs", 0x152780, 0x165C00, true}, {"crt", 0x165C00, 0x1707B0, false},
    {"eh-funclets", 0x1707B0, 0x171020, true},
};

}  // namespace qilin::game
