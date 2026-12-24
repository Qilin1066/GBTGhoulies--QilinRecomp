// Other ghouls in the story's rooms (the settings' other_ghouls and mansion),
// by the number of the mansion: the same number, the same ghouls.
//
// A room is one bundle of the disc with all its ghouls: where they stand, the
// boxes they come from, the script with the room's rules, their models and
// movements. In 19 rooms some of four kinds that fight alike (imps, ninja
// imps, skeletons, zombies) can stand in for each other: one kind
// becomes another everywhere in the room, in its rules and signs too, and what
// the new kind needs is taken from another room's bundle. Two kinds never
// become the same one, so every rule asks what it asked, of as many. The game
// itself isn't changed and nothing is written into its save.
//
// Where a disc name becomes a file (kernel_io.cpp's resolve) this is asked
// after the mods. A room it doesn't know byte for byte stays the disc's own.
#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace qilin::host::other_ghouls {

constexpr uint32_t kKinds = 4;  // imp, ninja imp, skeleton, zombie
using Swap = std::array<uint8_t, kKinds>;  // for each kind the one that comes in its place

struct Room {
    const char* scene;                  // "chapter1_scene8_1playcam"
    uint32_t sum;                       // the check at the end of its bundle
    std::array<uint8_t, kKinds> may;    // for each kind a bit for every one it may become; 0: it isn't there, or stays
};
std::span<const Room> rooms();
// All a room can become; the room as it is, only where there is one other way.
std::vector<Swap> ways(const Room& room);
Swap swap_of(const Room& room, uint32_t mansion);

// A bundle's contents: `room` with its kinds swapped, and what they need out of
// `others` (each kind's own room, null where it isn't wanted). Empty: it isn't
// laid out as it should be.
std::vector<uint8_t> swapped(std::span<const uint8_t> room, const Swap& swap, const std::array<std::vector<uint8_t>, kKinds>& others);
// The room's bundle for this mansion, read from the disc and put together.
// Empty with `why`: it stays as it is.
std::vector<uint8_t> made(const std::filesystem::path& disc, const Room& room, const Swap& swap, std::string& why);

// Where the rooms are put, two at a time: a folder of its own, emptied here.
void start(const std::filesystem::path& folder, const std::filesystem::path& disc);
// The file for a disc name ("bundles/aid_script/..."), or none: the disc's.
std::optional<std::filesystem::path> stand_in(std::string_view name);
// The disc's name for a path stand_in gave, or null.
const std::string* name_of(const std::filesystem::path& path);
// Whether the room of this script ("ghoulies_chapter1_scene8_1playcam"), the one
// that is played or the next, has other ghouls.
bool changed(std::string_view script);

}  // namespace qilin::host::other_ghouls
