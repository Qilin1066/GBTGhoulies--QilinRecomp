// The disc's small files in memory (kernel_io.cpp's warm-up reads them there):
// texts and the pieces of a scene asked for as it plays, some 270 of them with
// 6 MB in all. The game opens each three times and reads it whole on the thread
// that draws, several in the frame a scene is asked for; from memory that is no
// wait on the disk, however long ago the system let go of the file.
//
// And of the 38 larger ones, 38 MB, those the scenes at hand can need
// (scene_files.hpp; kernel_io.cpp's SceneFiles reads them): 2 MB for any scene,
// and a map, a picture or two of 1 MB each for this one and the next.
#pragma once

#include <cstddef>
#include <cstdint>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace qilin::host::kept_files {

// The largest file kept, and the most bytes in all.
inline constexpr uint64_t kLargest = 256 * 1024, kMost = uint64_t(16) << 20;
// The same for the larger ones, counted apart.
inline constexpr uint64_t kLargestOfScene = uint64_t(2) << 20, kMostOfScenes = uint64_t(8) << 20;

// By a file's name under the disc's folder (kernel_io.cpp's disc_name). From any thread.
void keep(const std::string& name, std::string bytes);
// The larger ones: from now on only those of `names` are kept (the rest are let
// go of, once the game has closed them), and one of them is as its bytes come.
// `keep_of_scene` is false where there is no room for it.
void want_of_scene(std::vector<std::string> names);
bool keep_of_scene(const std::string& name, std::string bytes);
bool has(const std::string& name);
// A file kept, opened to be read; null if it isn't, or has another size than `size`.
std::unique_ptr<std::fstream> open(const std::string& name, std::optional<uint64_t> size);
std::unique_ptr<std::fstream> over(std::string bytes);  // any bytes, read as a file
bool in_memory(const std::fstream& file);  // one of these two gave
void clear();                              // (another disc's; files open stay as they are)
uint64_t bytes_kept();  // of the small ones
uint64_t bytes_of_scenes();

}  // namespace qilin::host::kept_files
