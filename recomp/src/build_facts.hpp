// What `qilin lift` finds in the build it is given (game.hpp's "Other
// builds"): the XDK symbol scan, the anchors, and what is derived from them,
// checked against the pinned build's facts or, for an unchecked build,
// reported with what couldn't be found. The result is the lift's
// gen/build.cpp, the runtime's tables for that build.
#pragma once

#include <cstdint>
#include <expected>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "build.hpp"
#include "xbe.hpp"
#include "xdk_scan.hpp"

namespace qilin {

struct FoundBuild {
    std::map<uint32_t, uint32_t> code_addresses;  // reference anchor to address in this build
    std::vector<XdkSymbolRow> symbols;                         // the scan's, then game.hpp's extra ones
    std::vector<std::pair<std::string, uint32_t>> addresses;   // game.hpp's kRuntimeAddresses in this build
    std::vector<TextRegion> text_regions;                      // .text's regions, derived
    std::vector<std::pair<uint32_t, uint32_t>> libraries;      // the library ranges, derived
};

// The facts of `xbe` (whose file is `file`), selected as `selected`: for the
// pinned build every anchor and derived fact must equal what game.hpp
// records; an unchecked build always stops (the error names everything not
// found, then what the runtime knows only for the pinned build).
std::expected<FoundBuild, std::string> find_build_facts(const Xbe& xbe, std::span<const uint8_t> file, const game::SelectedBuild& selected);

// gen/build.cpp: the tables the runtime takes from the lift (guest.hpp's
// gen::kXdkSymbols, kBuildAddresses, kBuildRegions, kBuildName), and the
// SHA-256 of the executable lifted (kBuildSha256: qilin_run takes that one).
std::string build_tables_source(const FoundBuild& found, std::string_view build_name, std::string_view sha256);

// anchors.inc's text for the pinned build: each anchored address with the
// XDK symbol the scan names there, or else a byte pattern unique to it.
std::expected<std::string, std::string> make_anchors(const Xbe& xbe, std::span<const uint8_t> file);

}  // namespace qilin
