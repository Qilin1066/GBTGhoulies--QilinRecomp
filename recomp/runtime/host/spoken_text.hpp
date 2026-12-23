// The game's messages as words to be read aloud, and what its sounds are of:
// the parts of comfort.cpp and dsound.cpp that need no game to be tested.
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <utility>

namespace qilin::host {

inline void put_letter(std::string& out, uint32_t letter) {
    if (letter < 0x80) out += char(letter);
    else if (letter < 0x800) out += char(0xC0 | letter >> 6), out += char(0x80 | (letter & 63));
    else out += char(0xE0 | letter >> 12), out += char(0x80 | (letter >> 6 & 63)), out += char(0x80 | (letter & 63));
}

// A page of a message without what isn't words: the {tags} that place it,
// show a face or play a sound. One that stands for a number is asked of
// `value` ("" where it isn't one); {linek} and its kind break the line; what
// is left of the rest is a space, two never together. Lines and spaces
// become single spaces.
inline std::string spoken_message(std::u16string_view text, const std::function<std::string(std::string_view)>& value) {
    std::string out;
    bool space = false;
    const auto put = [&](std::string_view words) {
        if (words.empty()) return;
        if (space && !out.empty()) out += ' ';
        space = false;
        out += words;
    };
    for (size_t i = 0; i < text.size(); ++i) {
        const char16_t c = text[i];
        if (c == u'{') {
            const size_t end = text.find(u'}', i);
            if (end == std::u16string_view::npos) break;  // (cut off: no tag, and no words after it)
            std::string name;
            for (size_t k = i + 1; k < end; ++k) name += text[k] < 0x80 ? char(text[k]) : '?';
            const std::string number = value ? value(name) : std::string();
            if (number.empty()) space = true;
            else put(number), space = number.back() == ':';  // ("Crivens:", who speaks)
            i = end;
        } else if (c <= u' ' || c == u'\u00A0') {
            space = true;
        } else if (c >= 0xD800 && c < 0xE000) {
            continue;  // (nothing of the game's)
        } else {
            std::string letter;
            put_letter(letter, c);
            put(letter);
        }
    }
    return out;
}

// Seconds as a clock's minutes and seconds, as the game shows them.
inline std::string spoken_time(uint32_t seconds) {
    const uint32_t s = seconds % 60;
    return std::to_string(seconds / 60) + (s < 10 ? ":0" : ":") + std::to_string(s);
}

// Who makes the sounds of a bank, by the bank's own name ("Gzombie",
// "Ggrimreaper"; at most 16 letters, the longer cut), as the settings menu's
// English has it; "" for those of the house, the music and the player.
// `foe`: one to look out for.
struct SoundOf {
    const char* name = "";
    bool foe = false;
};
inline SoundOf sound_of(std::string_view bank) {
    static constexpr std::pair<std::string_view, SoundOf> kBanks[] = {
        {"Gbaron", {"Baron", true}}, {"Gbat", {"Bat", true}}, {"Gchicken", {"Chicken", false}},
        {"Gcook", {"Cook", false}}, {"Gcrivens", {"Crivens", false}}, {"Gghoulygirl", {"Amber", true}},
        {"Ggirl", {"Amber", false}}, {"Ggrimreaper", {"Grim Reaper", true}}, {"Ggroundskeeper", {"Fiddlesworth", false}},
        {"Ghauntedchair", {"Haunted chair", true}}, {"Ghauntedcoat", {"Haunted coat", true}}, {"Ghaunteddoor", {"Haunted door", true}},
        {"Ghauntedpicture", {"Haunted picture", true}}, {"Ghauntedtv", {"Haunted TV", true}}, {"Ghousekeeper", {"Babs", false}},
        {"Ghunchback", {"Hunchback", true}}, {"Gimp", {"Imp", true}}, {"Gimpfire", {"Imp", true}}, {"Gimpflying", {"Imp", true}},
        {"Gkrackpot", {"Dr. Krackpot", false}}, {"Gmedusa", {"Medusa", true}}, {"Gmrribs", {"Mr. Ribs", false}},
        {"Gmummy", {"Mummy", true}}, {"Gmummycursed", {"Mummy", true}}, {"Gninjaimp", {"Ninja imp", true}},
        {"Gpirate", {"Pirate", true}}, {"Gskeleton", {"Skeleton", true}}, {"Gspider", {"Spider", true}},
        {"Gfootstepspider", {"Spider", true}}, {"Gvampire", {"Vampire", true}}, {"Gvampirechicken", {"Vampire chicken", true}},
        {"Gwarlock", {"Warlock", true}}, {"Gworm", {"Worm", true}}, {"Gzombie", {"Zombie", true}}};
    for (const auto& [name, who] : kBanks)
        if (name == bank) return who;
    return {};
}

// Rumble in a sound's place: of the foes heard now, the loudest that is out
// of view (more than 40 degrees from straight ahead) gives a short pulse, on
// its side's motor or, from behind, on both; no more than one a second, and
// one from another side than the last at once.
class SoundPulses {
public:
    struct Pulse {
        uint16_t left = 0, right = 0;  // the motors' speeds; both 0: none
    };
    // `loudest` 0-1 and `azimuth` in degrees, positive to the right, of that foe; 0: none.
    Pulse next(float loudest, float azimuth, uint64_t now_ms) {
        const float away = azimuth < 0 ? -azimuth : azimuth;
        if (!(loudest >= 0.25f) || !(away > 40.0f)) return {};
        const int side = away > 135.0f ? 3 : azimuth < 0 ? 1 : 2;
        if (now_ms < at_ + (side == side_ ? 1000 : 300)) return {};
        at_ = now_ms, side_ = side;
        const auto speed = uint16_t(20000.0f + 45000.0f * std::min(loudest, 1.0f));
        return {side == 2 ? uint16_t(0) : speed, side == 1 ? uint16_t(0) : speed};
    }

private:
    uint64_t at_ = 0;
    int side_ = 0;
};

}  // namespace qilin::host
