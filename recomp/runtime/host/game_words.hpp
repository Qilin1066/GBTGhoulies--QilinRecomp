// The game's own texts, where the disc has them plainly wrong: a sentence that
// says the opposite of the other languages' (the Spanish menu says a
// challenge's progress is lost where it is saved), a word missing or misspelt,
// a page of the menu called otherwise than the menu calls it. They are mended
// as the game reads the file (kernel_io.cpp's mended_words); the disc isn't
// changed. Each is known by a number made of its whole text (game_words.inc),
// so another disc's or a mod's text is left as it is. What is only a matter of
// style is too.
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace qilin::host::game_words {

struct Change {
    uint64_t text;          // known_by of the whole text
    uint16_t at, cut;       // where, and how many UTF-16 units go
    std::u16string_view put;  // what comes there
};

uint64_t known_by(std::u16string_view text);
std::span<const Change> disc_changes();  // (game_words.inc)

// A file of the disc's folder loctext with its known wrong texts mended; how
// many were. One that isn't laid out as those are is left alone.
size_t mend(std::string& file, std::span<const Change> changes = disc_changes());

}  // namespace qilin::host::game_words
