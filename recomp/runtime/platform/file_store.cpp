#include "file_store.hpp"
#include <span>
#include <array>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <chrono>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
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
#if defined(__linux__)
#include <sys/syscall.h>
#endif
#include <sys/file.h>
#include <unistd.h>
#endif

namespace qilin::platform {
namespace {
bool valid_path(const std::filesystem::path& path) {
    return !path.empty() &&
           path.native().find(std::filesystem::path::value_type{}) == std::filesystem::path::string_type::npos;
}
}
bool read_file(const std::filesystem::path& path, std::string& bytes) {
    if (!valid_path(path)) return false;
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

#if !defined(_WIN32)
bool sync_descriptor(int fd) {
#if defined(__APPLE__)
    // (fsync alone leaves the bytes in the drive's own cache there; a file system without this call still has fsync.)
    if (fcntl(fd, F_FULLFSYNC) == 0) return true;
#endif
    int result;
    do {
        result = fsync(fd);
    } while (result == -1 && errno == EINTR);
    return result == 0;
}
#endif

void remove_staging_file(const std::filesystem::path& path) {
#if defined(_WIN32)
    for (int attempt = 0;; ++attempt) {
        if (DeleteFileW(path.c_str())) return;
        const DWORD error = GetLastError();
        if (attempt == 50 || (error != ERROR_SHARING_VIOLATION && error != ERROR_LOCK_VIOLATION))
            return;
        Sleep(10);
    }
#else
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
#endif
}

enum class WriteMode { Replace, Create };

#ifdef _WIN32
bool publish_windows(const std::filesystem::path& source, const std::filesystem::path& destination,
                     bool replace) {
    const DWORD flags = MOVEFILE_WRITE_THROUGH | (replace ? MOVEFILE_REPLACE_EXISTING : 0);
    // A read-only file in the way (settings copied from an archive, a disc or
    // another computer keep the attribute) is replaced as elsewhere, where a
    // rename doesn't ask the file it replaces: here every write of it was
    // refused for good. The attribute is put back if it can't be replaced after all.
    DWORD cleared = 0;
    const auto refused = [&](DWORD error) {
        if (cleared) (void)SetFileAttributesW(destination.c_str(), cleared);
        SetLastError(error);
        return false;
    };
    // Indexers and sync clients can briefly hold either file without delete sharing.
    for (int tries = 0;; ++tries) {
        if (MoveFileExW(source.c_str(), destination.c_str(), flags)) return true;
        const DWORD error = GetLastError();
        if (tries == 50 ||
            (error != ERROR_ACCESS_DENIED && error != ERROR_SHARING_VIOLATION && error != ERROR_LOCK_VIOLATION))
            return refused(error);
        const DWORD attributes = GetFileAttributesW(destination.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES) {
            if (GetLastError() != ERROR_FILE_NOT_FOUND) return refused(error);
        } else if (!replace || (attributes & FILE_ATTRIBUTE_DIRECTORY)) {
            return refused(error);
        } else if (attributes & FILE_ATTRIBUTE_READONLY) {
            if (cleared || !SetFileAttributesW(destination.c_str(), attributes & ~DWORD(FILE_ATTRIBUTE_READONLY))) return refused(error);
            cleared = attributes;
            continue;
        }
        Sleep(10);
    }
}
#else
bool publish_new(const std::filesystem::path& source, const std::filesystem::path& destination) {
#if defined(__linux__) && defined(SYS_renameat2)
    constexpr unsigned rename_noreplace = 1;
    if (syscall(SYS_renameat2, AT_FDCWD, source.c_str(), AT_FDCWD, destination.c_str(), rename_noreplace) == 0) return true;
    if (errno != ENOSYS && errno != EINVAL && errno != EOPNOTSUPP) return false;
#elif defined(__APPLE__) && defined(RENAME_EXCL)
    if (renamex_np(source.c_str(), destination.c_str(), RENAME_EXCL) == 0) return true;
    if (errno != EINVAL && errno != EOPNOTSUPP && errno != ENOTSUP) return false;
#endif
    // A hard link makes the whole file visible and fails if it already exists.
    if (link(source.c_str(), destination.c_str()) == 0) {
        (void)unlink(source.c_str());
        return true;
    }
    bool no_links = errno == EPERM || errno == EOPNOTSUPP || errno == ENOSYS;
#if ENOTSUP != EOPNOTSUPP
    no_links = no_links || errno == ENOTSUP;
#endif
    if (!no_links) return false;
    // A filesystem without hard links either (FAT, exFAT, some FUSE mounts):
    // the name is reserved by creating it exclusively, which fails if any
    // entry is there, and the whole file is then renamed over that empty
    // placeholder. Until the rename (or after a crash between the two) the
    // destination is empty, never partly written.
    const int reserved = open(destination.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0666);
    if (reserved < 0) return false;
    (void)close(reserved);
    if (std::rename(source.c_str(), destination.c_str()) == 0) return true;
    const int error = errno;
    (void)unlink(destination.c_str());  // the placeholder, so a retry can create it
    errno = error;
    return false;
}
#endif

template <typename Write>
bool publish_file(const std::filesystem::path& requested, WriteMode mode, Write write) {
    if (!valid_path(requested)) return false;
    std::error_code path_error;
    const auto destination = std::filesystem::absolute(requested, path_error);
    if (path_error) return false;
    static std::atomic<unsigned> serial{0};
#ifdef _WIN32
    const int pid = _getpid();
#else
    const int pid = static_cast<int>(getpid());
#endif
    std::filesystem::path temporary;
    std::FILE* file = nullptr;
    for (int attempt = 0; attempt < 32 && !file; ++attempt) {
        temporary = destination.parent_path() /
                    (".qilin.tmp.write." + std::to_string(pid) + "." +
                     std::to_string(serial.fetch_add(1, std::memory_order_relaxed)));
#ifdef _WIN32
        file = _wfopen(temporary.c_str(), L"wbx");
#else
        file = std::fopen(temporary.c_str(), "wbx");
#endif
        if (!file && errno != EEXIST) break;
    }
    if (!file) return false;
    bool ok = false;
    try {
        ok = write(file) && std::fflush(file) == 0 && std::ferror(file) == 0;
    } catch (...) {
        std::fclose(file);
        remove_staging_file(temporary);
        throw;
    }
#ifdef _WIN32
    if (ok) ok = _commit(_fileno(file)) == 0;
#else
    if (ok) ok = sync_descriptor(fileno(file));
#endif
    if (std::fclose(file) != 0) ok = false;
    if (ok) {
#ifdef _WIN32
        ok = publish_windows(temporary, destination, mode == WriteMode::Replace);
#else
        std::error_code ec;
        if (mode == WriteMode::Replace) {
            std::filesystem::rename(temporary, destination, ec);
            ok = !ec;
        } else {
            ok = publish_new(temporary, destination);
        }
        if (ok) {
            const auto parent = destination.has_parent_path() ? destination.parent_path() : std::filesystem::path(".");
            const int directory = open(parent.c_str(), O_RDONLY | O_DIRECTORY);
            if (directory >= 0) { (void)sync_descriptor(directory); close(directory); }
        }
#endif
    }
    if (!ok) remove_staging_file(temporary);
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

bool atomic_create(const std::filesystem::path& destination, const std::function<bool(std::FILE*)>& emit) {
    return publish_file(destination, WriteMode::Create, [&](std::FILE* file) { return emit(file); });
}

std::filesystem::path keep_aside(const std::filesystem::path& file, const char* suffix, std::string_view text) {
    for (int n = 0; n < 1000; ++n) {
        std::filesystem::path aside = file;
        aside += suffix;
        if (n) aside += "." + std::to_string(n);
        std::error_code ec;
        std::string there;
        if (read_file(aside, there)) {
            if (there == text) return aside;
        } else if (std::filesystem::symlink_status(aside, ec).type() == std::filesystem::file_type::not_found) {
            return atomic_create(aside, text) ? aside : std::filesystem::path();
        }
    }
    return {};
}

bool atomic_copy(const std::filesystem::path& source, const std::filesystem::path& destination) {
    if (!valid_path(source) || !valid_path(destination)) return false;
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

namespace {
// The lock files this process holds (one, in a game): kept so unlock_folder can let them go.
std::mutex g_held_mutex;
#ifdef _WIN32
std::vector<HANDLE> g_held;
#else
std::vector<int> g_held;
#endif
}  // namespace

bool lock_folder(const std::filesystem::path& folder, const char* name, unsigned wait_ms, std::string* error) {
    if (!valid_path(folder)) return true;
    const std::filesystem::path path = folder / name;
    const std::u8string u8 = path.u8string();
    const std::string shown(u8.begin(), u8.end());
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(wait_ms);
    for (;;) {
#ifdef _WIN32
        // No sharing: a second open fails while this handle lives (to unlock_folder or the process's end).
        // Deleted when the handle closes (on unlock, or by Windows when the process ends, however it ends), so
        // no .lock is left in the folder after the game for a player to take as a sign it didn't close properly.
        const HANDLE h = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE | DELETE, 0, nullptr, OPEN_ALWAYS,
                                     FILE_ATTRIBUTE_NORMAL | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            const std::lock_guard lock(g_held_mutex);
            g_held.push_back(h);
            if (error) error->clear();
            return true;
        }
        const DWORD code = GetLastError();
        if (code != ERROR_SHARING_VIOLATION && code != ERROR_LOCK_VIOLATION) {
            if (error) *error = shown + " can't be opened (error " + std::to_string(code) + "): another copy of the game won't be noticed";
            return true;
        }
#else
        const int fd = open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
        if (fd < 0) {
            if (error) *error = shown + " can't be opened (" + std::strerror(errno) + "): another copy of the game won't be noticed";
            return true;
        }
        if (flock(fd, LOCK_EX | LOCK_NB) == 0) {   // (the descriptor stays open, and locked, to unlock_folder or the process's end)
            const std::lock_guard lock(g_held_mutex);
            g_held.push_back(fd);
            if (error) error->clear();
            return true;
        }
        const int code = errno;
        close(fd);
        if (code != EWOULDBLOCK) {
            if (error) *error = shown + " can't be locked (" + std::strerror(code) + "): another copy of the game won't be noticed";
            return true;
        }
#endif
        if (std::chrono::steady_clock::now() >= until) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
}

size_t remove_stale_temporaries(const std::filesystem::path& folder) {
    size_t removed = 0;
    const std::filesystem::path::string_type prefix = std::filesystem::path(".qilin.tmp.write.").native();
    std::error_code ec;
    for (std::filesystem::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code entry_ec;
        if (!it->is_regular_file(entry_ec)) continue;
        if (!it->path().filename().native().starts_with(prefix)) continue;  // (any name: no conversion that can throw)
        if (std::filesystem::remove(it->path(), entry_ec)) ++removed;
    }
    return removed;
}

void unlock_folder() {
    const std::lock_guard lock(g_held_mutex);
#ifdef _WIN32
    for (const HANDLE h : g_held) CloseHandle(h);   // (each lock file goes with its handle: delete on close)
#else
    for (const int fd : g_held) close(fd);
#endif
    g_held.clear();
}

} // namespace qilin::platform
