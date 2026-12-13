#include "file_store.hpp"
#include <span>
#include <array>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <system_error>
#include <vector>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <io.h>
#include <process.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

namespace qilin::platform {
bool read_file(const std::filesystem::path& path, std::string& bytes) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec) || ec) return false;
    std::ifstream input(path, std::ios::binary);
    if (!input) return false;
    std::string candidate;
    char block[65536];
    for (;;) {
        input.read(block, sizeof(block));
        candidate.append(block, static_cast<size_t>(input.gcount()));
        if (input.bad()) return false;
        if (input.eof()) break;
        if (input.fail()) return false;
    }
    bytes = std::move(candidate);
    return true;
}

namespace {
enum class WriteMode { Replace, Create };

template <typename Write>
bool publish_file(const std::filesystem::path& destination, WriteMode mode, Write write) {
    static std::atomic<unsigned> serial{0};
#ifdef _WIN32
    const int pid = _getpid();
#else
    const int pid = static_cast<int>(getpid());
#endif
    std::filesystem::path temporary;
    std::FILE* file = nullptr;
    for (int attempt = 0; attempt < 32 && !file; ++attempt) {
        temporary = destination;
        temporary += ".tmp." + std::to_string(pid) + "." + std::to_string(serial.fetch_add(1));
#ifdef _WIN32
        file = _wfopen(temporary.c_str(), L"wbx");
#else
        file = std::fopen(temporary.c_str(), "wbx");
#endif
        if (!file && errno != EEXIST) break;
    }
    if (!file) return false;
    bool ok = write(file) && std::fflush(file) == 0;
#ifdef _WIN32
    if (ok) ok = _commit(_fileno(file)) == 0;
#else
    if (ok) ok = fsync(fileno(file)) == 0;
#endif
    if (std::fclose(file) != 0) ok = false;
    if (ok) {
#ifdef _WIN32
        DWORD flags = MOVEFILE_WRITE_THROUGH;
        if (mode == WriteMode::Replace) flags |= MOVEFILE_REPLACE_EXISTING;
        ok = MoveFileExW(temporary.c_str(), destination.c_str(), flags) != 0;
#else
        std::error_code ec;
        if (mode == WriteMode::Replace) {
            std::filesystem::rename(temporary, destination, ec);
        } else {
            // A link publishes all bytes at once and fails if the destination exists.
            std::filesystem::create_hard_link(temporary, destination, ec);
            if (!ec) {
                std::error_code ignored;
                std::filesystem::remove(temporary, ignored);
            }
        }
        ok = !ec;
        if (ok) {
            const auto parent = destination.has_parent_path() ? destination.parent_path() : std::filesystem::path(".");
            const int directory = open(parent.c_str(), O_RDONLY | O_DIRECTORY);
            if (directory >= 0) { (void)fsync(directory); close(directory); }
        }
#endif
    }
    if (!ok) {
        std::error_code ignored;
        std::filesystem::remove(temporary, ignored);
    }
    return ok;
}
} // namespace

bool atomic_write(const std::filesystem::path& destination, std::string_view text) {
    return publish_file(destination, WriteMode::Replace, [&](std::FILE* file) {
        return std::fwrite(text.data(), 1, text.size(), file) == text.size();
    });
}

bool atomic_create(const std::filesystem::path& destination, std::string_view text) {
    return publish_file(destination, WriteMode::Create, [&](std::FILE* file) {
        return std::fwrite(text.data(), 1, text.size(), file) == text.size();
    });
}

bool atomic_copy(const std::filesystem::path& source, const std::filesystem::path& destination) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(source, ec) || ec) return false;
    if (std::filesystem::equivalent(source, destination, ec) && !ec) return true;  // onto itself: nothing to do
    std::ifstream input(source, std::ios::binary);
    if (!input) return false;
    return publish_file(destination, WriteMode::Replace, [&](std::FILE* file) {
        std::array<char, 65536> buffer;
        for (;;) {
            input.read(buffer.data(), buffer.size());
            const auto count = static_cast<size_t>(input.gcount());
            if (input.bad() || (input.fail() && !input.eof()) || std::fwrite(buffer.data(), 1, count, file) != count) return false;
            if (input.eof()) break;
        }
        // Closed before the replacement (Windows won't rename over an open file).
        input.clear(); input.close();
        return !input.fail();
    });
}
} // namespace qilin::platform
