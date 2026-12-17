// `qilin identify <folder> --json [--build <title>]`: what the player's game
// data is, for the downloads' launcher (tools/player-kit/launcher), as the
// contract every Qilin project's recompiler keeps (ADOPTING.md there). One
// JSON object on standard output:
//
//   {"ok": true|false, "title": "...", "id": "...", "version": "...", "build": "...", "checked": true|false, "message": "..."}
//
// and the exit code: 0 when it is the supported build, 3 when it can be read
// but isn't (another game, another release: the message names what it is
// and what's needed), 2 when it can't be read at all (missing, not an
// extracted disc, damaged, incomplete). The message is a plain sentence for
// the player, shown as it is. `build` is the release build.hpp's kBuilds
// names it as ("USA", "Europe", "Japan"; empty: none), and `checked` whether
// it is the pinned build (by default.xbe's SHA-256).
//
// The release is chosen by game::select_build (build.hpp): the pinned USA
// build by its SHA-256; another release by its certificate (title ID and
// game region) as unchecked, named with its SHA-256, timestamp, title ID and
// regions, and exit 3 while it can't be built (game.hpp's kRuntimePinned
// isn't empty: `qilin lift` stops on it), else exit 0 with "checked": false.
// The USA certificate and timestamp with another SHA-256 is a changed or
// damaged default.xbe, refused (3).
//
// Here the data is an extracted Xbox disc: a folder holding default.xbe and
// the game's own folders. The XBE's certificate names the game (its title
// ID and game regions), its SHA-256 the build; the folders xwavebank, bundles
// and demand must be there too. A disc image (an Xbox .iso or .xiso),
// chosen itself or in the folder chosen, is named from the default.xbe read
// out of it; with --allow-disc-image (the launcher, which extracts it with
// `qilin extract`) it is taken as the disc, else it is told to be extracted
// first. Nothing is written, and only default.xbe (and a disc image's
// directories) is read.
#pragma once

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>

#include "build.hpp"

namespace qilin {

struct Identity {
    int code = 2;  // 0, 3 or 2, as above
    bool ok = false;
    std::string title, id, version, message;
    std::string build;     // kBuilds' name of the release it is ("USA"); empty: none
    bool checked = false;  // the pinned build, by its SHA-256
};

// The build a download supports (build.hpp's pinned USA build).
struct SupportedBuild {
    std::string_view title;    // "Grabbed by the Ghoulies (USA)", game.txt's `build`
    std::string_view game;     // "Grabbed by the Ghoulies": the game's name, for another release's message
    std::string_view product;  // "MS-083", as the certificate's title ID reads
    uint32_t title_id = 0;     // the certificate's
    uint32_t timestamp = 0;    // the XBE header's (seconds since 1970, UTC)
};

// The one this port runs: the USA release (docs/xbe-analysis.md).
inline constexpr SupportedBuild kGhoulies{"Grabbed by the Ghoulies (USA)", "Grabbed by the Ghoulies", "MS-083", 0x4D530053u, 1064426049u};

// `input` is the extracted disc's folder (or its default.xbe); `want` a
// build's title (empty: the supported one); with `allow_disc_image`, a
// disc image is taken as the disc too. `releases` is build.hpp's kBuilds but
// in the tests.
Identity identify(const std::filesystem::path& input, std::string_view want = {}, const SupportedBuild& build = kGhoulies,
                  bool allow_disc_image = false, std::span<const game::BuildDescription> releases = game::kBuilds);

// The same for an XBE's bytes, with whether the disc's folders were found
// (identify() looks for them): the tests' entry point. `kind` is what the
// player chose, for the messages about another game or release ("extracted
// disc", "Xbox disc image"; empty: unsaid).
Identity identify_xbe(std::span<const uint8_t> xbe, std::string_view missing_folder, const SupportedBuild& build = kGhoulies,
                      std::string_view kind = {}, std::span<const game::BuildDescription> releases = game::kBuilds);

std::string to_json(const Identity& identity);

// "24 September 2003", the UTC date of an XBE timestamp.
std::string xbe_date(uint32_t timestamp);

}  // namespace qilin
