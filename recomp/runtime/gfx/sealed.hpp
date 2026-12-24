// A seal before a file's bytes (a mark, their length and their hash), so that
// one half written or damaged on the disk is known for it and not given on: a
// driver can crash over a damaged pipeline cache, at every start. The file is
// only ever this computer's (its byte order). A file without one, an earlier
// version's, is given as it is.
#pragma once

#include <cstdint>
#include <cstring>
#include <optional>
#include <string>
#include <string_view>

namespace qilin::gfx {

inline constexpr std::string_view kSeal = "QILSEAL1";
inline constexpr size_t kSealBytes = 32;  // (the last eight are zeros: the bytes after it as aligned as the file's own)

// Eight bytes at a time (a cache can be 80 MB), each step undoable, so no one changed byte goes unseen.
inline uint64_t seal_hash(std::string_view bytes) {
    uint64_t h = 0x9E3779B97F4A7C15u ^ bytes.size();
    for (size_t at = 0; at < bytes.size(); at += 8) {
        uint64_t word = 0;
        std::memcpy(&word, bytes.data() + at, bytes.size() - at < 8 ? bytes.size() - at : 8);
        h = (h ^ word) * 0x9FB21C651E98DF25u;
        h ^= h >> 32;
    }
    return h;
}

inline std::string sealed(std::string_view bytes) {
    std::string file(kSealBytes, '\0');
    const uint64_t numbers[2] = {bytes.size(), seal_hash(bytes)};
    std::memcpy(file.data(), kSeal.data(), kSeal.size());
    std::memcpy(file.data() + kSeal.size(), numbers, sizeof numbers);
    file += bytes;
    return file;
}

// What a file holds; nothing where its bytes aren't those that were sealed.
inline std::optional<std::string_view> unsealed(std::string_view file) {
    if (!file.starts_with(kSeal)) return file;
    if (file.size() < kSealBytes) return std::nullopt;
    uint64_t numbers[2];
    std::memcpy(numbers, file.data() + kSeal.size(), sizeof numbers);
    const std::string_view bytes = file.substr(kSealBytes);
    if (numbers[0] != bytes.size() || numbers[1] != seal_hash(bytes)) return std::nullopt;
    return bytes;
}

}  // namespace qilin::gfx
