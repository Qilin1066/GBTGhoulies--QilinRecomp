// The game's messages as words to be read aloud, and what its sounds are of:
// the parts of comfort.cpp and dsound.cpp that need no game to be tested.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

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

// Who or what makes a sound, as the settings menu's English has it, by its
// bank's own name ("Gzombie", "Ggrimreaper"; at most 15 letters, the longer
// cut) and its cue's number there; "" where there's no word for it. `foe`: one
// to look out for. `marked`: worth an arrow; not the player's own sounds, nor
// the music, the rain, the wind and the house's eerie noises.
struct SoundOf {
    const char* name = "";
    bool foe = false;
    bool marked = true;
};
// The name in a sound bank's header, as XACT has the file in memory: "SDBK"
// at its start, the name at +0x28. "" where there's no bank. A bank stands
// wherever its bundle has it, seldom at a multiple of four.
inline std::string sound_bank_name(const uint8_t* mem, uint64_t size, uint32_t bank) {
    constexpr uint32_t kName = 0x28, kLongest = 16;
    if (bank < 0x10000 || uint64_t(bank) + kName + kLongest > size || std::string_view(reinterpret_cast<const char*>(mem + bank), 4) != "SDBK") return {};
    const char* name = reinterpret_cast<const char*>(mem + bank + kName);
    return {name, std::find(name, name + kLongest, '\0')};
}
// The cues' names are in the disc's own list (aid_xcuelist_ghoulies_default in
// common.bnl: a bank and a cue a line, in the order of their numbers).
inline SoundOf sound_of(std::string_view bank, uint32_t cue) {
    // Steps and falls are by the floor's bank, and whose they are is the cue.
    static constexpr std::string_view kSteps[] = {"Gboy", "Gchicken", "Gboy" /* anyone's, the player's mostly */, "Gboy" /* Amber's, played */, "Ghauntedchair",
        "Ghaunteddoor", "Ghauntedtv", "Ghunchback", "Gimp", "Gmummy", "Gpirate", "Gpirate", "Gskeleton", "Gvampirechicken", "Gzombie", "Gninjaimp",
        "Gjessieclyde", "Gjessieclyde", "Gmummycursed", "Gpirate", "Gpirate", "Gghoulygirl", "Gvampire"};
    static constexpr std::string_view kFalls[] = {"", "Ghauntedchair", "Ghaunteddoor", "Ghauntedtv", "Gskeleton", "Gspider", "Ghauntedcoat"};
    static constexpr std::string_view kFallsOnStone[] = {"Ghauntedchair", "Ghaunteddoor", "Ghauntedtv", "Gskeleton", "Gspider", "", "Ghauntedcoat"};
    if (bank.starts_with("Gfootstep")) {
        if (bank == "Gfootstepstone" && cue >= 16) cue = cue == 16 ? 0 : cue - 1;  // (16: the player's, loud)
        bank = cue < std::size(kSteps) ? kSteps[cue] : "Gboy";
    } else if (bank == "Gbodyimpactston") {
        bank = cue < std::size(kFallsOnStone) ? kFallsOnStone[cue] : "";
    } else if (bank.starts_with("Gbodyimpact") || bank.starts_with("Gfloorimpact")) {
        bank = cue < std::size(kFalls) ? kFalls[cue] : "";
    } else if (bank == "Gprops") {
        switch (cue) {
            case 2: case 3: case 4: case 5: case 6: case 7: case 8: case 9: case 13:  // creaks, slams, the handle
            case 19: case 20: case 57: case 58: case 91: case 92: case 114: case 125: case 130: return {"Door"};  // trap doors and gates too
            case 22: case 23: return {"Knocking"};
            case 84: case 107: return {"Explosion"};
            case 108: case 109: return {"Hand", true};  // out of the ground
            case 113: return {"Alarm"};
            case 25: case 30: case 35: case 36: case 51: case 52: case 60: case 67: case 75: case 77: case 123:
                return {"", false, false};  // a projector, cauldrons, insects, gusts, drips, a furnace, steam, mist, a fan: they go on all the while
            default: return {};
        }
    } else if (bank == "Gscares") {
        switch (cue) {
            case 0: return {"Telephone"};
            case 19: case 20: return {"Snoring"};
            default: return {"Scare", true};
        }
    } else if (bank == "Genvironment" || bank == "Grandomambience" || bank.starts_with("Gstreams") || bank == "Gsuperscarystuf" || bank == "Gpickupditties" ||
               (bank == "Gmisc" && cue == 59)) {  // (the music too, whose place is the player's or the book's; a torch burning)
        return {"", false, false};
    }
    if (bank == "Gboy") return {"", false, false};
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
        {"Gjessieclyde", {"Clyde and Jessie", true}}, {"Gprisonerstuff", {"Prisoner", false}}, {"Gtrophyheads", {"Trophy head", false}},
        {"Gvampire", {"Vampire", true}}, {"Gvampirechicken", {"Vampire chicken", true}},
        {"Gwarlock", {"Warlock", true}}, {"Gworm", {"Worm", true}}, {"Gzombie", {"Zombie", true}}};
    for (const auto& [name, who] : kBanks)
        if (name == bank) return who;
    return {};
}

// The sounds shown at the screen's edge (show_sounds). Many last a third of a
// second, less than a name takes to be seen and read: each stays a second and
// a half from its start and half a second past its end, fading, where it was
// in the room (the camera may turn meanwhile). Several of one name from one
// side are one mark, the loudest's; at most kMost are drawn, foes before the
// rest and the louder first.
struct SoundHeard {
    uint32_t source = 0;  // the same for as long as one thing sounds
    float azimuth = 0, strength = 0;  // degrees from straight ahead, positive to the right; 0-1
    SoundOf of;
};
class SoundsShown {
public:
    static constexpr float kInView = 40.0f;  // within so many degrees of straight ahead it's in view: no mark
    static constexpr float kFaint = 0.1f;    // a sound fainter than this isn't begun with
    static constexpr float kApart = 35.0f;   // of one name, nearer together than this: one mark
    static constexpr size_t kMost = 6;
    // `turned`: which way the camera looks, in degrees, growing to the right.
    // `keep`: false on a page of the book: nothing past its end.
    std::vector<SoundHeard> next(const std::vector<SoundHeard>& now, float turned, bool keep, uint64_t now_ms) {
        // (By the frame at 60 a second, 16 or 17 ms; a slower one takes as much as those it stands for, a quicker one its share.)
        const uint64_t apart = std::min<uint64_t>(now_ms - std::min(asked_, now_ms), 1000);
        const float frames = float(apart) / 16.7f;
        const float lasts = std::pow(0.97f, apart < 15 ? frames : std::max(1.0f, frames));
        asked_ = now_ms;
        for (Kept& k : kept_) k.heard = false;
        for (const SoundHeard& s : now) {
            if (!s.of.marked) continue;
            auto it = std::find_if(kept_.begin(), kept_.end(), [&](const Kept& k) { return !k.heard && k.s.source == s.source && std::string_view(k.s.of.name) == s.of.name; });
            if (it == kept_.end()) {
                if (!(s.strength >= kFaint)) continue;
                it = kept_.insert(kept_.end(), Kept{s, now_ms, now_ms, turned, true});
            }
            // (Between a voice's words, and as it dies away: no smaller at once.)
            const float before = it->s.strength;
            it->s = s, it->s.strength = std::max(s.strength, before * lasts), it->last = now_ms, it->turned = turned, it->heard = true;
        }
        std::erase_if(kept_, [&](const Kept& k) { return !k.heard && (!keep || now_ms >= until(k)); });
        std::vector<SoundHeard> shown;
        for (const Kept& k : kept_) {
            SoundHeard s = k.s;
            if (!k.heard) {
                if (std::fabs(s.azimuth) <= kInView) continue;  // seen while it was heard, or at the listener's own place: no news now
                s.azimuth = std::remainder(s.azimuth - (turned - k.turned), 360.0f);
                s.strength *= 1.0f - 0.7f * float(now_ms - k.last) / float(until(k) - k.last);
            }
            if (s.azimuth > kInView || s.azimuth < -kInView) shown.push_back(s);
        }
        std::stable_sort(shown.begin(), shown.end(), [](const SoundHeard& a, const SoundHeard& b) {
            const int x = (a.of.foe ? 2 : 0) + (*a.of.name ? 1 : 0), y = (b.of.foe ? 2 : 0) + (*b.of.name ? 1 : 0);
            return x != y ? x > y : a.strength > b.strength;
        });
        std::vector<SoundHeard> drawn;
        for (const SoundHeard& s : shown)
            if (drawn.size() < kMost && std::none_of(drawn.begin(), drawn.end(), [&](const SoundHeard& o) {
                    return std::string_view(o.of.name) == s.of.name && o.of.foe == s.of.foe && std::fabs(std::remainder(o.azimuth - s.azimuth, 360.0f)) < kApart;
                }))
                drawn.push_back(s);
        return drawn;
    }
    void clear() { kept_.clear(); }

private:
    struct Kept {
        SoundHeard s;
        uint64_t first, last;  // when it began, and was last heard
        float turned;          // the camera then
        bool heard;
    };
    static uint64_t until(const Kept& k) { return std::max(k.first + 1500, k.last + 500); }
    std::vector<Kept> kept_;
    uint64_t asked_ = 0;
};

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
