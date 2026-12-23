// The game's disc played from its image, with no extracted copy beside it:
// kernel_io.cpp asks here for whatever lies under the folder an image stands
// for (`root`: the image's own path, or the folder that holds default.xbe),
// and gets the host's file system's answers for every other path. A file in
// an image is one run of bytes, read through a stream like any other.
#pragma once

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <vector>

namespace qilin::host::disc_image {

// The image at `image`, shown as the folder `root` from now on. The image's
// parts beside it are found by their names (Xiso::open). False: *why says it.
bool mount(const std::filesystem::path& image, const std::filesystem::path& root, std::string* why);
// The same from an open file, which must stay open: on Android the document
// the player chose has a descriptor and no path the runtime may open.
bool mount_descriptor(int fd, const std::filesystem::path& root, std::string* why);
void unmount();

// Whether `path` is the folder an image stands for, or under it.
bool covers(const std::filesystem::path& path);
// Whether the image can be read now (its drive is there). One that went away
// and came back is opened anew.
bool readable();

// As std::filesystem's, for covered paths and all others.
std::filesystem::file_status status(const std::filesystem::path& path, std::error_code& ec);
bool exists(const std::filesystem::path& path, std::error_code& ec);
bool is_directory(const std::filesystem::path& path, std::error_code& ec);

// For covered paths only. `child`: the entry of that name in `folder`, in any
// case, else the name as given.
std::filesystem::path child(const std::filesystem::path& folder, const std::string& name);
uint64_t size(const std::filesystem::path& path);
std::vector<std::filesystem::path> list(const std::filesystem::path& folder);  // a folder's entries
std::vector<std::filesystem::path> files();                                    // every file of the disc
std::unique_ptr<std::fstream> open(const std::filesystem::path& path);          // null when it isn't a file there

}  // namespace qilin::host::disc_image
