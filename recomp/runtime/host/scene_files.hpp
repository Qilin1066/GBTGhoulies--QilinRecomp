// The large files of the disc's demand folder a scene is about to need, by the
// game's own tables (kernel_io.cpp's SceneFiles has them read ahead).
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "guest.hpp"

namespace qilin::host {

// A resource's file by its name ("aid_model_..."): demand/ and the game's hash
// of the name in eight digits (0x358B0).
std::string demand_file(std::string_view resource);

// Those any scene can need at any moment: the book that closes and opens
// between scenes, the picture that runs down instead of it, and the pictures of
// the pause menu.
std::vector<std::string> files_of_any_scene();

// Those of one scene, by its bundle's name (disc_name: "bundles/aid_script/
// ghoulies_chapter1_scene4_2playcam.bnl"), soonest first: the map its pause menu
// opens on, then what the screens before the next scene and before this one
// show (a map, a chapter's title). None for another file, nor in a build whose
// tables lie elsewhere.
std::vector<std::string> files_of_scene(const rt::Mem& m, std::string_view bundle);

}  // namespace qilin::host
