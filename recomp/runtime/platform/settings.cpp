#include "../path.hpp"
#include "settings.hpp"
#include "file_store.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string_view>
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
bool known_section(std::string_view s) {
    return s == "display" || s == "controls" || s == "controller" || s == "sound" || s == "console";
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

const char* pad_input_label(Control input) {
    if (input == kCtlBlack) return "Right shoulder";
    if (input == kCtlWhite) return "Left shoulder";
    return input < kControlCount ? control_label(input) : "None";
}

void default_keys(Settings& s) {
    for (uint32_t c = 0; c < kControlCount; ++c) s.keys[c] = info(Control(c)).keys;
}
void default_pad(Settings& s) { s.pad = default_pad_map(); }

float aspect_ratio(const Settings& s, float screen) {
    return s.aspect_w && s.aspect_h ? float(s.aspect_w) / float(s.aspect_h) : screen;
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

void set_original_display(Settings& s, bool original) {
    if (original == bool(s.enhanced_display)) return;
    if (original) {
        s.enhanced_display = std::make_shared<Settings>(s);
        s.smooth = false;
        s.fsr = false;
        s.smaa = false;
        s.fsr3 = Settings::Fsr3::Off;
        s.fsr3_fg = false;
        s.look = Settings::Look::Plain;
        s.frame_rate = Settings::FrameRate::Original;
        s.anisotropy = 1;
        s.draw_distance = 1;
        console_shadows(s);
        s.texture_packs = false;
        s.aspect_w = 4;
        s.aspect_h = 3;
        s.resolution = 1;
        s.hud_placement = Settings::HudPlacement::Original;
        return;
    }
    const auto enhanced = std::move(s.enhanced_display);
    s.smooth = enhanced->smooth;
    s.fsr = enhanced->fsr;
    s.smaa = enhanced->smaa;
    s.fsr3 = enhanced->fsr3;
    s.fsr3_fg = enhanced->fsr3_fg;
    s.look = enhanced->look;
    s.frame_rate = enhanced->frame_rate;
    s.anisotropy = enhanced->anisotropy;
    s.draw_distance = enhanced->draw_distance;
    shadow_settings(s) = shadow_settings(*enhanced);
    s.texture_packs = enhanced->texture_packs;
    s.aspect_w = enhanced->aspect_w;
    s.aspect_h = enhanced->aspect_h;
    s.resolution = enhanced->resolution;
    s.hud_placement = enhanced->hud_placement;
}

std::string settings_text(const Settings& s) {
    if (s.enhanced_display) {
        Settings saved = s;
        set_original_display(saved, false);
        return settings_text(saved);
    }
    std::ostringstream o;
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
         "# on: at the display's refresh, no tearing; off: the lowest latency.\n"
         "vsync = " << on(s.vsync) << "\n"
         "# Frames per second: original (30, as the console), 60, display (the\n"
         "# screen's refresh rate), or unlimited (capped at the refresh rate with vsync).\n"
         "frame_rate = " << (s.frame_rate == Settings::FrameRate::Original ? "original"
                             : s.frame_rate == Settings::FrameRate::Sixty  ? "60"
                             : s.frame_rate == Settings::FrameRate::Display ? "display"
                                                                            : "unlimited") << "\n"
         "# on: with vsync, at most one frame waiting for the screen (the least lag).\n"
         "low_latency = " << on(s.low_latency) << "\n"
         "# on: the frame rate counter, top left (F3 switches it).\n"
         "performance_overlay = " << on(s.performance_overlay) << "\n"
         "# Texture filtering: 1 (the console's), 2, 4, 8 or 16.\n"
         "anisotropy = " << s.anisotropy << "\n"
         "# draw_distance: 1 (original), 2, 4, 8 or 16.\n"
         "draw_distance = " << s.draw_distance << "\n"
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
         "# texture_packs: PNG files named <width>x<height>_<hash>.png in\n"
         "# textures/load in the data folder (or in folders in it) are drawn in\n"
         "# their textures' place, at any size. dump_textures: every texture drawn\n"
         "# is saved there, so named, to textures/dump, once.\n"
         "texture_packs = " << on(s.texture_packs) << "\n"
         "dump_textures = " << on(s.dump_textures) << "\n"
         "# The picture's shape, width:height: auto (the screen's own), 4:3 (the\n"
         "# original), 16:10, 16:9, 64:27 (21:9), 32:9, or any other from 4:3 to 4:1.\n"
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
         "# The HUD's corners: original (where the game puts them) or custom (moved,\n"
         "# their size kept, to the insets below: 0-25 percent of the picture from\n"
         "# its edges, 0 against them).\n"
         "hud_placement = " << (s.hud_placement == Settings::HudPlacement::Custom ? "custom" : "original") << "\n"
         "hud_inset_x = " << s.hud_inset_x << "\n"
         "hud_inset_y = " << s.hud_inset_y << "\n"
         "# The settings menu's text size, 75-200 percent (as far as the window has room).\n"
         "menu_text_size = " << s.menu_text_size << "\n"
         "# on: the settings menu opens, and pauses the game, when another window\n"
         "# takes the focus.\n"
         "pause_unfocused = " << on(s.pause_unfocused) << "\n";
    kept("display");
    o << "\n[controls]\n"
         "# on: the settings menu opens, and pauses the game, when a controller is\n"
         "# disconnected (its battery flat, say).\n"
         "pause_controller_lost = " << on(s.pause_controller_lost) << "\n"
         "# The controllers' rumble: on or off.\n"
         "rumble = " << on(s.rumble) << "\n"
         "# The rumble's strength: 0-100 percent of what the game asks for.\n"
         "rumble_strength = " << s.rumble_strength << "\n"
         "# How much of each stick's travel from the centre reads as the centre,\n"
         "# 0-50 percent (the rest stretched over the whole range); 0: the game's own only.\n"
         "stick_deadzone = " << s.stick_deadzone << "\n"
         "# The keyboard's keys for each of the Xbox controller's controls (SDL's\n"
         "# names, several separated by commas; empty for none). A key on two\n"
         "# controls presses both.\n";
    for (uint32_t c = 0; c < kControlCount; ++c) {
        o << control_name(Control(c)) << " = ";
        for (size_t k = 0; k < s.keys[c].size(); ++k) o << (k ? ", " : "") << write_string(s.keys[c][k]);
        o << "\n";
    }
    kept("controls");
    o << "\n[controller]\n"
         "# Which of a controller's own buttons, triggers or stick directions each\n"
         "# control reads: named as the control it is by default (black is the right\n"
         "# shoulder button, white the left), or none.\n";
    for (uint32_t c = 0; c < kControlCount; ++c)
        o << control_name(Control(c)) << " = " << (s.pad[c] < kControlCount ? control_name(s.pad[c]) : "none") << "\n";
    kept("controller");
    o << "\n[sound]\n"
         "# 0-100.\n"
         "volume = " << s.volume << "\n"
         "# Silent while another window has the focus: on or off.\n"
         "mute_unfocused = " << on(s.mute_unfocused) << "\n"
         "# 0: the device's own (5.1 where it has six speakers), 2: stereo, 6: 5.1.\n"
         "channels = " << s.channels << "\n"
         "# The playback device, by its name as the settings menu lists it; empty: the\n"
         "# system's default, followed when that changes.\n"
         "device = " << write_string(s.sound_device) << "\n";
    kept("sound");
    o << "\n[console]\n"
         "# The Xbox's language: 1 English, 2 Japanese, 3 German, 4 French,\n"
         "# 5 Spanish, 6 Italian, 7 Korean, 8 Chinese. Options depend on the disc.\n"
         "# From the next start.\n"
         "language = " << s.language << "\n";
    kept("console");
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

std::vector<std::string> shared_keys(const Settings& s) {
    std::vector<std::string> notes;
    for (uint32_t c = 0; c < kControlCount; ++c) {
        for (const std::string& key : s.keys[c]) {
            // Said once, at the key's first control: the others it's also on.
            bool earlier = false;
            for (uint32_t e = 0; e < c && !earlier; ++e)
                earlier = std::ranges::any_of(s.keys[e], [&](const std::string& k) { return same_key(k, key); });
            if (earlier) continue;
            std::vector<const char*> controls = {control_label(Control(c))};
            for (uint32_t other = c + 1; other < kControlCount; ++other)
                if (std::ranges::any_of(s.keys[other], [&](const std::string& k) { return same_key(k, key); }))
                    controls.push_back(control_label(Control(other)));
            if (controls.size() < 2) continue;
            std::string note = key + " presses " + (controls.size() == 2 ? "both " : "all of ") + controls[0];
            for (size_t k = 1; k < controls.size(); ++k) note += std::string(k + 1 == controls.size() ? " and " : ", ") + controls[k];
            notes.push_back(std::move(note));
        }
    }
    return notes;
}

Settings parse_settings(const std::string& text, std::vector<std::string>& warnings) {
    Settings s = default_settings();
    std::istringstream in(normalized_text(text));
    std::string line, section;
    bool aspect_given = false, widescreen = true;  // 0.36's [console] widescreen = off, without an aspect: 4:3
    bool fsr3_on = false;                          // antialiasing = fsr3, in fsr3_mode
    Settings::Fsr3 fsr3_mode = Settings::Fsr3::Native;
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
        // hand edit may have it); the keyboard keys and the sound device keep theirs.
        const std::string key = lower(trim(line.substr(0, eq)));
        std::string v = trim(line.substr(eq + 1));
        // "50 ; my note": a comment, where the value is a word or a number (a
        // key can be ';' itself, and a device's name can have one).
        if (section == "display" || section == "console" || section == "controller" || (section == "sound" && key != "device"))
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
            else if (key == "vsync") ok = flag(&s.vsync);
            else if (key == "frame_rate") {
                expect = "original, 60, display or unlimited";
                if (lv == "original" || lv == "30") s.frame_rate = Settings::FrameRate::Original;
                else if (lv == "60") s.frame_rate = Settings::FrameRate::Sixty;
                else if (lv == "display") s.frame_rate = Settings::FrameRate::Display;
                else if (lv == "unlimited") s.frame_rate = Settings::FrameRate::Unlimited;
                else ok = false;
            } else if (key == "low_latency") ok = flag(&s.low_latency);
            else if (key == "performance_overlay") ok = flag(&s.performance_overlay);
            else if (key == "anisotropy") ok = number(1, 16, &s.anisotropy);
            else if (key == "draw_distance") {
                ok = read_multiple(v, 16, &s.draw_distance);
                expect = "1, 2, 4, 8 or 16";  // (3 was refused with "1-16 expected")
            }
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
            else if (key == "texture_packs") ok = flag(&s.texture_packs);
            else if (key == "dump_textures") ok = flag(&s.dump_textures);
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
            else if (key == "menu_text_size") ok = number(75, 200, &s.menu_text_size);
            else if (key == "pause_unfocused") ok = flag(&s.pause_unfocused);
            else if (key == "resolution") {
                ok = lv == "auto" ? (s.resolution = 0, true) : number(1, 4, &s.resolution);
                expect = "auto or 1-4";
            } else ok = known = false;
        } else if (section == "controls") {
            if (key == "pause_controller_lost") {
                ok = flag(&s.pause_controller_lost);
            } else if (key == "rumble") {
                ok = flag(&s.rumble);
            } else if (key == "rumble_strength") {
                ok = number(0, 100, &s.rumble_strength);
            } else if (key == "stick_deadzone") {
                ok = number(0, 50, &s.stick_deadzone);
            } else {
                uint32_t c = 0;
                while (c < kControlCount && key != control_name(Control(c))) ++c;
                if (c == kControlCount) {
                    ok = known = false;
                } else {
                    expect = "key names separated by commas, any quotes closed";
                    std::vector<std::string> keys;
                    for (size_t start = 0; start < v.size();) {
                        const size_t size = separator(std::string_view(v).substr(start), ',');
                        std::string k;
                        if (!read_string(trim(v.substr(start, size)), k)) {
                            ok = false;
                            break;
                        }
                        if (!k.empty() && !key_reserved(k) &&
                            std::ranges::none_of(keys, [&](const std::string& existing) { return same_key(k, existing); }))
                            keys.push_back(std::move(k));
                        if (size == std::string::npos) break;
                        start += size + 1;
                    }
                    if (ok) s.keys[c] = std::move(keys);
                }
            }
        } else if (section == "controller") {
            uint32_t c = 0, from = 0;
            while (c < kControlCount && key != control_name(Control(c))) ++c;
            while (from < kControlCount && lv != control_name(Control(from))) ++from;
            known = c < kControlCount;
            expect = "a control's name (as on the left) or none";
            ok = known && (from < kControlCount || lv == "none");
            if (ok) s.pad[c] = Control(from);
        } else if (section == "sound") {
            if (key == "volume") ok = number(0, 100, &s.volume);
            else if (key == "mute_unfocused") ok = flag(&s.mute_unfocused);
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

Settings load_settings(const std::filesystem::path& folder) {
    const std::filesystem::path path = settings_file(folder);
    std::string text;
    if (!read_file(path, text)) {
        const Settings defaults = default_settings();
        std::error_code ec;
        // Check the entry itself, including dangling links.
        const auto status = std::filesystem::symlink_status(path, ec);
        if (status.type() == std::filesystem::file_type::not_found) {
            std::filesystem::create_directories(folder, ec);
            if (!ec && atomic_create(path, settings_text(defaults))) return defaults;
        }
        // Another process may have published its settings while this one started.
        if (!read_file(path, text)) {
            Settings unread = defaults;
            unread.unread = std::filesystem::symlink_status(path, ec).type() != std::filesystem::file_type::not_found;
            std::printf("qilin_run: can't read or initialize the settings at %s; using defaults%s\n", qilin::utf8_path(path).c_str(),
                        unread.unread ? " (the file is left as it is: changes made in this run aren't saved to it)" : "");
            return unread;
        }
    }
    std::vector<std::string> warnings;
    Settings s = parse_settings(text, warnings);
    for (const std::string& w : warnings) std::printf("qilin_run: %s, %s\n", qilin::utf8_path(path).c_str(), w.c_str());
    for (const std::string& k : shared_keys(s)) std::printf("qilin_run: %s: the keyboard's %s\n", qilin::utf8_path(path).c_str(), k.c_str());
    // A line whose value couldn't be read (a hand edit such as `vsync = of`)
    // is written back with the setting's default when the menu next saves:
    // the file as it was is kept beside it, so the edit isn't lost. Lines of
    // a newer version lose nothing (Settings::unknown): with one in the
    // file, every start put the file as saved since over the kept edit.
    if (warnings.size() > s.unknown.size()) {
        std::filesystem::path backup = path;
        backup += ".bak";
        if (atomic_write(backup, text))
            std::printf("qilin_run: the settings file as it was is kept in %s\n", qilin::utf8_path(backup).c_str());
    }
    return s;
}

bool save_settings(const std::filesystem::path& folder, const Settings& s) {
    // The defaults in place of a file that couldn't be read: written, they
    // replaced the player's settings (the menu saves as it closes, F3 and
    // F11 at once).
    if (s.unread) return false;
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
    return atomic_write(path, settings_text(s));
}

}  // namespace qilin::platform
