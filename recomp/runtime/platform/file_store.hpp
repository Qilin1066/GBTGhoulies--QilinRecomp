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
// `text` kept beside `file`, in a file of its own named after it with `suffix`,
// then `suffix`.1 and on: none that is there is written over, and one that has
// the same bytes already is it. Its path; empty where it can't be kept.
std::filesystem::path keep_aside(const std::filesystem::path& file, const char* suffix, std::string_view text);
// Publish after the emitter, file sync and close all succeed.
bool atomic_create(const std::filesystem::path& destination, const std::function<bool(std::FILE*)>& emit);
// The data folder held by this process to its end, through the lock file
// `name` in it: false while another process holds it, once wait_ms have
// passed (time for a copy that is closing to finish). Two copies of the game
// on one folder would write each other's saves and settings over. A lock
// that can't be made at all (a read-only folder) doesn't stop the game:
// true, with *error saying why.
bool lock_folder(const std::filesystem::path& folder, const char* name, unsigned wait_ms, std::string* error = nullptr);
// Lets go of the folders lock_folder took (for tests: the game holds its lock to its end).
// On Windows the lock file is deleted when let go, or when the process ends however it ends.
void unlock_folder();
// The temporaries atomic_write and the others left in `folder` (not in its
// subfolders) by a run that crashed or lost power while writing: removed,
// their count returned. Only while holding the folder's lock (lock_folder),
// when no other process can be writing one.
size_t remove_stale_temporaries(const std::filesystem::path& folder);
}
