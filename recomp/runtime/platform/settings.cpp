#include "../path.hpp"
#include "settings.hpp"
#include "file_store.hpp"
#include "file_worker.hpp"

#include <algorithm>
#include <atomic>
#include <bit>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <map>
#include <sstream>
#include <string_view>
#include <system_error>
#include <thread>
#include <tuple>
#include <utility>

namespace qilin::platform {
namespace {

struct ControlInfo {
    const char* name;
    const char* label;
    std::vector<std::string> keys;  // the defaults
};
const ControlInfo& info(Control c) {
    static const ControlInfo kInfo[kControlCount] = {
        {"a", "A", {"Space", "K"}},
        {"b", "B", {"L"}},
        {"x", "X", {"J"}},
        {"y", "Y", {"I"}},
        {"black", "Black", {"E"}},
        {"white", "White", {"Q"}},
        {"left_trigger", "Left trigger", {"Left Shift"}},
        {"right_trigger", "Right trigger", {"Right Shift", "O"}},
        {"start", "Start", {"Return"}},
        {"back", "Back", {"Backspace", "Tab"}},
        {"dpad_up", "D-pad up", {"Up"}},
        {"dpad_down", "D-pad down", {"Down"}},
        {"dpad_left", "D-pad left", {"Left"}},
        {"dpad_right", "D-pad right", {"Right"}},
        {"left_stick_up", "Left stick up", {"W"}},
        {"left_stick_down", "Left stick down", {"S"}},
        {"left_stick_left", "Left stick left", {"A"}},
        {"left_stick_right", "Left stick right", {"D"}},
        {"right_stick_up", "Right stick up", {"Keypad 8"}},
        {"right_stick_down", "Right stick down", {"Keypad 5"}},
        {"right_stick_left", "Right stick left", {"Keypad 4"}},
        {"right_stick_right", "Right stick right", {"Keypad 6"}},
        {"left_stick_click", "Left stick click", {"F"}},
        {"right_stick_click", "Right stick click", {"H"}},
    };
    return kInfo[c];
}

std::string trim(const std::string& s) {
    const size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
    return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
}

// Separators inside quoted settings are data. Backslashes escape the next
// character only inside quotes, so bare values keep their existing syntax.
size_t separator(std::string_view s, char delimiter) {
    bool quoted = false;
    for (size_t i = 0; i < s.size(); ++i) {
        if (quoted && s[i] == '\\' && i + 1 < s.size()) ++i;
        else if (s[i] == '"') quoted = !quoted;
        else if (!quoted && s[i] == delimiter) return i;
    }
    return std::string_view::npos;
}

// A folder as a player writes it, in quotes or not: "C:\Users\me" is that,
// though read_string would refuse its \U and make a tab of a \t.
bool read_string(const std::string& text, std::string& result);
bool read_path(const std::string& text, std::string& result) {
    if (!text.starts_with('"')) return read_string(text, result);
    // One alone anywhere: none is doubled, a network's first two neither
    // ("\\nas\my saves" became \nas\my saves, a folder of the disk's).
    bool plain = false;
    for (size_t i = 0; i < text.size() && !plain; ++i) {
        const size_t from = i;
        while (i < text.size() && text[i] == '\\') ++i;
        plain = (i - from) % 2 && i < text.size() && text[i] != '"';
    }
    std::string escaped;
    for (size_t i = 0; i < text.size(); ++i) {
        escaped += text[i];
        if (text[i] != '\\') continue;
        // (Before the last quote a single one is the folder's end, "C:\Saves\".)
        const bool pair = i + 1 < text.size() && ((text[i + 1] == '\\' && !plain) || (text[i + 1] == '"' && i + 2 < text.size()));
        escaped += pair ? text[++i] : '\\';
    }
    return read_string(escaped, result);
}
bool read_string(const std::string& text, std::string& result) {
    if (!text.starts_with('"')) {
        result = text;
        return true;
    }
    std::string decoded;
    for (size_t i = 1; i < text.size(); ++i) {
        char ch = text[i];
        if (ch == '"') {
            if (i + 1 != text.size()) return false;
            result = std::move(decoded);
            return true;
        }
        if (ch == '\\') {
            if (++i == text.size()) return false;
            ch = text[i];
            switch (ch) {
                case 'n': ch = '\n'; break;
                case 'r': ch = '\r'; break;
                case 't': ch = '\t'; break;
                case '"': case '\\': break;
                default: return false;
            }
        }
        decoded.push_back(ch);
    }
    return false;
}

std::string write_string(const std::string& text) {
    if (text.find_first_of("#,\"\r\n") == std::string::npos && trim(text) == text) return text;
    std::string encoded(1, '"');
    for (char ch : text) {
        switch (ch) {
            case '\n': encoded += "\\n"; break;
            case '\r': encoded += "\\r"; break;
            case '\t': encoded += "\\t"; break;
            case '"': case '\\': encoded.push_back('\\'); [[fallthrough]];
            default: encoded.push_back(ch); break;
        }
    }
    encoded.push_back('"');
    return encoded;
}

std::string lower(std::string s) {
    for (char& ch : s)
        if (ch >= 'A' && ch <= 'Z') ch = char(ch + ('a' - 'A'));
    return s;
}

bool same_key(std::string_view a, std::string_view b) {
    const auto lower = [](char ch) { return ch >= 'A' && ch <= 'Z' ? char(ch + ('a' - 'A')) : ch; };
    return std::ranges::equal(a, b, [&](char x, char y) { return lower(x) == lower(y); });
}

}  // namespace

// The file's text as UTF-8 with one '\n' a line: a file saved as UTF-16
// (Windows Notepad's "Unicode" and "Unicode big endian", told by their
// byte-order mark) converted, a UTF-8 byte-order mark dropped, and lines
// ended by "\r\n" or a lone '\r' (an old Mac editor's) taken as lines.
// Without this a UTF-16 file read as one warning a line and every setting
// at its default, and a '\r'-only one as a single line.
std::string normalized_text(const std::string& text) {
    std::string utf8;
    const bool le = text.starts_with("\xff\xfe"), be = text.starts_with("\xfe\xff");
    if (le || be) {
        const auto unit = [&](size_t at) {
            const uint32_t first = uint8_t(text[at]), second = uint8_t(text[at + 1]);
            return be ? (first << 8 | second) : (second << 8 | first);
        };
        utf8.reserve(text.size());
        for (size_t i = 2; i + 1 < text.size(); i += 2) {
            uint32_t cp = unit(i);
            if (cp >= 0xD800 && cp < 0xDC00 && i + 3 < text.size()) {
                const uint32_t low = unit(i + 2);
                if (low >= 0xDC00 && low < 0xE000) cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00), i += 2;
            }
            if (cp >= 0xD800 && cp < 0xE000) cp = 0xFFFD;  // an unpaired surrogate
            if (cp < 0x80) {
                utf8.push_back(char(cp));
            } else if (cp < 0x800) {
                utf8.push_back(char(0xC0 | cp >> 6)), utf8.push_back(char(0x80 | (cp & 0x3F)));
            } else if (cp < 0x10000) {
                utf8.push_back(char(0xE0 | cp >> 12)), utf8.push_back(char(0x80 | (cp >> 6 & 0x3F)));
                utf8.push_back(char(0x80 | (cp & 0x3F)));
            } else {
                utf8.push_back(char(0xF0 | cp >> 18)), utf8.push_back(char(0x80 | (cp >> 12 & 0x3F)));
                utf8.push_back(char(0x80 | (cp >> 6 & 0x3F))), utf8.push_back(char(0x80 | (cp & 0x3F)));
            }
        }
    } else {
        utf8 = text.starts_with("\xef\xbb\xbf") ? text.substr(3) : text;
    }
    if (utf8.find('\r') == std::string::npos) return utf8;
    std::string lines;
    lines.reserve(utf8.size());
    for (size_t i = 0; i < utf8.size(); ++i) {
        if (utf8[i] != '\r') lines.push_back(utf8[i]);
        else if (i + 1 == utf8.size() || utf8[i + 1] != '\n') lines.push_back('\n');
    }
    return lines;
}

namespace {

bool read_bool(const std::string& v, bool* out) {
    if (v == "on" || v == "true" || v == "yes" || v == "1") return *out = true, true;
    if (v == "off" || v == "false" || v == "no" || v == "0") return *out = false, true;
    return false;
}
bool read_uint(std::string_view v, uint32_t lo, uint32_t hi, uint32_t* out) {
    if (v.starts_with('+')) v.remove_prefix(1);
    if (v.empty()) return false;
    uint32_t n = 0;
    const auto end = v.data() + v.size();
    const auto result = std::from_chars(v.data(), end, n);
    if (result.ec != std::errc{} || result.ptr != end || n < lo || n > hi) return false;
    *out = n;
    return true;
}
// A multiple the setting takes only as 1, 2, 4... up to `hi`; one refused leaves it as it was.
bool read_multiple(std::string_view v, uint32_t hi, uint32_t* out) {
    uint32_t n = 0;
    if (!read_uint(v, 1, hi, &n) || (n & (n - 1))) return false;
    *out = n;
    return true;
}
const char* on(bool b) { return b ? "on" : "off"; }
// A list of keys as the file has them: separated by commas, quoted where
// needed; the program's own and repeats left out. False with a quote left open.
bool read_keys(const std::string& v, std::vector<std::string>& result) {
    std::vector<std::string> keys;
    for (size_t start = 0; start < v.size();) {
        const size_t size = separator(std::string_view(v).substr(start), ',');
        std::string k;
        if (!read_string(trim(v.substr(start, size)), k)) return false;
        if (!k.empty() && !key_reserved(k) &&
            std::ranges::none_of(keys, [&](const std::string& existing) { return same_key(k, existing); }))
            keys.push_back(std::move(k));
        if (size == std::string::npos) break;
        start += size + 1;
    }
    result = std::move(keys);
    return true;
}
std::string write_keys(const std::vector<std::string>& keys) {
    std::string text;
    for (const std::string& k : keys) text += (text.empty() ? "" : ", ") + write_string(k);
    return text;
}
// The mods that are on, as keys are written: each once.
bool read_names(const std::string& v, std::vector<std::string>& result) {
    std::vector<std::string> names;
    for (size_t start = 0; start < v.size();) {
        const size_t size = separator(std::string_view(v).substr(start), ',');
        std::string name;
        if (!read_string(trim(v.substr(start, size)), name)) return false;
        if (!name.empty() && std::ranges::find(names, name) == names.end()) names.push_back(std::move(name));
        if (size == std::string::npos) break;
        start += size + 1;
    }
    result = std::move(names);
    return true;
}
// The controls set to be held as `how` ([controls] toggled and repeated).
std::string held_controls(const Settings& s, Hold how) {
    std::string text;
    for (uint32_t c = 0; c < kControlCount; ++c)
        if (s.hold[c] == how) text += (text.empty() ? "" : ", ") + std::string(control_name(Control(c)));
    return text;
}
bool read_held(const std::string& v, Hold how, Settings& s) {
    std::vector<uint32_t> named;
    std::istringstream list(v);
    for (std::string one; std::getline(list, one, ',');) {
        one = trim(one);
        uint32_t c = 0;
        while (c < kControlCount && one != control_name(Control(c))) ++c;
        if (one.empty()) continue;
        if (c == kControlCount || !can_hold(Control(c))) return false;
        named.push_back(c);
    }
    for (Hold& h : s.hold)
        if (h == how) h = Hold::Normal;
    for (const uint32_t c : named) s.hold[c] = how;
    return true;
}
// [display] menu_language's words, by XC_LANGUAGE (0: the game's own).
constexpr std::pair<uint32_t, const char*> kMenuLanguages[] = {{0, "auto"}, {1, "english"}, {3, "german"}, {4, "french"}, {5, "spanish"}, {6, "italian"}};
// The controller's kind in "controller 054c:0ce6", a section of its own; empty for any other.
std::string_view pad_section(std::string_view s) {
    constexpr std::string_view kBefore = "controller ";
    return s.starts_with(kBefore) && is_pad_kind(s.substr(kBefore.size())) ? s.substr(kBefore.size()) : std::string_view{};
}
// A controller's input by the file's name for it (kControlCount: "none"); false for another word.
bool read_input(const std::string& name, Control* out) {
    for (uint32_t c = 0; c < kPadInputCount; ++c)
        if (name == pad_input_name(Control(c))) return *out = Control(c), true;
    return false;
}
bool known_section(std::string_view s) {
    return !pad_section(s).empty() || s == "display" || s == "controls" || s == "controller" || s == "comfort" || s == "sound" || s == "console" || s == "saves" || s == "mods";
}
// "auto" (0:0), or W:H with both 1-10000.
bool read_aspect(const std::string& v, uint32_t* w, uint32_t* h) {
    if (v == "auto") return *w = 0, *h = 0, true;
    const size_t colon = v.find(':');
    uint32_t a = 0, b = 0;
    if (colon == std::string::npos || !read_uint(trim(v.substr(0, colon)), 1, 10000, &a) ||
        !read_uint(trim(v.substr(colon + 1)), 1, 10000, &b))
        return false;
    // 4:3 to 4:1, as the file's comment says: a narrower or wider shape was
    // read without a word, then drawn at 4:3 or 4:1 while the menu showed it.
    if (uint64_t(a) * 3 < uint64_t(b) * 4 || uint64_t(a) > uint64_t(b) * 4) return false;
    return *w = a, *h = b, true;
}

}  // namespace

const char* control_name(Control c) { return info(c).name; }
const char* control_label(Control c) { return info(c).label; }
bool key_reserved(const std::string& name) {
    // F3 too: it switches the frame times on and off (menu.cpp) whatever
    // else the key does, so a control on it would switch them with every press.
    return same_key(name, "Escape") || same_key(name, "F1") || same_key(name, "F3") || same_key(name, "F9") ||
           same_key(name, "F11");
}

// The buttons only some controllers have, by ExtraInput.
static constexpr std::pair<const char*, const char*> kExtraInputs[] = {
    {"paddle1", "Paddle 1"}, {"paddle2", "Paddle 2"}, {"paddle3", "Paddle 3"},
    {"paddle4", "Paddle 4"}, {"touchpad", "Touchpad"}, {"misc", "Share button"},
    {"misc2", "Extra button 2"}, {"misc3", "Extra button 3"}, {"misc4", "Extra button 4"}, {"misc5", "Extra button 5"}, {"misc6", "Extra button 6"}};
static_assert(std::size(kExtraInputs) == kPadInputCount - kExtraPaddle1);

const char* pad_input_label(Control input) {
    if (input == kCtlBlack) return "Right shoulder";
    if (input == kCtlWhite) return "Left shoulder";
    if (input < kControlCount) return control_label(input);
    return input > kControlCount && uint32_t(input) < kPadInputCount ? kExtraInputs[uint32_t(input) - kExtraPaddle1].second : "None";
}
const char* pad_input_name(Control input) {
    if (input < kControlCount) return control_name(input);
    return input > kControlCount && uint32_t(input) < kPadInputCount ? kExtraInputs[uint32_t(input) - kExtraPaddle1].first : "none";
}

static constexpr const char* kMouseButtons[] = {"Mouse Left", "Mouse Middle", "Mouse Right", "Mouse Back", "Mouse Forward"};  // SDL's 1 to 5
static constexpr const char* kWheelNames[] = {"Mouse Wheel Up", "Mouse Wheel Down"};
const char* mouse_button_name(uint32_t button) {
    if (button == kWheelUp || button == kWheelDown) return kWheelNames[button - kWheelUp];
    return button >= 1 && button <= std::size(kMouseButtons) ? kMouseButtons[button - 1] : nullptr;
}
uint32_t mouse_button_from_name(const std::string& name) {
    if (same_key(name, kWheelNames[0])) return kWheelUp;
    if (same_key(name, kWheelNames[1])) return kWheelDown;
    for (uint32_t k = 0; k < std::size(kMouseButtons); ++k)
        if (same_key(name, kMouseButtons[k])) return k + 1;
    return 0;
}

void default_keys(Settings& s) {
    for (uint32_t c = 0; c < kControlCount; ++c) s.keys[c] = info(Control(c)).keys;
}
void default_pad(Settings& s) { s.pad = default_pad_map(), s.own_pads.clear(); }

bool is_pad_kind(std::string_view kind) {
    const auto hex = [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); };
    return kind.size() == 9 && kind[4] == ':' && std::ranges::all_of(kind.substr(0, 4), hex) && std::ranges::all_of(kind.substr(5), hex);
}

float aspect_ratio(const Settings& s, float screen) {
    if (!s.aspect_w || !s.aspect_h) return screen;
    const float asked = float(s.aspect_w) / float(s.aspect_h);
    // The shapes are names for screens that differ a little: "21:9" is 64:27 at 2560x1080, but 3440x1440 is
    // 43:18 and 3840x1600 is 12:5, and 1366x768 isn't quite 16:9. On such a screen its own shape is meant, or
    // a thin black strip stood at each side. 4:3 stays the console's.
    const bool console = s.aspect_w * 3 == s.aspect_h * 4;
    return !console && screen > 0 && std::fabs(screen / asked - 1) < 0.02f ? screen : asked;
}

uint32_t lines_shown(const Settings& s, float aspect, uint32_t width, uint32_t height) {
    if (s.scaling == Settings::Scaling::Stretch || !std::isfinite(aspect) || aspect <= 0) return height;
    const uint32_t lines = std::min(height, uint32_t(std::lround(double(width) / double(aspect))));
    // Whole multiples: 1200 lines show it 960 high, and drawn for 1200 (three
    // times the game's) each of its pixels was one and a half of the frame's.
    return s.scaling == Settings::Scaling::Integer && lines >= 480 ? lines - lines % 480 : lines;
}

void resolution_scale(const Settings& s, float aspect, uint32_t shown_lines, uint32_t* x, uint32_t* y) {
    const uint32_t down = s.resolution ? std::clamp(s.resolution, 1u, 4u)
                                       : uint32_t(std::clamp<uint64_t>((uint64_t(shown_lines) + 240) / 480, 1, 4));
    // Across: as many as the picture is wider than 4:3, so its pixels stay
    // about square on screen (the game's 640 columns are stretched to it).
    *y = down;
    if (!std::isfinite(aspect) || aspect <= 0) aspect = 4.0f / 3.0f;
    const float across = std::clamp(float(down) * aspect * 0.75f, 1.0f, 8.0f);
    *x = uint32_t(std::lround(across));
}

// fsr3_mode's word for each (native for off: what antialiasing = fsr3 starts with).
static const char* fsr3_mode_name(Settings::Fsr3 f) {
    switch (f) {
        case Settings::Fsr3::Quality: return "quality";
        case Settings::Fsr3::Balanced: return "balanced";
        case Settings::Fsr3::Performance: return "performance";
        default: return "native";
    }
}

Settings default_settings() {
    Settings s;
    default_keys(s);
    return s;
}

// Every shadow_* setting, in one place for what copies or compares them all.
static auto shadow_settings(auto& s) {
    return std::tie(s.shadow_resolution, s.shadow_softness, s.shadow_strength, s.shadow_distance, s.shadow_fade, s.shadow_limit,
                    s.shadow_waver);
}

void console_shadows(Settings& s) {
    s.shadow_resolution = 1;  // its 256x256, whatever the render resolution
    s.shadow_softness = 0;
    s.shadow_strength = 100;
    s.shadow_distance = 1;
    s.shadow_fade = false;
    s.shadow_limit = 5;
    s.shadow_waver = true;  // the candles' waver is the game's own
}

void default_shadows(Settings& s) {
    const Settings defaults;
    shadow_settings(s) = shadow_settings(defaults);
}

bool shadows_are_console(const Settings& s) {
    Settings console;
    console_shadows(console);
    return shadow_settings(s) == shadow_settings(std::as_const(console));
}

// The picture as the console drew it. (Not colour_aid: a player who needs it needs it here too.)
static void console_picture(Settings& s) {
    s.smooth = false;
    s.fsr = false;
    s.smaa = false;
    s.fsr3 = Settings::Fsr3::Off;
    s.fsr3_fg = false;
    s.look = Settings::Look::Plain;
    s.brightness = s.contrast = s.gamma = s.saturation = 100;
    s.ambient_occlusion = s.glow = s.beside = 0;
    s.smooth_hud = false;
    s.sharp_textures = 0;
    s.frame_rate = Settings::FrameRate::Original;
    s.anisotropy = 1;
    s.draw_distance = 1;
    s.view_width = 100;
    console_shadows(s);
    s.texture_packs = false;
    s.aspect_w = 4;
    s.aspect_h = 3;
    s.resolution = 1;
    s.hud_placement = Settings::HudPlacement::Original;
}

void set_original_display(Settings& s, bool original) {
    if (original == bool(s.enhanced_display)) return;
    if (original) {
        s.enhanced_display = std::make_shared<Settings>(s);
        console_picture(s);
        return;
    }
    const auto enhanced = std::move(s.enhanced_display);
    s.smooth = enhanced->smooth;
    s.fsr = enhanced->fsr;
    s.smaa = enhanced->smaa;
    s.fsr3 = enhanced->fsr3;
    s.fsr3_fg = enhanced->fsr3_fg;
    s.look = enhanced->look;
    s.brightness = enhanced->brightness;
    s.contrast = enhanced->contrast;
    s.gamma = enhanced->gamma;
    s.saturation = enhanced->saturation;
    s.ambient_occlusion = enhanced->ambient_occlusion;
    s.glow = enhanced->glow;
    s.beside = enhanced->beside;
    s.smooth_hud = enhanced->smooth_hud;
    s.sharp_textures = enhanced->sharp_textures;
    s.frame_rate = enhanced->frame_rate;
    s.anisotropy = enhanced->anisotropy;
    s.draw_distance = enhanced->draw_distance;
    s.view_width = enhanced->view_width;
    shadow_settings(s) = shadow_settings(*enhanced);
    s.texture_packs = enhanced->texture_packs;
    s.aspect_w = enhanced->aspect_w;
    s.aspect_h = enhanced->aspect_h;
    s.resolution = enhanced->resolution;
    s.hud_placement = enhanced->hud_placement;
}

constexpr const char* kColourAids[] = {"off", "protanopia", "deuteranopia", "tritanopia"};  // Settings::ColourAid's

// What belongs to this run rather than to a set of settings, kept when one takes another's place.
static void keep_run(Settings& to, const Settings& from) {
    to.fullscreen = from.fullscreen;
    to.language_mask = from.language_mask;
    if (!to.supports_language(to.language)) to.language = from.language;
    to.unread = from.unread;
    to.lines_refused = from.lines_refused;
    to.before_mouse = from.before_mouse;
}

// settings_text; without `for_older`, each value in its own line alone, whatever an older version makes of it.
static std::string text_of(const Settings& s, bool for_older);

// `text`, changed from text_of(s, false), in place of `s`.
static void read_again(Settings& s, const std::string& text) {
    std::vector<std::string> ignored;
    Settings fresh = parse_settings(text, ignored);
    fresh.unknown = s.unknown;  // (a newer version's lines aren't this one's to reset)
    keep_run(fresh, s);
    if (s.enhanced_display) set_original_display(fresh, true);
    s = std::move(fresh);
}

// `s` with what `sections` hold back at the defaults, but for `keep`: read
// again from its own text without their lines, so a setting added to the
// file is reset with its section and none has to be named here.
static void reset_sections(Settings& s, std::initializer_list<std::string_view> sections, const std::vector<std::string_view>& keep) {
    std::istringstream in(text_of(s, false));
    std::string rest, section;
    for (std::string line; std::getline(in, line);) {
        if (line.starts_with('[')) section = line.substr(1, line.find(']') - 1);
        else if (std::ranges::find(sections, std::string_view(section)) != sections.end() &&
                 std::ranges::find(keep, std::string_view(line).substr(0, line.find(" ="))) == keep.end())
            continue;
        rest += line + "\n";
    }
    read_again(s, rest);
}

// `each("section.name", value)` for every setting in settings_text's text; the text again with the values it returns.
template <class Each>
static std::string each_line(const std::string& text, Each each) {
    std::istringstream in(text);
    std::string out, section;
    for (std::string line; std::getline(in, line);) {
        const size_t eq = line.find(" =");
        if (line.starts_with('[')) section = line.substr(1, line.find(']') - 1);
        else if (!line.starts_with('#') && eq != std::string::npos)
            line = line.substr(0, eq) + " = " + each(section + "." + line.substr(0, eq), line.size() > eq + 3 ? line.substr(eq + 3) : std::string());
        out += line + "\n";
    }
    return out;
}
SettingLines setting_lines(const Settings& s) {
    SettingLines lines;
    each_line(text_of(s, false), [&](const std::string& name, const std::string& value) { return lines[name] = value; });
    return lines;
}
const SettingLines& default_lines() {
    static const SettingLines lines = setting_lines(default_settings());
    return lines;
}
// (Their values replaced, not their lines left out: without its own line the voices' volume is the effects'.)
void reset_settings(Settings& s, const std::vector<std::string>& names) {
    const SettingLines& defaults = default_lines();
    read_again(s, each_line(text_of(s, false), [&](const std::string& name, const std::string& value) {
        const auto it = std::ranges::find(names, name) != names.end() ? defaults.find(name) : defaults.end();
        return it != defaults.end() ? it->second : value;
    }));
}
void default_display(Settings& s) {
    reset_sections(s, {"display"}, {"menu_text_size", "menu_language", "menu_contrast"});
}
static bool any_stick_turns_camera(const Settings& s) {
    return stick_turns_camera(s.pad) || std::ranges::any_of(s.own_pads, [](const auto& own) { return stick_turns_camera(own.second); });
}
// The fighting button that turn_with_stick chose goes with the last layout that needs it: on a trigger
// that turns the camera again it did both at once.
static void settle_fight_button(Settings& s, bool turned) {
    if (turned && !any_stick_turns_camera(s) && s.fight_button == kCtlRightTrigger) s.fight_button = kControlCount;
}
void turn_with_stick(Settings& s, PadMap& pad) {
    const bool turned = any_stick_turns_camera(s);
    Control button = s.fight_button;
    turn_with_stick(pad, button);
    if (stick_turns_camera(pad)) s.fight_button = button;
    settle_fight_button(s, turned);
}
void forget_own_pad(Settings& s, const std::string& kind) {
    const bool turned = any_stick_turns_camera(s);
    s.own_pads.erase(kind);
    settle_fight_button(s, turned);
}
void default_keys_and_buttons(Settings& s, const std::filesystem::path& folder) {
    const bool turned = any_stick_turns_camera(s);
    if (plays_with_mouse(s)) play_with_mouse(s, folder);
    const bool stick = s.mouse_stick;
    apply_key_layout(s, KeyLayout::Default);
    s.mouse_stick = stick;
    default_pad(s);
    settle_fight_button(s, turned);
}
// (The fighting button is on the Comfort page, and stays as it was chosen there; but what this page's own
// buttons for turning the camera with the mouse or the right stick made of it goes with them.)
void default_controls(Settings& s) {
    std::vector<std::string_view> keep;
    if (!any_stick_turns_camera(s) || s.fight_button != kCtlRightTrigger) keep.push_back("fight_button");
    if (!plays_with_mouse(s)) keep.push_back("fight_ahead");
    reset_sections(s, {"controls", "controller"}, keep);
    s.own_pads.clear();
}
void default_sound(Settings& s) { reset_sections(s, {"sound"}, {}); }
// The settings of [comfort] that are on the Extras page.
static constexpr std::string_view kExtras[] = {"play_as_amber", "other_ghouls", "mansion", "show_book", "goals", "scene_clock", "run_clock", "medal_in_reach"};
void default_extras(Settings& s) {
    std::vector<std::string> names;
    for (const std::string_view name : kExtras) names.push_back("comfort." + std::string(name));
    reset_settings(s, names);
}
// (Reading aloud stays: without it the player may not find the way back.)
// (The fighting button is on that page, though the file has it among the controls. Where the mouse or the
// right stick turns the camera, the Controls page's buttons for that gave the fighting its place: it stays
// theirs, or a click hit the nearest ghoul, and with a controller nothing hit at all.)
void default_comfort(Settings& s) {
    std::vector<std::string_view> keep = {"read_menu", "reading_speed"};
    keep.insert(keep.end(), std::begin(kExtras), std::end(kExtras));
    reset_sections(s, {"comfort"}, keep);
    s.fight_button = any_stick_turns_camera(s) ? Control(kCtlRightTrigger) : kControlCount, s.fight_ahead = plays_with_mouse(s);
}

void apply_ease(Settings& s, Ease e) {
    const auto at_least = [](uint32_t& v, uint32_t least) { v = std::max(v, least); };
    const auto at_most = [](uint32_t& v, uint32_t most) { v = std::min(v, most); };
    // While Original is ticked, to the player's own picture under it: the
    // gamma and the HUD's place set on the console's were gone as it was unticked.
    const bool original = bool(s.enhanced_display);
    set_original_display(s, false);
    switch (e) {
        case Ease::See:
            at_least(s.menu_text_size, 150);
            s.menu_contrast = true;
            at_least(s.gamma, 130);
            at_least(s.hud_size, 150);
            if (s.hud_placement != Settings::HudPlacement::Custom) s.hud_placement = Settings::HudPlacement::Custom, s.hud_inset_x = s.hud_inset_y = 3;
            s.show_health = s.show_hud = true;
            at_least(s.message_time, 200);
            break;
        case Ease::Hear:
            s.show_sounds = s.name_sounds = s.rumble_sounds = true;
            at_least(s.message_time, 200);
            break;
        case Ease::Press:
            s.hold_to_shake = true;
            s.button_penalty = false;
            at_least(s.button_time, 300);
            at_least(s.reaper_time, 200);
            at_least(s.message_time, 200);
            at_least(s.ignore_repeats, 150);
            at_most(s.game_speed, 80);
            break;
        case Ease::Calm:
            s.camera_shake = 0;
            at_most(s.camera_turn_speed, 60);
            s.steady_lights = true;
            s.scare_flash = false;
            break;
    }
    set_original_display(s, original);
}

void apply_setup(Settings& s, Setup setup) {
    set_original_display(s, false);
    if (setup == Setup::Console) {
        console_picture(s);
        s.scaling = Settings::Scaling::Fit;
        return;
    }
    if (!s.battery_limit) s.battery_limit = 40;
    s.menu_text_size = std::max(s.menu_text_size, 150u);
    if (s.hud_placement != Settings::HudPlacement::Custom) s.hud_placement = Settings::HudPlacement::Custom, s.hud_inset_x = s.hud_inset_y = 2;
    s.hud_size = std::max(s.hud_size, 125u);
    s.pause_unfocused = true;
}

// What a preset sets, in one place for setting and comparing.
static auto preset_settings(auto& s) {
    return std::tie(s.resolution, s.fsr, s.smaa, s.fsr3, s.fsr3_fg, s.anisotropy, s.draw_distance, s.shadow_resolution, s.shadow_softness,
                    s.shadow_distance, s.shadow_fade, s.shadow_limit);
}
void apply_preset(Settings& s, Preset p) {
    if (p == Preset::None) return;
    const Settings defaults;
    preset_settings(s) = preset_settings(defaults);
    if (p == Preset::Fast) {
        s.resolution = 1;
        s.fsr = true;  // (cheap, and what makes 480 lines bearable on a large screen)
        s.shadow_resolution = 1;
        s.shadow_limit = 5;
    } else if (p == Preset::Fine) {
        s.smaa = true;
        s.anisotropy = 16;
        s.draw_distance = 2;
        s.shadow_softness = 30;
        s.shadow_distance = 2;
    }
}
Preset preset_of(const Settings& s) {
    for (const Preset p : {Preset::Fast, Preset::Default, Preset::Fine}) {
        Settings is;
        apply_preset(is, p);
        if (preset_settings(s) == preset_settings(std::as_const(is))) return p;
    }
    return Preset::None;
}

bool plays_with_mouse(const Settings& s) {
    return s.mouse_camera && std::ranges::any_of(s.fight_keys, [](const std::string& k) { return same_key(k, "Mouse Left"); });
}
// (As it was, in the folder too: a player's own keys were gone for good once the game had been started again.)
static std::filesystem::path before_mouse_file(const std::filesystem::path& folder) { return folder / "ghoulies-before-mouse.ini"; }
void play_with_mouse(Settings& s, const std::filesystem::path& folder) {
    if (plays_with_mouse(s)) {
        const auto before = std::exchange(s.before_mouse, nullptr);
        Settings kept = default_settings();
        if (std::string text; !before && !folder.empty() && read_file(before_mouse_file(folder), text)) {
            std::vector<std::string> warnings;
            if (Settings read = parse_settings(text, warnings); !plays_with_mouse(read)) kept = std::move(read);
        }
        const Settings& was = before ? *before : kept;
        std::ranges::copy(was.keys, s.keys);
        s.walk_keys = was.walk_keys, s.fight_keys = was.fight_keys, s.fight_ahead = was.fight_ahead;
        s.mouse_stick = was.mouse_stick, s.mouse_camera = was.mouse_camera, s.mouse_menus = was.mouse_menus, s.own_buttons = was.own_buttons;
        // (The file stays: "Undo this visit's changes" may bring the mouse back, and the keys are wanted again.)
        return;
    }
    const Settings now = s;
    default_keys(s);
    s.keys[kCtlA] = {"Space", "E", "Mouse Right"};
    s.keys[kCtlB] = {"F"};
    s.keys[kCtlX] = {"R"};
    s.keys[kCtlY] = {"Q"};
    s.keys[kCtlBlack] = {"X"};
    s.keys[kCtlWhite] = {"Z"};
    s.keys[kCtlLeftThumb] = {"G"};
    s.walk_keys = {"Left Ctrl"};
    s.fight_keys = {"Mouse Left"};
    s.mouse_stick = false;
    s.fight_ahead = s.mouse_camera = s.mouse_menus = s.own_buttons = true;
    // (Its keys already: only the camera or the fight key was changed since, and what is kept is still the player's own.)
    if (std::ranges::equal(now.keys, s.keys)) return;
    // (Nor are they the player's own with a key or two of them set otherwise, while older ones are kept.)
    constexpr Control kIts[] = {kCtlA, kCtlB, kCtlX, kCtlY, kCtlBlack, kCtlWhite, kCtlLeftThumb};
    const auto same = std::ranges::count_if(kIts, [&](Control c) { return now.keys[c] == s.keys[c]; });
    std::error_code none;
    if (same * 2 > std::ssize(kIts) && (now.before_mouse || (!folder.empty() && std::filesystem::exists(before_mouse_file(folder), none)))) return;
    if (!folder.empty()) atomic_write(before_mouse_file(folder), settings_text(now));
    s.before_mouse = std::make_shared<const Settings>(now);
}

void apply_key_layout(Settings& s, KeyLayout layout) {
    if (plays_with_mouse(s)) play_with_mouse(s);  // (its other parts go with its keys)
    default_keys(s);
    s.mouse_stick = layout == KeyLayout::Mouse;
    const auto set = [&](std::initializer_list<std::pair<Control, std::vector<std::string>>> keys) {
        for (const auto& [c, k] : keys) s.keys[c] = k;
    };
    if (layout == KeyLayout::NoKeypad || layout == KeyLayout::LeftHanded)  // the arrows are taken: the D-pad on the number row
        set({{kCtlUp, {"1"}}, {kCtlDown, {"2"}}, {kCtlLeft, {"3"}}, {kCtlRight, {"4"}}});
    if (layout == KeyLayout::NoKeypad)
        set({{kCtlRightStickUp, {"Up"}}, {kCtlRightStickDown, {"Down"}}, {kCtlRightStickLeft, {"Left"}}, {kCtlRightStickRight, {"Right"}}});
    if (layout == KeyLayout::LeftHanded)
        set({{kCtlLeftStickUp, {"Up"}}, {kCtlLeftStickDown, {"Down"}}, {kCtlLeftStickLeft, {"Left"}}, {kCtlLeftStickRight, {"Right"}},
             {kCtlRightStickUp, {"W"}}, {kCtlRightStickDown, {"S"}}, {kCtlRightStickLeft, {"A"}}, {kCtlRightStickRight, {"D"}},
             {kCtlA, {"Space"}}, {kCtlB, {"Q"}}, {kCtlX, {"E"}}, {kCtlY, {"R"}}, {kCtlBlack, {"F"}}, {kCtlWhite, {"Tab"}},
             {kCtlLeftTrigger, {"Left Shift"}}, {kCtlRightTrigger, {"Left Ctrl"}}, {kCtlBack, {"Backspace"}},
             {kCtlLeftThumb, {"Z"}}, {kCtlRightThumb, {"X"}}});
    if (layout == KeyLayout::Mouse)
        set({{kCtlA, {"Space", "Mouse Left"}}, {kCtlB, {"L", "C"}}, {kCtlX, {"J", "R"}}, {kCtlY, {"I", "T"}},
             {kCtlRightTrigger, {"Right Shift", "Mouse Right"}}});
    // A key kept for walking or fighting that the layout has given a control does so no more.
    const auto given = [&](const std::string& key) {
        return std::ranges::any_of(s.keys, [&](const auto& list) { return std::ranges::any_of(list, [&](const std::string& k) { return same_key(k, key); }); });
    };
    std::erase_if(s.walk_keys, given), std::erase_if(s.fight_keys, given);
}

void change_pad(PadMap& pad, PadChange change) {
    const auto swap = [&](Control a, Control b) { std::swap(pad[a], pad[b]); };
    switch (change) {
        case PadChange::SwapSticks:
            swap(kCtlLeftStickUp, kCtlRightStickUp), swap(kCtlLeftStickDown, kCtlRightStickDown);
            swap(kCtlLeftStickLeft, kCtlRightStickLeft), swap(kCtlLeftStickRight, kCtlRightStickRight);
            break;
        case PadChange::SwapFaces: swap(kCtlA, kCtlB), swap(kCtlX, kCtlY); break;
        case PadChange::InvertRightY: swap(kCtlRightStickUp, kCtlRightStickDown); break;
        case PadChange::InvertRightX: swap(kCtlRightStickLeft, kCtlRightStickRight); break;
    }
}

bool stick_turns_camera(const PadMap& pad) {
    return (pad[kCtlLeftTrigger] == kCtlRightStickLeft && pad[kCtlRightTrigger] == kCtlRightStickRight) ||
           (pad[kCtlLeftTrigger] == kCtlRightStickRight && pad[kCtlRightTrigger] == kCtlRightStickLeft);
}
void turn_with_stick(PadMap& pad, Control& fight_button) {
    const bool back = stick_turns_camera(pad);
    for (const Control c : {kCtlLeftTrigger, kCtlRightTrigger, kCtlRightStickUp, kCtlRightStickDown, kCtlRightStickLeft, kCtlRightStickRight})
        pad[c] = back ? c : kControlCount;
    if (back) {
        if (fight_button == kCtlRightTrigger) fight_button = kControlCount;
        return;
    }
    pad[kCtlLeftTrigger] = kCtlRightStickLeft, pad[kCtlRightTrigger] = kCtlRightStickRight;
    if (fight_button == kControlCount) fight_button = kCtlRightTrigger;
}

// Values that versions up to 0.54.0 refuse: they took the default instead, and the next save there wrote
// it down, so that a player who went back a version and came again had lost the setting. Its own line has
// what comes nearest to it for them, and a second one, which they keep without knowing it, the value.
static constexpr std::string_view kNewer = "_newer";
static constexpr uint32_t kOlderDamage = 25, kOlderReaper = 400;  // the least and the most they take
static bool newer_input(Control input) { return uint32_t(input) >= uint32_t(kExtraMisc2) && uint32_t(input) < uint32_t(kPadInputCount); }

std::string settings_text(const Settings& s) { return text_of(s, true); }
static std::string text_of(const Settings& s, bool for_older) {
    if (s.enhanced_display) {
        Settings saved = s;
        set_original_display(saved, false);
        return text_of(saved, for_older);
    }
    std::ostringstream o;
    const auto both = [&](const char* name, const auto& value, const auto& older) {
        o << name << " = ";
        if (!for_older || value == older) return void(o << value << "\n");
        o << older << "\n# (The line above is for versions up to 0.54.0. While it is as it stands, this one counts.)\n" << name << kNewer << " = " << value << "\n";
    };
    const auto input = [&](const char* name, Control value, Control older) {
        both(name, std::string_view(pad_input_name(value)), std::string_view(pad_input_name(newer_input(value) ? older : value)));
    };
    // The lines kept from the file read (Settings::unknown) at their section's end.
    const auto kept = [&](std::string_view section) {
        for (const auto& [where, line] : s.unknown)
            if (where == section) o << line << "\n";
    };
    o << "# Grabbed by the Ghoulies QilinRecomp: settings. The settings menu (F1 or Esc in the\n"
         "# game, or Back and Start together on a controller) changes them and writes\n"
         "# them here; this file can be edited by hand too.\n\n";
    o << "[display]\n"
         "# Borderless, at the desktop's mode (F11 or Alt+Enter switch it).\n"
         "fullscreen = " << on(s.fullscreen) << "\n"
         "# Windows: on, the graphics driver may give a full-screen game the screen to\n"
         "# itself, past the desktop; off: never. Try off if full screen stays black.\n"
         "exclusive_fullscreen = " << on(s.exclusive_fullscreen) << "\n"
         "# integer: whole multiples of the picture (the sharpest); fit: the largest\n"
         "# that keeps its shape; stretch: the whole window.\n"
         "scaling = " << (s.scaling == Settings::Scaling::Integer ? "integer" : s.scaling == Settings::Scaling::Stretch ? "stretch" : "fit") << "\n"
         "# on: bilinear; off: sharp pixels (each of the game's pixels a solid block).\n"
         "smooth = " << on(s.smooth) << "\n"
         "# AMD FidelityFX Super Resolution 1 where the picture is shown larger than\n"
         "# the render resolution (not at whole multiples), and its sharpening, 0-100.\n"
         "fsr = " << on(s.fsr) << "\n"
         "sharpness = " << s.sharpness << "\n"
         "# Anti-aliasing: off, smaa (SMAA 1x: jagged edges smoothed, at the\n"
         "# render resolution, before any upscaling), or fsr3 (AMD FidelityFX Super\n"
         "# Resolution 3: the 3D scene smoothed over frames, and drawn smaller and\n"
         "# upscaled by fsr3_mode).\n"
         "antialiasing = " << (s.fsr3 != Settings::Fsr3::Off ? "fsr3" : s.smaa ? "smaa" : "off") << "\n"
         "# FSR 3: native (at the render resolution), or quality, balanced or\n"
         "# performance (drawn 1.5, 1.7 or 2 times smaller).\n"
         "fsr3_mode = " << fsr3_mode_name(s.fsr3) << "\n"
         "# With FSR 3, its frame generation: a frame made halfway between each two\n"
         "# of the game's and shown between them (best with vsync).\n"
         "fsr3_frame_generation = " << on(s.fsr3_fg) << "\n"
         "# plain, or crt: a television's raster lines and phosphor stripes.\n"
         "look = " << (s.look == Settings::Look::Crt ? "crt" : "plain") << "\n"
         "# CRT: how dark the gaps between lines are, and the stripes' strength, 0-100.\n"
         "scanlines = " << s.scanlines << "\n"
         "mask = " << s.mask << "\n"
         "# The picture's colours, in percent of the game's own: brightness and\n"
         "# contrast 50-150, gamma 50-200 (above 100 the dark parts are lighter),\n"
         "# saturation 0 (black and white) to 200.\n"
         "brightness = " << s.brightness << "\n"
         "contrast = " << s.contrast << "\n"
         "gamma = " << s.gamma << "\n"
         "saturation = " << s.saturation << "\n"
         "# Effects the console's picture doesn't have, 0 (off) to 100; each costs\n"
         "# graphics speed. ambient_occlusion: soft shade in corners and where things\n"
         "# meet the floor; glow: light spreads around lamps, flames and lightning.\n"
         "ambient_occlusion = " << s.ambient_occlusion << "\n"
         "glow = " << s.glow << "\n"
         "# Beside a picture narrower than the window (the storybook's pages on a wide\n"
         "# screen, a 4:3 picture): 0 black, as the original, to 100: the picture's own\n"
         "# colours, soft, from dim to bright.\n"
         "beside = " << s.beside << "\n"
         "# Colours that a kind of colour blindness confuses, moved apart: off,\n"
         "# protanopia or deuteranopia (red and green), or tritanopia (blue and yellow).\n"
         "colour_aid = " << kColourAids[size_t(s.colour_aid)] << "\n"
         "# on: at the display's refresh, no tearing; off: the lowest latency.\n"
         "vsync = " << on(s.vsync) << "\n"
         "# on: with vsync, a frame that comes late is shown at once (it may tear)\n"
         "# instead of at the next refresh, where the display can.\n"
         "adaptive_vsync = " << on(s.adaptive_vsync) << "\n"
         "# on: with vsync and frame_rate original or 60, full screen at a refresh\n"
         "# rate that is a multiple of 60 Hz (120 on a 144 Hz screen), for even frames.\n"
         "match_refresh = " << on(s.match_refresh) << "\n"
         "# on: on a phone or tablet held sideways, each frame is drawn the way round\n"
         "# the screen is built instead of being turned by the system after (less work\n"
         "# for the device). off if the picture is ever the wrong way up.\n"
         "own_rotation = " << on(s.own_rotation) << "\n"
         "# Frames per second: original (30, as the console), 60, display (the\n"
         "# screen's refresh rate), or unlimited (capped at the refresh rate with vsync).\n"
         "frame_rate = " << (s.frame_rate == Settings::FrameRate::Original ? "original"
                             : s.frame_rate == Settings::FrameRate::Sixty  ? "60"
                             : s.frame_rate == Settings::FrameRate::Display ? "display"
                                                                            : "unlimited") << "\n"
         "# At most this many frames a second with display and unlimited, 30-500\n"
         "# (less heat and noise, or inside a variable refresh rate's range); 0: no\n"
         "# limit. unfocused_limit: the same while another window has the focus, 15-500,\n"
         "# with 60 too.\n"
         "frame_limit = " << s.frame_limit << "\n"
         "unfocused_limit = " << s.unfocused_limit << "\n"
         "# battery_limit: the same while the computer runs on its battery, 15-500.\n"
         "battery_limit = " << s.battery_limit << "\n"
         "# on: with vsync, at most one frame waiting for the screen (the least lag).\n"
         "low_latency = " << on(s.low_latency) << "\n"
         "# on: the controls answer sooner still where frames pile up, with vsync or on\n"
         "# a graphics card at its limit; a frame that takes long is seen as a stutter\n"
         "# more often. low_latency counts as on with it. Not with original.\n"
         "shortest_delay = " << on(s.shortest_delay) << "\n"
         "# on: the frame rate counter, top left (F3 switches it).\n"
         "performance_overlay = " << on(s.performance_overlay) << "\n"
         "# The graphics card that draws the game, where the computer has several, by\n"
         "# its name as the settings menu lists it; empty: the best one. From the next start.\n"
         "graphics_card = " << write_string(s.graphics_card) << "\n"
         "# Texture filtering: 1 (the console's), 2, 4, 8 or 16.\n"
         "anisotropy = " << s.anisotropy << "\n"
         "# draw_distance: 1 (original), 2, 4, 8 or 16.\n"
         "draw_distance = " << s.draw_distance << "\n"
         "# view_width: how much of the room the camera shows in play, 100 (the game's\n"
         "# own) to 150 percent; more makes the room smaller. Not at 4:3.\n"
         "view_width = " << s.view_width << "\n"
         "# The characters' shadows on the floor. As the console drew them:\n"
         "# resolution 1, softness 0, strength 100, distance 1, fade off, limit 5,\n"
         "# waver on.\n"
         "# shadow_resolution: auto (the render resolution's), or 1 (256x256, the\n"
         "# original), 2, 4 or 8 times as fine. Higher costs graphics speed.\n"
         "shadow_resolution = ";
    if (s.shadow_resolution) o << s.shadow_resolution;
    else o << "auto";
    o << "\n"
         "# How blurred their edges are, 0-100; 0: as the original. Costs graphics speed.\n"
         "shadow_softness = " << s.shadow_softness << "\n"
         "# How dark they are: 0 (none) to 100 (the original) percent.\n"
         "shadow_strength = " << s.shadow_strength << "\n"
         "# How far from the camera they are drawn: 1 (original), 2 or 4 times as\n"
         "# far. Farther means more of them, which costs speed.\n"
         "shadow_distance = " << s.shadow_distance << "\n"
         "# on: they fade out toward that distance; off: they vanish at it (original).\n"
         "shadow_fade = " << on(s.shadow_fade) << "\n"
         "# At most this many characters' shadows at once, the nearest of the first\n"
         "# 25 in view; a level can ask for its own number. 5\n"
         "# (original) to 25. More costs speed.\n"
         "shadow_limit = " << s.shadow_limit << "\n"
         "# on: candles and fires make them waver (original); off: they hold still.\n"
         "shadow_waver = " << on(s.shadow_waver) << "\n"
         "# texture_packs: PNG and DDS files named <width>x<height>_<hash>.png (or\n"
         "# .dds) in textures/load in the data folder (or in folders in it) are drawn\n"
         "# in their textures' place, at any size. dump_textures: every texture drawn\n"
         "# is saved there, so named, to textures/dump, once. texture_pack_size:\n"
         "# replacements with a longer side than this are made smaller, for a graphics\n"
         "# card with little memory: 512, 1024, 2048, 4096 or 8192; 0: any size.\n"
         "texture_packs = " << on(s.texture_packs) << "\n"
         "dump_textures = " << on(s.dump_textures) << "\n"
         "texture_pack_size = " << s.texture_pack_size << "\n"
         "# sharp_textures: the game's own textures made larger, with sharp outlines and\n"
         "# more of their detail, 0 (as they are) to 100 percent. For render resolutions\n"
         "# of 2 and more; takes some graphics memory.\n"
         "sharp_textures = " << s.sharp_textures << "\n"
         "# The picture's shape, width:height: auto (the screen's own), 4:3 (the\n"
         "# original), 16:10, 16:9, 64:27 (21:9), 32:9, or any other from 4:3 to 4:1.\n"
         "# One within 2% of the screen's own (64:27 on 3440x1440) is taken as that.\n"
         "# Wider than 4:3, the game's cameras see more at the sides.\n"
         "aspect = ";
    if (s.aspect_w && s.aspect_h) o << s.aspect_w << ":" << s.aspect_h;
    else o << "auto";
    o << "\n"
         "# The render resolution: auto (the window's size), or 1 (640x480, the\n"
         "# original) to 4 (1920 lines), its width following the picture's shape.\n"
         "resolution = ";
    if (s.resolution) o << s.resolution;
    else o << "auto";
    o << "\n"
         "# The HUD on pictures wider than 4:3, at its own shape: edges (each part at\n"
         "# the screen's edge it's nearest), middle (the 4:3 area, as on a 4:3 TV), or\n"
         "# stretched (as the game draws it).\n"
         "hud = " << (s.hud == Settings::Hud::Middle ? "middle" : s.hud == Settings::Hud::Stretched ? "stretched" : "edges") << "\n"
         "# The HUD's corners: original (where the game puts them, at its size) or\n"
         "# custom (moved to the insets below, 0-25 percent of the picture from its\n"
         "# edges, 0 against them, and drawn at hud_size, 50-200 percent).\n"
         "hud_placement = " << (s.hud_placement == Settings::HudPlacement::Custom ? "custom" : "original") << "\n"
         "hud_inset_x = " << s.hud_inset_x << "\n"
         "hud_inset_y = " << s.hud_inset_y << "\n"
         "hud_size = " << s.hud_size << "\n"
         "# on: the HUD, text and pages have smooth outlines at a higher render\n"
         "# resolution, where the console's small pictures show their steps.\n"
         "smooth_hud = " << on(s.smooth_hud) << "\n"
         "# The settings menu's text size, 75-200 percent (as far as the window has room).\n"
         "menu_text_size = " << s.menu_text_size << "\n"
         "# The settings menu's language: auto (the game's), english, german, french,\n"
         "# spanish or italian.\n"
         "menu_language = " << std::ranges::find(kMenuLanguages, s.menu_language, &std::pair<uint32_t, const char*>::first)->second << "\n"
         "# on: the settings menu white and yellow on solid black, easier to read.\n"
         "menu_contrast = " << on(s.menu_contrast) << "\n"
         "# on: the settings menu opens, and pauses the game, when another window\n"
         "# takes the focus.\n"
         "pause_unfocused = " << on(s.pause_unfocused) << "\n"
         "# on: the same when the computer slept, or its screen went dark (not on a\n"
         "# phone, where pause_unfocused does it).\n"
         "pause_asleep = " << on(s.pause_asleep) << "\n"
         "# on: at most 30 frames a second while a phone or tablet is too hot.\n"
         "cool_when_hot = " << on(s.cool_when_hot) << "\n";
    kept("display");
    o << "\n[controls]\n"
         "# on: the settings menu opens, and pauses the game, when a controller is\n"
         "# disconnected (its battery flat, say).\n"
         "pause_controller_lost = " << on(s.pause_controller_lost) << "\n"
         "# On a phone: the same for a call, and when the headphones are unplugged.\n"
         "pause_phone = " << on(s.pause_phone) << "\n"
         "# On an iPhone or iPad: the controller drawn on the screen, auto (while no\n"
         "# controller or keyboard is connected), always or never; its size (50-200) and\n"
         "# opacity (10-100) in percent, and how far up a large screen it stands (0-100).\n"
         "touch_controls = " << (s.touch_controls == Settings::TouchShown::Always ? "always" : s.touch_controls == Settings::TouchShown::Never ? "never" : "auto") << "\n"
         "touch_size = " << s.touch_size << "\n"
         "touch_opacity = " << s.touch_opacity << "\n"
         "touch_height = " << s.touch_height << "\n"
         "# The controllers' rumble: on or off.\n"
         "rumble = " << on(s.rumble) << "\n"
         "# The rumble's strength: 0-100 percent of what the game asks for.\n"
         "rumble_strength = " << s.rumble_strength << "\n"
         "# How much of each stick's travel from the centre reads as the centre,\n"
         "# 0-50 percent (the rest stretched over the whole range); 0: the game's own only.\n"
         "stick_deadzone = " << s.stick_deadzone << "\n"
         "# The right stick's own dead zone, 0-50, or same (as the left's).\n"
         "right_stick_deadzone = " << (s.right_stick_deadzone ? std::to_string(*s.right_stick_deadzone) : "same") << "\n"
         "# How much of the far end of the sticks' travel reads as fully pushed, 0-30\n"
         "# percent, for a stick that no longer reaches its edge.\n"
         "stick_outer = " << s.stick_outer << "\n"
         "# The sticks' response, 50-200: 100 straight; more is finer near the centre.\n"
         "stick_curve = " << s.stick_curve << "\n"
         "# The triggers: how much of their travel reads as let go (0-50 percent), and\n"
         "# where they read as fully pressed (10-100 percent).\n"
         "trigger_deadzone = " << s.trigger_deadzone << "\n"
         "trigger_full = " << s.trigger_full << "\n"
         "# on: moving the mouse pushes the right stick, mouse_speed (10-400 percent)\n"
         "# saying how readily. The pointer is held in the window while playing.\n"
         "mouse_stick = " << on(s.mouse_stick) << "\n"
         "mouse_speed = " << s.mouse_speed << "\n"
         "# on: moving the mouse turns the game's camera, by as much as it moves (at\n"
         "# mouse_speed), in mouse_stick's place; mouse_invert: the other way round. Not\n"
         "# with frame_rate = original.\n"
         "mouse_camera = " << on(s.mouse_camera) << "\n"
         "mouse_invert = " << on(s.mouse_invert) << "\n"
         "# on: the mouse works the game's own menus, messages and book: its left button\n"
         "# is A, the right one B, the wheel or a stroke of it the D-pad.\n"
         "mouse_menus = " << on(s.mouse_menus) << "\n"
         "# on: the sticks start where the game's own dead zone (30 percent) ends, for\n"
         "# small and slanting pushes; at least 8 percent of their own is kept.\n"
         "stick_direct = " << on(s.stick_direct) << "\n"
         "# on: every controller plays as controller 1.\n"
         "shared_controllers = " << on(s.shared_controllers) << "\n"
         "# on: of several controllers the one whose button is pressed plays, once the\n"
         "# other has rested for a second or by pressing Start. Off, and with frame_rate =\n"
         "# original: the game keeps the one that began, as on the Xbox.\n"
         "any_controller = " << on(s.any_controller) << "\n"
         "# on: the direction pad pushes the left stick too.\n"
         "dpad_walks = " << on(s.dpad_walks) << "\n"
         "# on: the light of a controller that has one shows Cooper's health.\n"
         "light_bar = " << on(s.light_bar) << "\n"
         "# The rumble in the triggers too (0-100 percent of what the game asks for;\n"
         "# Xbox One controllers and later), and how hard a DualSense's triggers are to\n"
         "# press (0-100 percent).\n"
         "trigger_rumble = " << s.trigger_rumble << "\n"
         "trigger_resistance = " << s.trigger_resistance << "\n"
         "# A controller's button that makes its left stick the right one while held,\n"
         "# to play with one hand: named as the controller's section below has them, or none.\n";
    input("stick_shift", s.stick_shift, kControlCount);
    o << "# on: one press of that button changes the stick over, the next changes it back.\n"
         "stick_shift_stays = " << on(s.stick_shift_stays) << "\n"
         "# A controller's button that keeps the left stick's push after it's let go,\n"
         "# until it's pressed again: named as above, or none.\n";
    input("stick_keep", s.stick_keep, kControlCount);
    o << "# For hands that tremble. shortest_press: milliseconds a button must be held\n"
         "# to count, 0-500. ignore_repeats: milliseconds after a button is let go in\n"
         "# which it doesn't count again, 0-1000. steady_sticks: how much the sticks'\n"
         "# trembling is evened out, 0-100 percent (they answer later for it).\n"
         "shortest_press = " << s.shortest_press << "\n"
         "ignore_repeats = " << s.ignore_repeats << "\n"
         "steady_sticks = " << s.steady_sticks << "\n"
         "# on: holding Back alone for a second opens the settings menu, as Back and Start do.\n"
         "menu_hold = " << on(s.menu_hold) << "\n"
         "# on: the game's pictures of the Xbox controller's buttons show the keys or\n"
         "# the buttons of what you play with instead.\n"
         "own_buttons = " << on(s.own_buttons) << "\n"
         "# Turning a controller with a gyroscope pushes a stick: off, right or left;\n"
         "# how readily (10-400 percent); and the button to hold for it (none: always).\n"
         "gyro = " << (s.gyro == Settings::Gyro::Right ? "right" : s.gyro == Settings::Gyro::Left ? "left" : "off") << "\n"
         "gyro_speed = " << s.gyro_speed << "\n";
    input("gyro_button", s.gyro_button, kControlCount);
    o << "# Controls that stay on once pressed until pressed again, and controls\n"
         "# pressed over and over while held: their names below, separated by commas\n"
         "# (not a stick's directions).\n"
         "toggled = " << held_controls(s, Hold::Toggle) << "\n"
         "repeated = " << held_controls(s, Hold::Repeat) << "\n"
         "# Keys that make the keyboard push the left stick only half way while held.\n"
         "walk = " << write_keys(s.walk_keys) << "\n"
         "# Keys, and a controller's input (named as further down, or none), that push the\n"
         "# right stick towards the nearest ghoul while held.\n"
         "fight = " << write_keys(s.fight_keys) << "\n";
    input("fight_button", s.fight_button, kControlCount);
    o << "# on: they hit where the camera looks, not at the nearest ghoul.\n"
         "fight_ahead = " << on(s.fight_ahead) << "\n"
         "# The keyboard's keys for each of the Xbox controller's controls (SDL's\n"
         "# names, or Mouse Left, Mouse Middle, Mouse Right, Mouse Back, Mouse Forward,\n"
         "# Mouse Wheel Up and Mouse Wheel Down; several separated by commas; empty for none). A key on two\n"
         "# controls presses both.\n";
    for (uint32_t c = 0; c < kControlCount; ++c) {
        o << control_name(Control(c)) << " = " << write_keys(s.keys[c]) << "\n";
    }
    kept("controls");
    o << "\n[controller]\n"
         "# Which of a controller's own buttons, triggers or stick directions each\n"
         "# control reads: named as the control it is by default (black is the right\n"
         "# shoulder button, white the left), or none; or a button only some\n"
         "# controllers have: paddle1 to paddle4, touchpad, misc (share).\n";
    for (uint32_t c = 0; c < kControlCount; ++c)
        input(control_name(Control(c)), s.pad[c], Control(c));
    kept("controller");
    for (const auto& [kind, pad] : s.own_pads) {
        const std::string own = "controller " + kind;
        o << "\n[" << own << "]\n"
             "# In place of [controller] for this kind of controller (the numbers of its\n"
             "# maker and model).\n";
        for (uint32_t c = 0; c < kControlCount; ++c) input(control_name(Control(c)), pad[c], Control(c));
        kept(own);
    }
    o << "\n[comfort]\n"
         "# The game made easier to see, to play or to sit through. As the console\n"
         "# played it: 100 for every number; button_scene_penalty, button_scene_fail,\n"
         "# scare_flash and show_hud on, the rest off.\n"
         "# How fast the game goes while you're in control: 50-100 percent.\n"
         "game_speed = " << s.game_speed << "\n"
         "# What hits take from you: 0-100 percent of the game's own.\n";
    both("damage_taken", s.damage_taken, std::max(s.damage_taken, kOlderDamage));
    o << "# How much less hits take from you for each defeat in the same part of the\n"
         "# story: 0-50 percent, down to a quarter. The next part begins anew.\n"
         "defeat_help = " << s.defeat_help << "\n"
         "# What a hit takes from a ghoul: 100-300 percent.\n"
         "damage_dealt = " << s.damage_dealt << "\n"
         "# How long the Grim Reaper's countdown lasts: 100-1000 percent.\n";
    both("reaper_time", s.reaper_time, std::min(s.reaper_time, kOlderReaper));
    o << "# How long messages stay that close by themselves: 100-400 percent.\n"
         "message_time = " << s.message_time << "\n"
         "# The scary scenes where buttons are pressed in time. button_scene_time:\n"
         "# how long each beat lasts, 100-400 percent. button_scene_penalty: on, a\n"
         "# wrong button locks the right one out for a second; off, it does nothing.\n"
         "# button_scene_auto: on, the buttons press themselves. button_scene_fail:\n"
         "# off, running out of time ends the scene well, without a hurt.\n"
         "button_scene_time = " << s.button_time << "\n"
         "button_scene_penalty = " << on(s.button_penalty) << "\n"
         "button_scene_auto = " << on(s.button_auto) << "\n"
         "button_scene_fail = " << on(s.button_fail) << "\n"
         "# on: holding the stick to a side shakes a ghoul off, as shaking it does.\n"
         "hold_to_shake = " << on(s.hold_to_shake) << "\n"
         "# How strongly the camera shakes: 0 (not at all) to 100 percent.\n"
         "camera_shake = " << s.camera_shake << "\n"
         "# How fast the triggers turn the camera: 25-200 percent.\n"
         "camera_turn_speed = " << s.camera_turn_speed << "\n"
         "# How far the camera swings round behind you by itself, in the scenes where\n"
         "# it does: 0 (not at all) to 100 percent.\n"
         "camera_follow = " << s.camera_follow << "\n"
         "# How far away and how high the camera is, of each scene's own: 75-150 and\n"
         "# 75-200 percent. The room's walls and ceiling still hold it in.\n"
         "camera_distance = " << s.camera_distance << "\n"
         "camera_height = " << s.camera_height << "\n"
         "# on: lights don't flicker, and lightning is a quarter as bright.\n"
         "steady_lights = " << on(s.steady_lights) << "\n"
         "# off: the screen doesn't flash red at a scare.\n"
         "scare_flash = " << on(s.scare_flash) << "\n"
         "# on: your health stays on the screen instead of showing when it changes.\n"
         "show_health = " << on(s.show_health) << "\n"
         "# off: nothing is drawn over the picture: no health, score or countdown\n"
         "# (but the health roulette, while it spins).\n"
         "show_hud = " << on(s.show_hud) << "\n"
         "# on: an arrow over each ghoul in view, two red ones over the Grim Reaper.\n"
         "mark_ghouls = " << on(s.mark_ghouls) << "\n"
         "# The health each ghoul in view has left, as a bar over it: off, hurt (only\n"
         "# over those that have lost some), or always.\n"
         "ghoul_health = " << (s.ghoul_health == Settings::GhoulHealth::Always ? "always" : s.ghoul_health == Settings::GhoulHealth::Hurt ? "hurt" : "off") << "\n"
         "# on: what a locked room asks stands bottom left in words, with what is left.\n"
         "room_rules = " << on(s.room_rules) << "\n"
         "# A blue arrow to what the scene waits for (a door, a thing, a key): off,\n"
         "# stuck (once nothing has moved on for a minute), or always.\n"
         "show_way = " << (s.show_way == Settings::ShowWay::Always ? "always" : s.show_way == Settings::ShowWay::Stuck ? "stuck" : "off") << "\n"
         "# on: a yellow arrow to the scene's bonus book, or what hides it, until it is found.\n"
         "show_book = " << on(s.show_book) << "\n"
         "# on: Cooper hits the ghouls within reach by himself, where the room's rules let him.\n"
         "fight_auto = " << on(s.fight_auto) << "\n"
         "# on: you play the story as Amber, from the next scene on. Not with\n"
         "# frame_rate = original.\n"
         "play_as_amber = " << on(s.play_as_amber) << "\n"
         "# on: other ghouls in some of the story's rooms, from the room after the next\n"
         "# on. Not with frame_rate = original.\n"
         "other_ghouls = " << on(s.other_ghouls) << "\n"
         "# Which ones, 1 to 999: the same number has the same ghouls for everybody.\n"
         "mansion = " << s.mansion << "\n"
         "# on: an arrow at the screen's edge for each sound to the side or behind.\n"
         "show_sounds = " << on(s.show_sounds) << "\n"
         "# on: the name of who makes the sound beside each arrow.\n"
         "name_sounds = " << on(s.name_sounds) << "\n"
         "# on: a foe heard to the side or behind gives a pulse on that side of the controller.\n"
         "rumble_sounds = " << on(s.rumble_sounds) << "\n"
         "# Read aloud by the system's own voice: this menu, the game's messages, and\n"
         "# how fast, 50-300 percent. F2 switches the first two on and off together.\n"
         "read_menu = " << on(s.read_menu) << "\n"
         "read_messages = " << on(s.read_messages) << "\n"
         "reading_speed = " << s.reading_speed << "\n"
         "# on: Start skips the book's story pages the first time they play too. The\n"
         "# rooms' cutscenes always play (fast_cutscenes).\n"
         "skip_cutscenes = " << on(s.skip_cutscenes) << "\n"
         "# on: holding Start in a cutscene of a room plays it some eight times as fast.\n"
         "fast_cutscenes = " << on(s.fast_cutscenes) << "\n"
         "# on: the screens between scenes come and go three times as fast, and so do\n"
         "# the book's pages, the pause menu and the messages.\n"
         "quick_transitions = " << on(s.quick_transitions) << "\n"
         "# on: the game starts at the book where you pick a save, without the opening.\n"
         "skip_intro = " << on(s.skip_intro) << "\n"
         "# on: the time you take for each scene of the story is shown, and the best\n"
         "# ones are kept in scene_times.txt beside this file.\n"
         "scene_clock = " << on(s.scene_clock) << "\n"
         "# on: a run through the story is timed, from a new story's first page to the\n"
         "# ending. The runs are kept in runs.txt beside this file.\n"
         "run_clock = " << on(s.run_clock) << "\n"
         "# on: in a challenge the next medal is shown, and the number it takes.\n"
         "medal_in_reach = " << on(s.medal_in_reach) << "\n"
         "# on: goals to reach, which the console didn't have: a line says when one is.\n"
         "# They are kept in goals.txt beside this file.\n"
         "goals = " << on(s.goals) << "\n";
    kept("comfort");
    o << "\n[sound]\n"
         "# 0-200: over 100 is louder than the console, the peaks held back.\n"
         "volume = " << s.volume << "\n"
         "# Each 0-100: the music, the effects, the voices, and the movies and cutscenes.\n"
         "music_volume = " << s.music_volume << "\n"
         "effects_volume = " << s.effects_volume << "\n"
         "speech_volume = " << s.speech_volume << "\n"
         "movie_volume = " << s.movie_volume << "\n"
         "# -100 (left only) to 100 (right only).\n"
         "balance = " << s.balance << "\n"
         "# The same sound in both ears: on or off.\n"
         "mono = " << on(s.mono) << "\n"
         "# Quiet sounds louder and loud ones quieter, for playing low: on or off.\n"
         "night_mode = " << on(s.night_mode) << "\n"
         "# For stereo headphones: the sounds made for speakers as from speakers in a\n"
         "# room: on or off.\n"
         "headphones = " << on(s.headphones) << "\n"
         "# Milliseconds of sound kept ready, 20-200: less for a shorter delay, more\n"
         "# where the sound breaks up.\n"
         "delay = " << s.sound_delay << "\n"
         "# Silent while another window has the focus: on or off.\n"
         "mute_unfocused = " << on(s.mute_unfocused) << "\n"
         "# No sound at all, the volume staying as it is: on or off.\n"
         "muted = " << on(s.muted) << "\n"
         "# What turns that on and off in play: a key, by its name (\"M\"), and a button only\n"
         "# some controllers have: misc1 (share), touchpad, paddle1 to paddle4, or leftstick\n"
         "# or rightstick (the sticks pressed in). Empty: none.\n"
         "mute_key = " << write_string(s.mute_key) << "\n"
         "mute_button = " << s.mute_button << "\n"
         "# 0: the device's own (5.1 where it has six speakers), 2: stereo, 6: 5.1.\n"
         "channels = " << s.channels << "\n"
         "# The playback device, by its name as the settings menu lists it; empty: the\n"
         "# system's default, followed when that changes.\n"
         "device = " << write_string(s.sound_device) << "\n";
    kept("sound");
    o << "\n[console]\n"
         "# The Xbox's language: 1 English, 2 Japanese, 3 German, 4 French,\n"
         "# 5 Spanish, 6 Italian, 7 Korean, 8 Chinese. Options depend on the disc.\n"
         "# At the first start the computer's, if the disc has it. From the next start.\n"
         "language = " << s.language << "\n";
    kept("console");
    o << "\n[saves]\n"
         "# As the game starts, a copy of all your saves in one .zip file, if they\n"
         "# changed since the last: on or off. 30 are kept: the newest 20, then the last\n"
         "# one of each day before those.\n"
         "backup = " << on(s.backup_saves) << "\n"
         "# The folder for them; empty: save-backups beside this file. A folder that an\n"
         "# online service syncs keeps them safe, and brings them to another computer.\n"
         "folder = " << write_string(s.backup_folder) << "\n";
    kept("saves");
    o << "\n[mods]\n"
         "# The mods that are on: names of folders in the folder mods beside this file,\n"
         "# separated by commas, whose files stand in for the disc's. Where two have the\n"
         "# same file, the one named first goes first. From the next start.\n"
         "use = " << write_keys(s.mods) << "\n";
    kept("mods");
    // Sections this version doesn't have, in the order the file had them.
    std::vector<std::string_view> others;
    for (const auto& [where, line] : s.unknown)
        if (!known_section(where) && std::ranges::find(others, std::string_view(where)) == others.end()) others.push_back(where);
    for (const std::string_view section : others) {
        o << "\n[" << section << "]\n";
        kept(section);
    }
    return o.str();
}

bool key_given(const Settings& s, std::string_view key) {
    const auto has = [&](const std::vector<std::string>& keys) { return std::ranges::any_of(keys, [&](const std::string& k) { return same_key(k, key); }); };
    return has(s.walk_keys) || has(s.fight_keys) || std::ranges::any_of(s.keys, has);
}

std::vector<std::pair<std::string, std::vector<Control>>> shared_key_list(const Settings& s) {
    std::vector<std::pair<std::string, std::vector<Control>>> shared;
    for (uint32_t c = 0; c < kControlCount; ++c) {
        for (const std::string& key : s.keys[c]) {
            // Said once, at the key's first control: the others it's also on.
            const auto has = [&](uint32_t control) { return std::ranges::any_of(s.keys[control], [&](const std::string& k) { return same_key(k, key); }); };
            bool earlier = false;
            for (uint32_t e = 0; e < c && !earlier; ++e) earlier = has(e);
            if (earlier) continue;
            std::vector<Control> controls = {Control(c)};
            for (uint32_t other = c + 1; other < kControlCount; ++other)
                if (has(other)) controls.push_back(Control(other));
            if (controls.size() >= 2) shared.emplace_back(key, std::move(controls));
        }
    }
    return shared;
}

std::vector<std::string> shared_keys(const Settings& s) {
    std::vector<std::string> notes;
    for (const auto& [key, controls] : shared_key_list(s)) {
        std::string note = key + " presses " + (controls.size() == 2 ? "both " : "all of ") + control_label(controls[0]);
        for (size_t k = 1; k < controls.size(); ++k) note += std::string(k + 1 == controls.size() ? " and " : ", ") + control_label(controls[k]);
        notes.push_back(std::move(note));
    }
    return notes;
}

// Whether what an older version has left of `key` is what text_of wrote there for it (kNewer): the value beside it still counts.
static bool newer_counts(const Settings& s, std::string_view section, std::string_view key) {
    if (section == "comfort") return key == "damage_taken" ? s.damage_taken == kOlderDamage : key == "reaper_time" && s.reaper_time == kOlderReaper;
    if (section == "controls") return (key == "stick_shift" ? s.stick_shift : key == "stick_keep" ? s.stick_keep : key == "fight_button" ? s.fight_button : s.gyro_button) == kControlCount;
    const auto own = s.own_pads.find(std::string(pad_section(section)));
    const PadMap& pad = own != s.own_pads.end() ? own->second : s.pad;
    for (uint32_t c = 0; c < kControlCount; ++c)
        if (key == control_name(Control(c))) return pad[c] == Control(c);
    return false;
}
static bool has_newer(std::string_view section, std::string_view key) {
    if (section == "comfort") return key == "damage_taken" || key == "reaper_time";
    if (section == "controls") return key == "stick_shift" || key == "stick_keep" || key == "gyro_button" || key == "fight_button";
    if (section != "controller" && pad_section(section).empty()) return false;
    for (uint32_t c = 0; c < kControlCount; ++c)
        if (key == control_name(Control(c))) return true;
    return false;
}

// Whether the setting of [controls] is a list of keys.
static bool takes_keys(std::string_view key) {
    for (uint32_t c = 0; c < kControlCount; ++c)
        if (key == control_name(Control(c))) return true;
    return key == "walk" || key == "fight";
}

Settings parse_settings(const std::string& text, std::vector<std::string>& warnings) {
    Settings s = default_settings();
    std::istringstream in(normalized_text(text));
    std::string line, section;
    bool aspect_given = false, widescreen = true;  // 0.36's [console] widescreen = off, without an aspect: 4:3
    bool fsr3_on = false;                          // antialiasing = fsr3, in fsr3_mode
    Settings::Fsr3 fsr3_mode = Settings::Fsr3::Native;
    bool speech_read = false;                      // speech_volume given: effects_volume isn't its
    for (int n = 1; std::getline(in, line); ++n) {
        line = trim(line.substr(0, separator(line, '#')));
        // Empty, or a whole-line comment in the other INI convention (';'),
        // which a hand edit may use: neither is a setting.
        if (line.empty() || line.front() == ';') continue;
        // (A ';' comment may follow it: taken as no section at all, the lines
        // after it were read as the section before's.)
        if (const size_t end = line.find(']'); line.front() == '[' && end != std::string::npos) {
            const std::string rest = trim(line.substr(end + 1));
            if (rest.empty() || rest.front() == ';') {
                section = lower(trim(line.substr(1, end - 1)));
                continue;
            }
        }
        const size_t eq = line.find('=');
        auto warn = [&](const std::string& why) { warnings.push_back("line " + std::to_string(n) + ": " + why + " (ignored)"); };
        if (eq == std::string::npos) {
            warn("not a setting");
            continue;
        }
        // Names and words are read whatever their case ("VSync = On", as a
        // hand edit may have it); the keyboard keys and the devices' names keep theirs.
        std::string key = lower(trim(line.substr(0, eq)));
        if (key.ends_with(kNewer) && has_newer(section, std::string_view(key).substr(0, key.size() - kNewer.size()))) {
            key.resize(key.size() - kNewer.size());
            if (!newer_counts(s, section, key)) continue;  // (set anew since, in an older version or by hand)
        }
        std::string v = trim(line.substr(eq + 1));
        // "D:\Saves\" # my note: the folder's end is taken for a quote within it, and the note for more of its name.
        if (section == "saves" && key == "folder" && v.starts_with('"') && !v.ends_with('"'))
            if (const size_t end = v.find("\\\" #"); end != std::string::npos) v.resize(end + 2);
        const std::string kind(pad_section(section));
        // "50 ; my note": a comment, where the value is a word or a number (a
        // key can be ';' itself, and a device's name can have one).
        // In a list of keys, only after a key: "Space, ;" names two.
        if (section == "controls" && takes_keys(key)) {
            for (size_t note = v.find(" ;"); note != std::string::npos; note = v.find(" ;", note + 1))
                if (const std::string before = trim(v.substr(0, note)); before.back() != ',') {
                    v = before;
                    break;
                }
        } else if ((section == "display" && key != "graphics_card") || section == "controls" || section == "console" || section == "controller" || !kind.empty() || section == "comfort" || (section == "sound" && key != "device") ||
            (section == "saves" && key != "folder"))
            if (const size_t note = v.find(" ;"); note != std::string::npos) v = trim(v.substr(0, note));
        const std::string lv = lower(v);
        bool ok = true, known = true;
        // What a refused value should have been, for the warning ("0-100", "on or off").
        std::string expect;
        const auto flag = [&](bool* out) {
            expect = "on or off";
            return read_bool(lv, out);
        };
        const auto number = [&](uint32_t lo, uint32_t hi, uint32_t* out) {
            expect = std::to_string(lo) + "-" + std::to_string(hi);
            return read_uint(v, lo, hi, out);
        };
        if (section == "display") {
            if (key == "fullscreen") ok = flag(&s.fullscreen);
            else if (key == "match_refresh") ok = flag(&s.match_refresh);
            else if (key == "exclusive_fullscreen") ok = flag(&s.exclusive_fullscreen);
            else if (key == "graphics_card") {
                ok = read_string(v, s.graphics_card);
                expect = "a graphics card's name, any quotes closed";
            }
            else if (key == "scaling") {
                expect = "integer, fit or stretch";
                if (lv == "integer") s.scaling = Settings::Scaling::Integer;
                else if (lv == "fit") s.scaling = Settings::Scaling::Fit;
                else if (lv == "stretch") s.scaling = Settings::Scaling::Stretch;
                else ok = false;
            } else if (key == "smooth") ok = flag(&s.smooth);
            else if (key == "fsr") ok = flag(&s.fsr);
            else if (key == "sharpness") ok = number(0, 100, &s.sharpness);
            else if (key == "antialiasing") {
                expect = "off, smaa or fsr3";
                ok = lv == "smaa" || lv == "off" || lv == "fsr3";
                if (ok) s.smaa = lv == "smaa", fsr3_on = lv == "fsr3";
            } else if (key == "fsr3_frame_generation") {
                ok = flag(&s.fsr3_fg);
            } else if (key == "fsr3_mode") {
                expect = "native, quality, balanced or performance";
                ok = true;
                if (lv == "native") fsr3_mode = Settings::Fsr3::Native;
                else if (lv == "quality") fsr3_mode = Settings::Fsr3::Quality;
                else if (lv == "balanced") fsr3_mode = Settings::Fsr3::Balanced;
                else if (lv == "performance") fsr3_mode = Settings::Fsr3::Performance;
                else ok = false;
            }
            else if (key == "look") {
                expect = "plain or crt";
                if (lv == "plain") s.look = Settings::Look::Plain;
                else if (lv == "crt") s.look = Settings::Look::Crt;
                else ok = false;
            } else if (key == "scanlines") ok = number(0, 100, &s.scanlines);
            else if (key == "mask") ok = number(0, 100, &s.mask);
            else if (key == "brightness") ok = number(50, 150, &s.brightness);
            else if (key == "contrast") ok = number(50, 150, &s.contrast);
            else if (key == "gamma") ok = number(50, 200, &s.gamma);
            else if (key == "saturation") ok = number(0, 200, &s.saturation);
            else if (key == "ambient_occlusion") ok = number(0, 100, &s.ambient_occlusion);
            else if (key == "glow") ok = number(0, 100, &s.glow);
            else if (key == "beside") ok = number(0, 100, &s.beside);
            else if (key == "colour_aid") {
                expect = "off, protanopia, deuteranopia or tritanopia";
                ok = false;
                for (size_t i = 0; i < std::size(kColourAids); ++i)
                    if (lv == kColourAids[i]) s.colour_aid = Settings::ColourAid(uint8_t(i)), ok = true;
            }
            else if (key == "vsync") ok = flag(&s.vsync);
            else if (key == "adaptive_vsync") ok = flag(&s.adaptive_vsync);
            else if (key == "own_rotation") ok = flag(&s.own_rotation);
            else if (key == "frame_rate") {
                expect = "original, 60, display or unlimited";
                if (lv == "original" || lv == "30") s.frame_rate = Settings::FrameRate::Original;
                else if (lv == "60") s.frame_rate = Settings::FrameRate::Sixty;
                else if (lv == "display") s.frame_rate = Settings::FrameRate::Display;
                else if (lv == "unlimited") s.frame_rate = Settings::FrameRate::Unlimited;
                else ok = false;
            } else if (key == "frame_limit" || key == "unfocused_limit" || key == "battery_limit") {
                const bool focused = key == "frame_limit";
                uint32_t* const out = focused ? &s.frame_limit : key == "battery_limit" ? &s.battery_limit : &s.unfocused_limit;
                ok = lv == "0" || lv == "off" ? (*out = 0, true) : number(focused ? 30 : 15, 500, out);
                expect = focused ? "0 or 30-500" : "0 or 15-500";
            } else if (key == "low_latency") ok = flag(&s.low_latency);
            else if (key == "shortest_delay") ok = flag(&s.shortest_delay);
            else if (key == "performance_overlay") ok = flag(&s.performance_overlay);
            else if (key == "anisotropy") ok = number(1, 16, &s.anisotropy);
            else if (key == "draw_distance") {
                ok = read_multiple(v, 16, &s.draw_distance);
                expect = "1, 2, 4, 8 or 16";  // (3 was refused with "1-16 expected")
            }
            else if (key == "view_width") ok = number(100, 150, &s.view_width);
            else if (key == "shadow_resolution") {
                ok = lv == "auto" ? (s.shadow_resolution = 0, true) : read_multiple(v, 8, &s.shadow_resolution);
                expect = "auto, 1, 2, 4 or 8";
            } else if (key == "shadow_softness") ok = number(0, 100, &s.shadow_softness);
            else if (key == "shadow_strength") ok = number(0, 100, &s.shadow_strength);
            else if (key == "shadow_distance") {
                ok = read_multiple(v, 4, &s.shadow_distance);
                expect = "1, 2 or 4";
            } else if (key == "shadow_fade") ok = flag(&s.shadow_fade);
            else if (key == "shadow_limit") ok = number(5, 25, &s.shadow_limit);
            else if (key == "shadow_waver") ok = flag(&s.shadow_waver);
            else if (key == "sharp_textures") ok = number(0, 100, &s.sharp_textures);
            else if (key == "texture_packs") ok = flag(&s.texture_packs);
            else if (key == "dump_textures") ok = flag(&s.dump_textures);
            else if (key == "texture_pack_size") {
                uint32_t size = 0;
                ok = read_uint(v, 0, 8192, &size) && (size == 0 || (size >= 512 && std::has_single_bit(size)));
                if (ok) s.texture_pack_size = size;
                expect = "0, 512, 1024, 2048, 4096 or 8192";
            }
            else if (key == "aspect") {
                expect = "auto or width:height from 4:3 to 4:1";
                ok = aspect_given = read_aspect(lv, &s.aspect_w, &s.aspect_h);
            } else if (key == "hud") {
                expect = "edges, middle or stretched";
                if (lv == "edges") s.hud = Settings::Hud::Edges;
                else if (lv == "middle") s.hud = Settings::Hud::Middle;
                else if (lv == "stretched") s.hud = Settings::Hud::Stretched;
                else ok = false;
            } else if (key == "hud_placement") {
                expect = "original or custom";
                if (lv == "original") s.hud_placement = Settings::HudPlacement::Original;
                else if (lv == "custom") s.hud_placement = Settings::HudPlacement::Custom;
                else ok = false;
            } else if (key == "hud_inset_x") ok = number(0, 25, &s.hud_inset_x);
            else if (key == "hud_inset_y") ok = number(0, 25, &s.hud_inset_y);
            else if (key == "smooth_hud") ok = flag(&s.smooth_hud);
            else if (key == "hud_size") ok = number(50, 200, &s.hud_size);
            else if (key == "menu_text_size") ok = number(75, 200, &s.menu_text_size);
            else if (key == "menu_language") {
                expect = "auto, english, german, french, spanish or italian";
                const auto* word = std::ranges::find_if(kMenuLanguages, [&](const auto& l) { return lv == l.second; });
                ok = word != std::end(kMenuLanguages);
                if (ok) s.menu_language = word->first;
            } else if (key == "menu_contrast") ok = flag(&s.menu_contrast);
            else if (key == "pause_unfocused") ok = flag(&s.pause_unfocused);
            else if (key == "pause_asleep") ok = flag(&s.pause_asleep);
            else if (key == "cool_when_hot") ok = flag(&s.cool_when_hot);
            else if (key == "resolution") {
                ok = lv == "auto" ? (s.resolution = 0, true) : number(1, 4, &s.resolution);
                expect = "auto or 1-4";
            } else ok = known = false;
        } else if (section == "controls") {
            if (key == "pause_controller_lost") {
                ok = flag(&s.pause_controller_lost);
            } else if (key == "pause_phone") {
                ok = flag(&s.pause_phone);
            } else if (key == "touch_controls") {
                using Shown = Settings::TouchShown;
                ok = lv == "auto" || lv == "always" || lv == "never";
                if (ok) s.touch_controls = lv == "auto" ? Shown::Auto : lv == "always" ? Shown::Always : Shown::Never;
                expect = "auto, always or never";
            } else if (key == "touch_size") {
                ok = number(50, 200, &s.touch_size);
            } else if (key == "touch_opacity") {
                ok = number(10, 100, &s.touch_opacity);
            } else if (key == "touch_height") {
                ok = number(0, 100, &s.touch_height);
            } else if (key == "rumble") {
                ok = flag(&s.rumble);
            } else if (key == "rumble_strength") {
                ok = number(0, 100, &s.rumble_strength);
            } else if (key == "stick_deadzone") {
                ok = number(0, 50, &s.stick_deadzone);
            } else if (key == "right_stick_deadzone") {
                uint32_t zone = 0;
                ok = lv == "same" || number(0, 50, &zone);
                if (ok) s.right_stick_deadzone = lv == "same" ? std::nullopt : std::optional<uint32_t>(zone);
                expect = "same or 0-50";
            } else if (key == "stick_outer") {
                ok = number(0, 30, &s.stick_outer);
            } else if (key == "stick_curve") {
                ok = number(50, 200, &s.stick_curve);
            } else if (key == "trigger_deadzone") {
                ok = number(0, 50, &s.trigger_deadzone);
            } else if (key == "trigger_full") {
                ok = number(10, 100, &s.trigger_full);
            } else if (key == "mouse_stick") {
                ok = flag(&s.mouse_stick);
            } else if (key == "mouse_speed") {
                ok = number(10, 400, &s.mouse_speed);
            } else if (key == "mouse_camera") {
                ok = flag(&s.mouse_camera);
            } else if (key == "mouse_invert") {
                ok = flag(&s.mouse_invert);
            } else if (key == "mouse_menus") {
                ok = flag(&s.mouse_menus);
            } else if (key == "fight_ahead") {
                ok = flag(&s.fight_ahead);
            } else if (key == "stick_direct") {
                ok = flag(&s.stick_direct);
            } else if (key == "shared_controllers") {
                ok = flag(&s.shared_controllers);
            } else if (key == "any_controller") {
                ok = flag(&s.any_controller);
            } else if (key == "dpad_walks") {
                ok = flag(&s.dpad_walks);
            } else if (key == "light_bar") {
                ok = flag(&s.light_bar);
            } else if (key == "trigger_rumble") {
                ok = number(0, 100, &s.trigger_rumble);
            } else if (key == "trigger_resistance") {
                ok = number(0, 100, &s.trigger_resistance);
            } else if (key == "stick_shift" || key == "gyro_button" || key == "stick_keep" || key == "fight_button") {
                ok = read_input(lv, key == "stick_shift" ? &s.stick_shift : key == "stick_keep" ? &s.stick_keep : key == "fight_button" ? &s.fight_button : &s.gyro_button);
                expect = "a controller's input as [controller] names it, or none";
            } else if (key == "stick_shift_stays") {
                ok = flag(&s.stick_shift_stays);
            } else if (key == "shortest_press") {
                ok = number(0, 500, &s.shortest_press);
            } else if (key == "ignore_repeats") {
                ok = number(0, 1000, &s.ignore_repeats);
            } else if (key == "steady_sticks") {
                ok = number(0, 100, &s.steady_sticks);
            } else if (key == "menu_hold") {
                ok = flag(&s.menu_hold);
            } else if (key == "own_buttons") {
                ok = flag(&s.own_buttons);
            } else if (key == "gyro") {
                ok = lv == "off" || lv == "right" || lv == "left";
                if (ok) s.gyro = lv == "right" ? Settings::Gyro::Right : lv == "left" ? Settings::Gyro::Left : Settings::Gyro::Off;
                expect = "off, right or left";
            } else if (key == "gyro_speed") {
                ok = number(10, 400, &s.gyro_speed);
            } else if (key == "toggled" || key == "repeated") {
                ok = read_held(lv, key == "toggled" ? Hold::Toggle : Hold::Repeat, s);
                expect = "controls' names (not a stick's directions) separated by commas";
            } else {
                uint32_t c = 0;
                while (c < kControlCount && key != control_name(Control(c))) ++c;
                known = c < kControlCount || key == "walk" || key == "fight";
                expect = "key names separated by commas, any quotes closed";
                ok = known && read_keys(v, c < kControlCount ? s.keys[c] : key == "walk" ? s.walk_keys : s.fight_keys);
            }
        } else if (section == "controller" || !kind.empty()) {
            uint32_t c = 0;
            Control from = kControlCount;
            while (c < kControlCount && key != control_name(Control(c))) ++c;
            known = c < kControlCount;
            expect = "a control's name (as on the left), paddle1-4, touchpad, misc or none";
            ok = known && read_input(lv, &from);
            // (A kind's section is there from its first line on: what it doesn't name is at the default.)
            PadMap& pad = kind.empty() ? s.pad : s.own_pads.try_emplace(kind, default_pad_map()).first->second;
            if (ok) pad[c] = from;
        } else if (section == "comfort") {
            if (key == "game_speed") ok = number(50, 100, &s.game_speed);
            else if (key == "damage_taken") ok = number(0, 100, &s.damage_taken);
            else if (key == "defeat_help") ok = number(0, 50, &s.defeat_help);
            else if (key == "damage_dealt") ok = number(100, 300, &s.damage_dealt);
            else if (key == "reaper_time") ok = number(100, 1000, &s.reaper_time);
            else if (key == "message_time") ok = number(100, 400, &s.message_time);
            else if (key == "button_scene_time") ok = number(100, 400, &s.button_time);
            else if (key == "button_scene_penalty") ok = flag(&s.button_penalty);
            else if (key == "button_scene_auto") ok = flag(&s.button_auto);
            else if (key == "button_scene_fail") ok = flag(&s.button_fail);
            else if (key == "hold_to_shake") ok = flag(&s.hold_to_shake);
            else if (key == "camera_shake") ok = number(0, 100, &s.camera_shake);
            else if (key == "camera_turn_speed") ok = number(25, 200, &s.camera_turn_speed);
            else if (key == "camera_follow") ok = number(0, 100, &s.camera_follow);
            else if (key == "camera_distance") ok = number(75, 150, &s.camera_distance);
            else if (key == "camera_height") ok = number(75, 200, &s.camera_height);
            else if (key == "steady_lights") ok = flag(&s.steady_lights);
            else if (key == "scare_flash") ok = flag(&s.scare_flash);
            else if (key == "show_health") ok = flag(&s.show_health);
            else if (key == "show_hud") ok = flag(&s.show_hud);
            else if (key == "mark_ghouls") ok = flag(&s.mark_ghouls);
            else if (key == "room_rules") ok = flag(&s.room_rules);
            else if (key == "ghoul_health") {
                if (lv == "off") s.ghoul_health = Settings::GhoulHealth::Off;
                else if (lv == "hurt") s.ghoul_health = Settings::GhoulHealth::Hurt;
                else if (lv == "always") s.ghoul_health = Settings::GhoulHealth::Always;
                else ok = false;
            }
            else if (key == "show_way") {
                expect = "off, stuck or always";
                if (lv == "off") s.show_way = Settings::ShowWay::Off;
                else if (lv == "stuck") s.show_way = Settings::ShowWay::Stuck;
                else if (lv == "always") s.show_way = Settings::ShowWay::Always;
                else ok = false;
            }
            else if (key == "show_book") ok = flag(&s.show_book);
            else if (key == "fight_auto") ok = flag(&s.fight_auto);
            else if (key == "play_as_amber") ok = flag(&s.play_as_amber);
            else if (key == "other_ghouls") ok = flag(&s.other_ghouls);
            else if (key == "mansion") ok = number(1, 999, &s.mansion);
            else if (key == "show_sounds") ok = flag(&s.show_sounds);
            else if (key == "name_sounds") ok = flag(&s.name_sounds);
            else if (key == "rumble_sounds") ok = flag(&s.rumble_sounds);
            else if (key == "read_menu") ok = flag(&s.read_menu);
            else if (key == "read_messages") ok = flag(&s.read_messages);
            else if (key == "reading_speed") ok = number(50, 300, &s.reading_speed);
            else if (key == "skip_cutscenes") ok = flag(&s.skip_cutscenes);
            else if (key == "fast_cutscenes") ok = flag(&s.fast_cutscenes);
            else if (key == "quick_transitions") ok = flag(&s.quick_transitions);
            else if (key == "skip_intro") ok = flag(&s.skip_intro);
            else if (key == "scene_clock") ok = flag(&s.scene_clock);
            else if (key == "run_clock") ok = flag(&s.run_clock);
            else if (key == "medal_in_reach") ok = flag(&s.medal_in_reach);
            else if (key == "goals") ok = flag(&s.goals);
            else ok = known = false;
        } else if (section == "sound") {
            if (key == "volume") ok = number(0, 200, &s.volume);
            else if (key == "music_volume") ok = number(0, 100, &s.music_volume);
            else if (key == "effects_volume") {
                ok = number(0, 100, &s.effects_volume);
                if (ok && !speech_read) s.speech_volume = s.effects_volume;  // (one setting for both, before)
            }
            else if (key == "speech_volume") {
                ok = number(0, 100, &s.speech_volume);
                speech_read |= ok;
            }
            else if (key == "movie_volume") ok = number(0, 100, &s.movie_volume);
            else if (key == "balance") {
                const bool left = !v.empty() && v[0] == '-';
                uint32_t amount = 0;
                ok = read_uint(left ? v.substr(1) : v, 0, 100, &amount);
                if (ok) s.balance = left ? -int32_t(amount) : int32_t(amount);
                expect = "-100 to 100";
            }
            else if (key == "mono") ok = flag(&s.mono);
            else if (key == "night_mode") ok = flag(&s.night_mode);
            else if (key == "headphones") ok = flag(&s.headphones);
            else if (key == "delay") ok = number(20, 200, &s.sound_delay);
            else if (key == "mute_unfocused") ok = flag(&s.mute_unfocused);
            else if (key == "muted") ok = flag(&s.muted);
            else if (key == "mute_key") ok = read_string(v, s.mute_key);
            else if (key == "mute_button") s.mute_button = lv, ok = true;
            else if (key == "channels") {
                // Read aside: a value refused (4, say) leaves the setting as it was, as the warning says.
                uint32_t ch = 0;
                ok = read_uint(v, 0, 6, &ch) && (ch == 0 || ch == 2 || ch == 6);
                if (ok) s.channels = ch;
                expect = "0, 2 or 6";
            } else if (key == "device") {
                ok = read_string(v, s.sound_device);
                expect = "a device's name, any quotes closed";
            }
            else ok = known = false;
        } else if (section == "console") {
            if (key == "language") {
                uint32_t lang = 0;
                ok = read_uint(v, 1, 8, &lang);
                if (ok) s.language = lang;
                expect = "1 to 8";
            }
            else if (key == "widescreen") ok = flag(&widescreen);
            else ok = known = false;
        } else if (section == "saves") {
            if (key == "backup") ok = flag(&s.backup_saves);
            else if (key == "folder") {
                ok = read_path(v, s.backup_folder);
                expect = "a folder, any quotes closed";
            }
            else ok = known = false;
        } else if (section == "mods") {
            if (key == "use") {
                ok = read_names(v, s.mods);
                expect = "names separated by commas, any quotes closed";
            }
            else ok = known = false;
        } else {
            ok = known = false;
        }
        if (ok) continue;
        // A name this version doesn't know, in a section: kept to be written
        // back as it is (a newer version's setting lost nothing by a save
        // here). A value that can't be read is a known setting's: written
        // back with the setting's value in effect.
        if (!known && !section.empty()) s.unknown.emplace_back(section, line);
        // Said so a hand edit can be put right: a name no section has, or a
        // section no file has, or the values the setting takes.
        if (!known && section.empty()) warn("\"" + line + "\" is before any [section]");
        else if (!known && !known_section(section))
            warn("[" + section + "] isn't a section of this file, so \"" + line + "\" isn't read");
        else if (!known) warn("\"" + key + "\" isn't a setting in [" + section + "]");
        else warn("can't read \"" + line + "\"" + (expect.empty() ? std::string() : ": " + expect + " expected"));
    }
    if (!widescreen && !aspect_given) s.aspect_w = 4, s.aspect_h = 3;
    s.fsr3 = fsr3_on ? fsr3_mode : Settings::Fsr3::Off;
    return s;
}

std::filesystem::path settings_file(const std::filesystem::path& folder) { return folder / "ghoulies.ini"; }

// The text of each settings file as last read or written here: what is found
// there instead later was written by someone else (save_settings).
static std::map<std::filesystem::path, std::string>& last_seen() {
    static std::map<std::filesystem::path, std::string>& texts = *new std::map<std::filesystem::path, std::string>;  // (the file thread may use it as the process ends)
    return texts;
}

// Zeros in it, or nothing at all: no edit makes the one and hardly any the
// other; a power cut before the bytes reached the disk makes both.
static bool damaged_text(const std::string& text) {
    const std::string plain = normalized_text(text);
    return plain.find('\0') != std::string::npos || trim(plain).empty();
}

// The settings file read, once more and more for up to half a second while it
// is there and can't be: on Windows a virus scanner or a sync client opens a
// file for a moment without sharing it, and the whole run had the defaults.
static bool read_when_free(const std::filesystem::path& path, std::string& text) {
#if defined(_WIN32)
    constexpr int kTries = 50;
#else
    constexpr int kTries = 1;  // (nothing holds a file from its readers)
#endif
    for (int tries = 1;; ++tries) {
        if (read_file(path, text)) return true;
        std::error_code ec;
        if (tries >= kTries || !std::filesystem::is_regular_file(path, ec)) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
}

Settings load_settings(const std::filesystem::path& folder) {
    const std::filesystem::path path = settings_file(folder);
    std::string text;
    if (!read_when_free(path, text)) {
        Settings defaults = default_settings();
        std::error_code ec;
        // Check the entry itself, including dangling links.
        const auto status = std::filesystem::symlink_status(path, ec);
        if (status.type() == std::filesystem::file_type::not_found) {
            std::filesystem::create_directories(folder, ec);
            if (text = settings_text(defaults); !ec && atomic_create(path, text)) {
                last_seen()[path] = text;
                defaults.first_start = true;
                return defaults;
            }
        }
        // Another process may have published its settings while this one started.
        if (!read_file(path, text)) {
            Settings unread = defaults;
            unread.unread = std::filesystem::symlink_status(path, ec).type() != std::filesystem::file_type::not_found;
            std::printf("qilin_run: can't read or initialize the settings in ghoulies.ini; using defaults%s\n",
                        unread.unread ? " (the file is left as it is: changes made in this run aren't saved to it)" : "");
            return unread;
        }
    }
    last_seen()[path] = text;
    // Damaged, every setting was at its default, the keys and buttons too:
    // the file as it was at the last good start instead.
    bool restored = false;
    std::filesystem::path good = path;
    good += ".last";
    const bool damaged = damaged_text(text);
    if (std::string last; damaged && read_file(good, last) && !damaged_text(last)) {
        restored = true;
        // (A second damaged file took the first one's place, with what could still be read in it.)
        const std::filesystem::path aside = keep_aside(path, ".damaged", text);
        std::printf("qilin_run: ghoulies.ini was damaged%s; the settings of the last start are used\n",
                    aside.empty() ? "" : (" (kept as " + qilin::utf8_path(aside.filename()) + ")").c_str());
        text = last;
        if (atomic_write(path, text)) last_seen()[path] = text;
    }
    std::vector<std::string> warnings;
    Settings s = parse_settings(text, warnings);
    s.restored = restored;
    // (By its name in the log, not its path, which has the account's name: the data folder is said there too.)
    for (const std::string& w : warnings) std::printf("qilin_run: ghoulies.ini, %s\n", w.c_str());
    for (const std::string& k : shared_keys(s)) std::printf("qilin_run: ghoulies.ini: the keyboard's %s\n", k.c_str());
    // A line whose value couldn't be read (a hand edit such as `vsync = of`)
    // is written back with the setting's default when the menu next saves:
    // the file as it was is kept beside it, so the edit isn't lost. Lines of
    // a newer version lose nothing (Settings::unknown): with one in the
    // file, every start put the file as saved since over the kept edit.
    if (warnings.size() > s.unknown.size()) {
        s.lines_refused = uint32_t(warnings.size() - s.unknown.size());
        if (const std::filesystem::path backup = keep_aside(path, ".bak", text); !backup.empty())
            std::printf("qilin_run: the settings file as it was is kept in %s\n", qilin::utf8_path(backup.filename()).c_str());
    } else if (std::string last; !damaged && (!read_file(good, last) || last != text)) {
        atomic_write(good, text);
    }
    return s;
}

static bool write_settings(const std::filesystem::path& folder, const Settings& s) {
    // The defaults in place of a file that couldn't be read: written, they
    // replaced the player's settings (the menu saves as it closes, F3 and
    // F11 at once).
    if (s.unread) return false;
    const std::string text = settings_text(s);
    if (std::string there; read_file(settings_file(folder), there)) {
        // Nothing changed: not written again each time the menu closes (a
        // synced folder sent it anew, and a write-protected file was
        // announced as unsaved with nothing to save).
        if (there == text) return true;
        // Changed by someone else since: a player editing the file with the
        // game open lost the edit, without a word, to the next F3 or visit
        // to the menu.
        if (const auto seen = last_seen().find(settings_file(folder)); seen != last_seen().end() && seen->second != there) {
            std::filesystem::path edited = settings_file(folder);
            edited += ".edited";
            if (atomic_write(edited, there))
                std::printf("qilin_run: the settings file was changed while the game ran; it is kept as %s\n", qilin::utf8_path(edited.filename()).c_str());
        }
    }
    std::error_code ec;
    std::filesystem::create_directories(folder, ec);
    if (ec) return false;
    // A settings file that is a link (to a copy kept in a synced or shared
    // folder) is written where it points: replacing the link itself with a
    // file cut the player's copy off without a word.
    std::filesystem::path path = settings_file(folder);
    if (std::filesystem::is_symlink(std::filesystem::symlink_status(path, ec)) && !ec) {
        const std::filesystem::path target = std::filesystem::canonical(path, ec);
        if (!ec) path = target;
    }
    if (!atomic_write(path, text)) return false;
    last_seen()[settings_file(folder)] = text;
    return true;
}

static std::atomic<bool> g_save_failed{false};
void finish_settings_writes() { file_writes().wait(std::chrono::seconds(10)); }
bool save_settings(const std::filesystem::path& folder, const Settings& s) {
    finish_settings_writes();  // (an older one never lands after this)
    return write_settings(folder, s);
}
void save_settings_later(const std::filesystem::path& folder, const Settings& s) {
    static const int at_exit = std::atexit(finish_settings_writes);
    (void)at_exit;
    file_writes().post([folder, s]() -> std::string {
        if (!write_settings(folder, s)) g_save_failed = true;
        return {};
    }, kSettingsFileSlot);
}
bool settings_save_failed() { return g_save_failed.exchange(false); }

std::optional<Settings> take_edited_settings(const std::filesystem::path& folder, const Settings& now) {
    finish_settings_writes();
    const std::filesystem::path path = settings_file(folder);
    const auto seen = last_seen().find(path);
    std::string text;
    if (now.unread || seen == last_seen().end() || !read_file(path, text) || text == seen->second || damaged_text(text)) return {};
    std::vector<std::string> warnings;
    Settings s = parse_settings(text, warnings);
    for (const std::string& w : warnings) std::printf("qilin_run: ghoulies.ini, changed while the game runs, %s\n", w.c_str());
    keep_run(s, now);
    s.lines_refused = uint32_t(warnings.size() - std::min(warnings.size(), s.unknown.size()));
    if (s.lines_refused) {  // (kept as it was, as at the start: the next save writes over what couldn't be read)
        std::filesystem::path backup = path;
        backup += ".bak";
        atomic_write(backup, text);
    }
    seen->second = text;
    if (now.enhanced_display) set_original_display(s, true);
    return s;
}

std::filesystem::path profile_file(const std::filesystem::path& folder, uint32_t profile) {
    return folder / ("ghoulies-" + std::to_string(profile) + ".ini");
}
bool save_profile(const std::filesystem::path& folder, uint32_t profile, const Settings& s) {
    return profile >= 1 && profile <= kProfiles && atomic_write(profile_file(folder, profile), settings_text(s));
}
std::optional<Settings> load_profile(const std::filesystem::path& folder, uint32_t profile, const Settings& now) {
    std::string text;
    if (profile < 1 || profile > kProfiles || !read_file(profile_file(folder, profile), text)) return {};
    std::vector<std::string> warnings;
    Settings s = parse_settings(text, warnings);
    for (const std::string& w : warnings)
        std::printf("qilin_run: %s, %s\n", qilin::utf8_path(profile_file(folder, profile).filename()).c_str(), w.c_str());
    keep_run(s, now);
    // This computer's own, not the profile's: another's folder or graphics card may not be there.
    s.graphics_card = now.graphics_card;
    s.backup_saves = now.backup_saves, s.backup_folder = now.backup_folder, s.mods = now.mods;
    return s;
}

}  // namespace qilin::platform
