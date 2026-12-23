// The disc's small files in memory (kernel_io.cpp's warm-up reads them there):
// texts and the pieces of a scene asked for as it plays, some 270 of them with
// 6 MB in all. The game opens each three times and reads it whole on the thread
// that draws, several in the frame a scene is asked for; from memory that is no
// wait on the disk, however long ago the system let go of the file.
#pragma once

#include <cstddef>
#include <cstdint>
#include <fstream>
#include <memory>
#include <optional>
#include <string>

namespace qilin::host::kept_files {

// The largest file kept, and the most bytes in all.
inline constexpr uint64_t kLargest = 256 * 1024, kMost = uint64_t(16) << 20;

// By a file's name under the disc's folder (kernel_io.cpp's disc_name). From any thread.
void keep(const std::string& name, std::string bytes);
// A file kept, opened to be read; null if it isn't, or has another size than `size`.
std::unique_ptr<std::fstream> open(const std::string& name, std::optional<uint64_t> size);
std::unique_ptr<std::fstream> over(std::string bytes);  // any bytes, read as a file
bool in_memory(const std::fstream& file);  // one of these two gave
void clear();                              // (another disc's; files open stay as they are)
uint64_t bytes_kept();

}  // namespace qilin::host::kept_files
