// The game as the owner has it: a disc image, an extracted disc's folder, or
// default.xbe itself. Runtime code too (no std::format).
#pragma once

#include <cstdint>
#include <expected>
#include <filesystem>
#include <string>
#include <vector>

namespace qilin {

inline constexpr uintmax_t kMaxExecutableBytes = 64ull * 1024 * 1024;
std::expected<std::vector<uint8_t>, std::string> read_xbe_file(const std::filesystem::path& path);

// The executable in an extracted disc. An empty path means it is absent.
std::expected<std::filesystem::path, std::string> find_extracted_xbe(const std::filesystem::path& folder);

// default.xbe's bytes, or what went wrong.
std::expected<std::vector<uint8_t>, std::string> load_game_executable(const std::string& path);
// Whether the file contains an Xbox volume descriptor.
bool is_disc_image(const std::string& path);

}  // namespace qilin
