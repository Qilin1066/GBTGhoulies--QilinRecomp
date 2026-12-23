#include "game_words.hpp"

#include <cstring>
#include <vector>

namespace qilin::host::game_words {
namespace {

constexpr Change kChanges[] = {
#include "game_words.inc"
};

// A file of loctext: 32 bytes with the size of what follows at +0x14, names,
// then "LSBL" and seven words: 28, 4, 28, where the keys' table lies, where two
// more (or 0; all three from "LSBL" on), and the size of the texts with their
// list. Then how many texts there are, a key and an offset (in UTF-16 units,
// from the texts' start) for each and for an empty one after the last, whose
// key is 0xFFFF, and the texts themselves, each ended by a 0.
constexpr size_t kSize = 0x14, kBefore = 0x20, kEntry = 6;
constexpr size_t kTables = 0x10, kTexts = 0x1C, kCount = 0x20, kList = 0x24;  // from "LSBL" on

uint32_t word(const std::string& s, size_t at) {
    uint32_t v = 0;
    std::memcpy(&v, s.data() + at, 4);
    return v;
}
void set_word(std::string& s, size_t at, uint32_t v) { std::memcpy(s.data() + at, &v, 4); }

}  // namespace

uint64_t known_by(std::u16string_view text) {
    uint64_t h = 0xCBF29CE484222325;
    for (const char16_t c : text) h = (h ^ c) * 0x100000001B3;
    return h;
}

std::span<const Change> disc_changes() { return kChanges; }

size_t mend(std::string& file, std::span<const Change> changes) {
    const size_t at = file.find("LSBL");
    if (at == std::string::npos || at < kBefore || at + kList > file.size() || word(file, kSize) != file.size() - kBefore) return 0;
    const size_t count = word(file, at + kCount), list = at + kList;
    if (count >= 0xFFFF || list + (count + 1) * kEntry > file.size()) return 0;
    const size_t texts = list + (count + 1) * kEntry, end = at + word(file, at + kTables);
    if (end < texts || end > file.size() || (end - texts) % 2 || word(file, at + kTexts) != word(file, at + kTables) - 0x1C) return 0;

    std::u16string all((end - texts) / 2, u'\0');
    std::memcpy(all.data(), file.data() + texts, end - texts);
    std::u16string out;
    out.reserve(all.size() + 1024);
    std::vector<uint32_t> starts(count + 1);
    size_t mended = 0, from = 0;
    if (word(file, list + 2)) return 0;
    for (size_t k = 0; k < count; ++k) {
        const size_t to = word(file, list + (k + 1) * kEntry + 2);
        if (to <= from || to > all.size() || all[to - 1]) return 0;  // (one after the other, each ended)
        const std::u16string_view text(all.data() + from, to - from - 1);
        const uint64_t known = known_by(text);
        size_t taken = 0;
        bool changed = false;
        for (const Change& c : changes) {
            if (c.text != known || c.at < taken || size_t(c.at) + c.cut > text.size()) continue;
            out.append(text.substr(taken, c.at - taken)).append(c.put);
            taken = size_t(c.at) + c.cut;
            changed = true;
        }
        out.append(text.substr(taken)).push_back(u'\0');
        starts[k + 1] = uint32_t(out.size());
        mended += changed;
        from = to;
    }
    if (!mended) return 0;
    out.append(all, from);

    const uint32_t longer = uint32_t((out.size() - all.size()) * 2);  // (or shorter: it wraps, and so do the sums)
    for (size_t k = 0; k <= count; ++k) set_word(file, list + k * kEntry + 2, starts[k]);
    for (const size_t w : {kTables, kTables + 4, kTables + 8, kTexts})
        if (word(file, at + w)) set_word(file, at + w, word(file, at + w) + longer);
    set_word(file, kSize, word(file, kSize) + longer);
    file.replace(texts, end - texts, reinterpret_cast<const char*>(out.data()), out.size() * 2);
    return mended;
}

}  // namespace qilin::host::game_words
