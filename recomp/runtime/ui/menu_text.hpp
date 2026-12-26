// The settings menu's words in the player's language: a table from the
// English in the source to German, French, Spanish and Italian
// (menu_phrases.inc, and what other projects' menus say too in
// menu_phrases_shared.inc). What isn't in it is shown in English, so a new setting
// works before it is translated. Header-only and without ImGui, so
// settings_tests can check the table: every phrase in every language, the
// same places to fill in, and only letters the menu's font has.
#pragma once

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace qilin::ui {

enum class Lang : uint8_t { English, German, French, Spanish, Italian };

// The menu's language for the settings' menu_language (0: the game's own) and
// language, both XC_LANGUAGE's numbers. The game's Japanese, Korean and
// Chinese are English here: the menu's font has only Latin letters.
constexpr Lang menu_lang(uint32_t menu_language, uint32_t game_language) {
    switch (menu_language ? menu_language : game_language) {
        case 3: return Lang::German;
        case 4: return Lang::French;
        case 5: return Lang::Spanish;
        case 6: return Lang::Italian;
        default: return Lang::English;
    }
}

struct Phrase {
    const char* english;
    const char* other[4];  // Lang's order: German, French, Spanish, Italian
};
inline constexpr Phrase kPhrases[] = {
#include "menu_phrases_shared.inc"
#include "menu_phrases.inc"
};
// The first of them are the ones other projects' menus say too: this one needn't say them all.
inline constexpr Phrase kSharedPhrases[] = {
#include "menu_phrases_shared.inc"
};

// What the menu says at its foot about the setting chosen: its label and the
// explanation, both in English (the explanation is one of kPhrases).
struct Help {
    const char* label;
    const char* text;
};
inline constexpr Help kHelp[] = {
#include "menu_help.inc"
};

// Which of the file's settings a label is ("display.gamma"; several separated
// by commas, a last * for any end): for telling what is changed, and putting
// it back.
struct SettingOf {
    const char* label;
    const char* names;
};
inline constexpr SettingOf kSettingOf[] = {
#include "menu_settings.inc"
};

// Other words a player may look for a setting by, which neither its label
// nor its explanation has: English, then Lang's order; "" for none.
struct Also {
    const char* label;
    const char* words[5];
};
inline constexpr Also kAlso[] = {
#include "menu_finds.inc"
};

// The keys' names as SDL gives them ("Space", "Left Shift"), which the
// menu's table of keys shows: apart from kPhrases, as they aren't in its source.
inline constexpr Phrase kKeyWords[] = {
#include "menu_keys.inc"
};
inline std::string key_words(Lang lang, std::string_view name) {
    if (lang == Lang::English) return std::string(name);
    for (const Phrase& p : kKeyWords)
        if (name == p.english) return p.other[size_t(lang) - 1];
    // "Keypad 8": the word, then the key.
    constexpr std::string_view kKeypad = "Keypad ";
    if (name.starts_with(kKeypad)) return key_words(lang, "Keypad") + " " + key_words(lang, name.substr(kKeypad.size()));
    return std::string(name);
}

inline const Phrase* find_phrase(std::string_view english) {
    static const auto table = [] {
        std::unordered_map<std::string_view, const Phrase*> t;
        for (const Phrase& p : kPhrases) t.emplace(p.english, &p);
        return t;
    }();
    const auto at = table.find(english);
    return at == table.end() ? nullptr : at->second;
}

// A phrase in a language other than English. The shared ones have plain spaces before French's : ; ! and ?,
// as not every menu's font has U+00A0; this one's does, and no line breaks at it.
inline const char* in_language(Lang lang, const Phrase& p) {
    const auto at = static_cast<size_t>(&p - kPhrases);
    if (lang != Lang::French || at >= std::size(kSharedPhrases)) return p.other[size_t(lang) - 1];
    static const auto french = [] {
        std::vector<std::string> all;
        for (const Phrase& each : kSharedPhrases) {
            std::string& words = all.emplace_back(each.other[size_t(Lang::French) - 1]);
            for (size_t i = 0; i + 1 < words.size(); ++i)
                if (words[i] == ' ' && std::string_view(":;!?").find(words[i + 1]) != std::string_view::npos) words.replace(i, 1, "\u00a0");
        }
        return all;
    }();
    return french[at].c_str();
}

inline const char* translated(Lang lang, const char* english) {
    if (lang == Lang::English || !english) return english;
    const Phrase* p = find_phrase(english);
    return p ? in_language(lang, *p) : english;
}

inline const char* help_for(std::string_view label) {
    static const auto table = [] {
        std::unordered_map<std::string_view, const char*> t;
        for (const Help& h : kHelp) t.emplace(h.label, h.text);
        return t;
    }();
    const auto at = table.find(label);
    return at == table.end() ? nullptr : at->second;
}

inline const char* setting_of(std::string_view label) {
    static const auto table = [] {
        std::unordered_map<std::string_view, const char*> t;
        for (const SettingOf& k : kSettingOf) t.emplace(k.label, k.names);
        return t;
    }();
    const auto at = table.find(label);
    return at == table.end() ? nullptr : at->second;
}

inline const char* also_called(Lang lang, std::string_view label) {
    for (const Also& a : kAlso)
        if (label == a.label) return a.words[size_t(lang)];
    return nullptr;
}

// `pattern` with {0}, {1} ... replaced: each language puts them where its sentence wants them.
inline std::string fill(std::string_view pattern, std::initializer_list<std::string_view> values) {
    std::string text;
    for (size_t i = 0; i < pattern.size(); ++i) {
        if (pattern[i] == '{' && i + 2 < pattern.size() && pattern[i + 2] == '}' && size_t(pattern[i + 1] - '0') < values.size()) {
            text += values.begin()[pattern[i + 1] - '0'];
            i += 2;
        } else {
            text += pattern[i];
        }
    }
    return text;
}

// `text` split by a phrase's {0}, {1} ...: what stands in their places, or
// nothing where it isn't that phrase. ({0} first, each as short as it can be, the last to the end.)
inline bool matches(std::string_view text, std::string_view pattern, std::vector<std::string_view>& values) {
    values.clear();
    const auto place = [&](size_t from) {
        size_t at = pattern.find('{', from);
        while (at != std::string_view::npos && !(at + 2 < pattern.size() && pattern[at + 2] == '}')) at = pattern.find('{', at + 1);
        return at;
    };
    size_t at = place(0);
    if (at == std::string_view::npos || !text.starts_with(pattern.substr(0, at))) return false;
    text.remove_prefix(at);
    while (at != std::string_view::npos) {
        const size_t next = place(at + 3);
        const std::string_view after = pattern.substr(at + 3, next == std::string_view::npos ? next : next - at - 3);
        const size_t end = next != std::string_view::npos ? text.find(after)
                           : text.ends_with(after)        ? text.size() - after.size()
                                                          : std::string_view::npos;
        if (end == std::string_view::npos || end == 0) return false;
        const size_t number = size_t(pattern[at + 1] - '0');
        if (number > 9) return false;
        if (values.size() <= number) values.resize(number + 1);
        values[number] = text.substr(0, end);
        text.remove_prefix(end + after.size());
        at = next;
    }
    return true;
}

// A message put together elsewhere, in English ("Screenshot: " and a path):
// in the menu's language by the phrase it was made from, or its sentences by
// theirs; what no phrase fits stays as it is.
inline std::string translated_message(Lang lang, std::string_view text) {
    if (lang == Lang::English) return std::string(text);
    const auto one = [&](std::string_view part) -> std::optional<std::string> {
        if (const Phrase* p = find_phrase(part)) return in_language(lang, *p);
        std::vector<std::string_view> values, best_values;
        const Phrase* best = nullptr;
        size_t most = 0;  // the phrase with the most words of its own that fit
        for (const Phrase& p : kPhrases) {
            const size_t own = std::string_view(p.english).size();
            if (own <= most || own < 8 || !matches(part, p.english, values)) continue;
            best = &p, most = own, best_values = values;
        }
        if (!best) return std::nullopt;
        std::string out;
        const std::string_view pattern = in_language(lang, *best);
        for (size_t i = 0; i < pattern.size(); ++i) {
            const size_t number = pattern[i] == '{' && i + 2 < pattern.size() && pattern[i + 2] == '}' ? size_t(pattern[i + 1] - '0') : 10;
            if (number < best_values.size()) out += best_values[number], i += 2;
            else out += pattern[i];
        }
        return out;
    };
    if (auto whole = one(text)) return *whole;
    for (size_t at = text.find(". "); at != std::string_view::npos; at = text.find(". ", at + 1))
        if (auto first = one(text.substr(0, at + 1))) return *first + " " + translated_message(lang, text.substr(at + 2));
    return std::string(text);
}

// Text as it is compared when looking for a setting: small letters without
// their accents, so "ecran" and "ECRAN" find a French label's word too.
inline std::string folded(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (size_t i = 0; i < text.size(); ++i) {
        const uint8_t c = uint8_t(text[i]);
        if (c == 0xC3 && i + 1 < text.size()) {  // U+00C0 to U+00FF
            static constexpr char kBase[] = "aaaaaaaceeeeiiiidnooooo/ouuuuypsaaaaaaaceeeeiiiidnooooo/ouuuuypy";
            static_assert(sizeof kBase == 65);
            out += kBase[uint8_t(text[++i]) & 0x3F];
        } else {
            out += c >= 'A' && c <= 'Z' ? char(c + 32) : char(c);
        }
    }
    return out;
}
// The words of `text`, folded.
inline std::vector<std::string> search_words(std::string_view text) {
    std::vector<std::string> words(1);
    for (const char c : folded(text)) {
        if (c != ' ') words.back() += c;
        else if (!words.back().empty()) words.emplace_back();
    }
    if (words.back().empty()) words.pop_back();
    return words;
}

// Texts to find words in: as they are, and without what may stand between
// letters, so "fullscreen", "antialiasing" and "v-sync" find Full screen,
// Anti-aliasing and Vsync.
struct Searched {
    std::string plain, close;
    static std::string closed(std::string_view text) {
        std::string out;
        for (const char c : text)
            if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '\n') out += c;
        return out;
    }
    explicit Searched(std::initializer_list<const char*> texts) {
        for (const char* text : texts)
            if (text) plain += folded(text) + "\n";
        close = closed(plain);
    }
    bool has_all(const std::vector<std::string>& words) const {
        for (const std::string& word : words) {
            if (plain.find(word) != std::string::npos) continue;
            const std::string bare = closed(word);
            if (bare.size() < 4 || close.find(bare) == std::string::npos) return false;
        }
        return true;
    }
};

inline bool found_in(std::string_view label, std::string_view folded_wanted) { return folded(label).find(folded_wanted) != std::string::npos; }

}  // namespace qilin::ui
