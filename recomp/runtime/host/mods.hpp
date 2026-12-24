// Mods: a folder each in the data folder's "mods", whose files stand in for
// the disc's of the same names (docs/mods.md). The disc isn't touched: where a
// disc name becomes a file of the host's (kernel_io.cpp's resolve) this is
// asked first, and what reads the file then needn't know.
//
// Which are on, and which goes first, is the setting [mods] use, read as the
// game starts. Without one, active() is false and nothing else here is asked.
#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "../ui/mods_shown.hpp"

namespace qilin::host::mods {

// The mods of `folder` that are on, the first going before the others. `disc`
// is mounted by now if it's an image. With `ahead` a thread looks at every
// file, so a damaged one is known before the game asks for it.
void start(const std::filesystem::path& folder, const std::vector<std::string>& wanted, const std::filesystem::path& disc, bool ahead = true);

bool active();
// A name is the disc's own, in lower case with '/' between ("bundles/common.bnl").
// Whether a mod that is on has a file of this name, a damaged one too.
bool has(std::string_view name);
// The file that stands in for it: of the first mod with one that is whole.
// Looked at when first asked for, and again once it has changed.
std::optional<std::filesystem::path> stand_in(std::string_view name);
// The disc's name for a path stand_in gave, or null.
const std::string* name_of(const std::filesystem::path& path);
// The mod whose file is read for this name; empty: the disc's own is.
std::string whose(std::string_view name);

// What is wrong with a file under a disc name, or "": it isn't laid out as the
// game's are, and the game would stop at it for good.
std::string fault(const std::filesystem::path& file, std::string_view name, const std::filesystem::path& disc);

// The game stops at its disc-error screen, having opened this file last.
void disc_error(std::string_view name);
// What to tell the player about them (Notice::Mods).
std::string notice();

// For the menu: those in the folder by name, and any of `wanted` that isn't
// there. The folder is made if `make`.
std::vector<ModShown> shown(const std::vector<std::string>& wanted, bool make);

}  // namespace qilin::host::mods
