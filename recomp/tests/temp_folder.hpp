// A place of a test's own in the system's temporary folder: the name with a
// number after it (before its extension). Two runs at the same time (two
// checkouts, or two configurations of one) once shared the plain name, and
// each deleted the other's files under it.
#pragma once
#include <filesystem>
#include <random>
#include <string>

namespace qilin::test {

inline std::filesystem::path temp_place(const std::filesystem::path& name) {
    std::random_device random;
    std::filesystem::path own = name.stem();
    own += "-" + std::to_string(random()) + std::to_string(random());
    own += name.extension();
    return std::filesystem::temp_directory_path() / own;
}

}  // namespace qilin::test
