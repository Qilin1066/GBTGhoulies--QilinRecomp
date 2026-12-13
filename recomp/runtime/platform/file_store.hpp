#pragma once
#include <cstdio>
#include <filesystem>
#include <functional>
#include <string_view>
#include <string>

namespace qilin::platform {
// Unique sibling temporary, checked write/flush/close, then atomic replacement.
// Failure before replacement preserves the destination, including on Windows.
bool read_file(const std::filesystem::path& path, std::string& bytes);
// Stream a regular file through the same checked replacement path.
bool atomic_copy(const std::filesystem::path& source, const std::filesystem::path& destination);
bool atomic_write(const std::filesystem::path& destination, std::string_view text);
// Publish a complete new file only if no entry already exists at the destination.
bool atomic_create(const std::filesystem::path& destination, std::string_view text);
// Publish after the emitter, file sync and close all succeed.
bool atomic_create(const std::filesystem::path& destination, const std::function<bool(std::FILE*)>& emit);
}
