#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

#include "path.hpp"
#include "platform/file_store.hpp"

namespace qilin::gfx::capture {

// What a capture needs free to begin: its pictures and render targets, and
// their .tar while both are there. (A scene with many targets can take more.)
inline constexpr uint64_t kRoom = uint64_t(128) << 20;

inline std::filesystem::path archive_for(const std::filesystem::path& folder) {
    return std::filesystem::path(folder).concat(".tar");
}

inline std::filesystem::path reserve_folder(const std::filesystem::path& parent) {
    std::error_code ec;
    std::filesystem::create_directories(parent, ec);
    if (ec) return {};
    const auto now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    for (int attempt = 0; attempt < 60; ++attempt) {
        const auto stamp = now + attempt;
        std::tm local{};
#ifdef _WIN32
        if (localtime_s(&local, &stamp) != 0) return {};
#else
        if (!localtime_r(&stamp, &local)) return {};
#endif
        char name[32];
        if (!std::strftime(name, sizeof name, "%Y%m%d-%H%M%S", &local)) return {};
        const auto folder = parent / name;
        if (std::filesystem::exists(archive_for(folder), ec)) continue;
        if (ec) return {};
        if (std::filesystem::create_directory(folder, ec)) return folder;
        if (ec && ec != std::errc::file_exists) return {};
    }
    return {};
}

namespace detail {

// `mtime`: seconds since 1970, each entry's date (the files were all made
// moments ago; 0 showed them dated 1970 once extracted).
inline bool add_file(std::FILE* out, const std::filesystem::path& file, uint64_t mtime) {
    static constexpr uint64_t max_size = (uint64_t{1} << 33) - 1;
    const auto name = qilin::utf8_path(file.filename());
    if (name.empty() || name.size() > 99) return false;
    std::ifstream in(file, std::ios::binary | std::ios::ate);
    const auto length = in.tellg();
    if (length < 0 || !in.seekg(0)) return false;
    const auto size = static_cast<uint64_t>(length);
    if (size > max_size) return false;

    char header[512] = {};
    std::memcpy(header, name.data(), name.size());
    std::snprintf(header + 100, 8, "%07o", 0644u);
    std::snprintf(header + 108, 8, "%07o", 0u);
    std::snprintf(header + 116, 8, "%07o", 0u);
    std::snprintf(header + 124, 12, "%011llo", static_cast<unsigned long long>(size));
    std::snprintf(header + 136, 12, "%011llo", static_cast<unsigned long long>(std::min<uint64_t>(mtime, (uint64_t{1} << 33) - 1)));
    std::memset(header + 148, ' ', 8);
    header[156] = '0';
    std::memcpy(header + 257, "ustar", 6);
    header[263] = header[264] = '0';
    unsigned sum = 0;
    for (const char ch : header) sum += static_cast<unsigned char>(ch);
    std::snprintf(header + 148, 7, "%06o", sum);
    header[155] = ' ';
    if (std::fwrite(header, 1, sizeof header, out) != sizeof header) return false;

    char block[65536];
    for (uint64_t remaining = size; remaining;) {
        const auto bytes = static_cast<size_t>(std::min<uint64_t>(remaining, sizeof block));
        if (!in.read(block, static_cast<std::streamsize>(bytes)) || std::fwrite(block, 1, bytes, out) != bytes) return false;
        remaining -= bytes;
    }
    static const char zeros[512] = {};
    const auto padding = static_cast<size_t>((512 - size % 512) % 512);
    return std::fwrite(zeros, 1, padding, out) == padding;
}

}  // namespace detail

// Only remove files after the archive has been synced and published. A pre-existing
// archive, a failed read, or a short write leaves the capture folder intact.
// `why`, if given, says what kept it from being packed.
inline bool pack_flat_capture(const std::filesystem::path& folder, std::string* why = nullptr) {
    std::vector<std::filesystem::path> files;
    uint64_t size = 0;
    std::error_code ec;
    if (why) *why = "its files can't be read or the archive can't be written";
    for (std::filesystem::directory_iterator dir(folder, ec), end; dir != end && !ec; dir.increment(ec)) {
        if (!std::filesystem::is_regular_file(dir->symlink_status(ec)) || ec) return false;
        files.push_back(dir->path());
        size += 1024 + dir->file_size(ec);
        if (ec) return false;
    }
    if (ec) return false;
    // Without room for a second copy, not begun: the game stood still while
    // the disk filled to its last byte, to no end (and saves need some).
    std::error_code space_ec;
    const auto space = std::filesystem::space(folder, space_ec);
    if (!space_ec && space.available < size + (uint64_t(16) << 20)) {
        if (why) *why = "the disk has no room for the archive";
        return false;
    }
    std::sort(files.begin(), files.end(), [](const auto& a, const auto& b) {
        return qilin::utf8_path(a.filename()) < qilin::utf8_path(b.filename());
    });
    const auto path = archive_for(folder);
    if (std::filesystem::exists(path, ec) || ec) return false;
    const auto now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    const uint64_t mtime = now > 0 ? static_cast<uint64_t>(now) : 0;
    if (!qilin::platform::atomic_create(path, [&](std::FILE* archive) {
        for (const auto& file : files)
            if (!detail::add_file(archive, file, mtime)) return false;
        static const char end[1024] = {};
        return std::fwrite(end, 1, sizeof end, archive) == sizeof end;
    })) return false;
    for (const auto& file : files) std::filesystem::remove(file, ec);
    std::filesystem::remove(folder, ec);
    return true;
}

}  // namespace qilin::gfx::capture
