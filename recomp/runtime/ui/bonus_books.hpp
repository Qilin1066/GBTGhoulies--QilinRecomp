// The story's hundred bonus books, one in each scene: which are found, as the
// save has them, for the menu's list. No game memory here: host/books.cpp reads it.
#pragma once
#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <system_error>
#include <vector>

namespace qilin {

struct StoryChapter {
    std::string_view name;
    uint32_t scenes;
};
// In the game's order (its table at 0x2FE674): book n is that of the story's n-th scene, counted through from 0.
inline constexpr std::array<StoryChapter, 9> kStoryChapters{{{"1", 12}, {"2a", 17}, {"2b", 10}, {"2c", 13}, {"3a", 12}, {"3b", 7}, {"3c", 15}, {"4", 1}, {"5", 13}}};
inline constexpr uint32_t kBooks = 100;

// Of "2a" and "10".
inline std::optional<uint32_t> book_of(std::string_view chapter, std::string_view scene) {
    uint32_t number = 0, before = 0;
    const char* const end = scene.data() + scene.size();
    if (const auto [at, error] = std::from_chars(scene.data(), end, number); error != std::errc() || at != end) return {};
    for (const StoryChapter& c : kStoryChapters) {
        if (c.name == chapter) return number >= 1 && number <= c.scenes ? std::optional(before + number - 1) : std::nullopt;
        before += c.scenes;
    }
    return {};
}

// `bits`: the save's, book n the bit n % 8 of the byte n / 8.
inline bool book_found(std::span<const uint8_t> bits, uint32_t book) { return book / 8 < bits.size() && bits[book / 8] >> (book % 8) & 1; }

struct ChapterBooks {
    StoryChapter chapter;
    std::vector<uint32_t> missing;  // the scenes whose book isn't found, from 1
    uint32_t found() const { return chapter.scenes - uint32_t(missing.size()); }
};
inline std::vector<ChapterBooks> books_by_chapter(std::span<const uint8_t> bits) {
    std::vector<ChapterBooks> all;
    uint32_t book = 0;
    for (const StoryChapter& c : kStoryChapters) {
        ChapterBooks& now = all.emplace_back(ChapterBooks{c, {}});
        for (uint32_t scene = 1; scene <= c.scenes; ++scene, ++book)
            if (!book_found(bits, book)) now.missing.push_back(scene);
    }
    return all;
}

}  // namespace qilin
