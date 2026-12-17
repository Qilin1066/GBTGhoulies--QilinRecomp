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
const char* on(bool b) { return b ? "on" : "off"; }
// "auto" (0:0), or W:H with both 1-10000.
bool read_aspect(const std::string& v, uint32_t* w, uint32_t* h) {
    if (v == "auto") return *w = 0, *h = 0, true;
    const size_t colon = v.find(':');
    uint32_t a = 0, b = 0;
    if (colon == std::string::npos || !read_uint(trim(v.substr(0, colon)), 1, 10000, &a) ||
        !read_uint(trim(v.substr(colon + 1)), 1, 10000, &b))
        return false;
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
         "hud_inset_y = " << s.hud_inset_y << "\n\n";
    o << "[controls]\n"
         "# Controllers use the Xbox controller's layout. These are the keyboard's\n"
         "# keys (SDL's names, several separated by commas; empty for none).\n"
         "rumble = " << on(s.rumble) << "\n"
         "# The rumble's strength: 0-100 percent of what the game asks for.\n"
         "rumble_strength = " << s.rumble_strength << "\n"
         "# How much of each stick's travel from the centre reads as the centre,\n"
         "# 0-50 percent (the rest stretched over the whole range); 0: the game's own only.\n"
         "stick_deadzone = " << s.stick_deadzone << "\n";
    for (uint32_t c = 0; c < kControlCount; ++c) {
        o << control_name(Control(c)) << " = ";
        for (size_t k = 0; k < s.keys[c].size(); ++k) o << (k ? ", " : "") << write_string(s.keys[c][k]);
        o << "\n";
    }
    o << "\n[controller]\n"
         "# Which of a controller's own buttons, triggers or stick directions each\n"
         "# control reads: named as the control it is by default (black is the right\n"
         "# shoulder button, white the left), or none.\n";
    for (uint32_t c = 0; c < kControlCount; ++c)
        o << control_name(Control(c)) << " = " << (s.pad[c] < kControlCount ? control_name(s.pad[c]) : "none") << "\n";
    o << "\n[sound]\n"
         "# 0-100.\n"
         "volume = " << s.volume << "\n"
         "# Silent while another window has the focus: on or off.\n"
         "mute_unfocused = " << on(s.mute_unfocused) << "\n"
         "# 0: the device's own (5.1 where it has six speakers), 2: stereo, 6: 5.1. From the next start.\n"
         "channels = " << s.channels << "\n"
         "# The playback device, by its name as the settings menu lists it; empty: the\n"
         "# system's default, followed when that changes. From the next start.\n"
         "device = " << write_string(s.sound_device) << "\n\n";
    o << "[console]\n"
         "# The Xbox's language, which the game uses: 1 English, 3 German, 4 French,\n"
         "# 5 Spanish, 6 Italian. From the next start.\n"
         "language = " << s.language << "\n";
    return o.str();
}

Settings parse_settings(const std::string& text, std::vector<std::string>& warnings) {
    Settings s = default_settings();
    std::istringstream in(text.starts_with("\xef\xbb\xbf") ? text.substr(3) : text);
    std::string line, section;
    bool aspect_given = false, widescreen = true;  // 0.36's [console] widescreen = off, without an aspect: 4:3
    bool fsr3_on = false;                          // antialiasing = fsr3, in fsr3_mode
    Settings::Fsr3 fsr3_mode = Settings::Fsr3::Native;
    for (int n = 1; std::getline(in, line); ++n) {
        line = trim(line.substr(0, separator(line, '#')));
        if (line.empty()) continue;
        if (line.front() == '[' && line.back() == ']') {
            section = lower(trim(line.substr(1, line.size() - 2)));
            continue;
        }
        const size_t eq = line.find('=');
        auto warn = [&](const std::string& why) { warnings.push_back("line " + std::to_string(n) + ": " + why + " (ignored)"); };
        if (eq == std::string::npos) {
            warn("not a setting");
            continue;
        }
        // Names and words are read whatever their case ("VSync = On", as a
        // hand edit may have it); the keyboard keys and the sound device keep theirs.
        const std::string key = lower(trim(line.substr(0, eq))), v = trim(line.substr(eq + 1)), lv = lower(v);
        bool ok = true;
        if (section == "display") {
            if (key == "fullscreen") ok = read_bool(lv, &s.fullscreen);
            else if (key == "scaling") {
                if (lv == "integer") s.scaling = Settings::Scaling::Integer;
                else if (lv == "fit") s.scaling = Settings::Scaling::Fit;
                else if (lv == "stretch") s.scaling = Settings::Scaling::Stretch;
                else ok = false;
            } else if (key == "smooth") ok = read_bool(lv, &s.smooth);
            else if (key == "fsr") ok = read_bool(lv, &s.fsr);
            else if (key == "sharpness") ok = read_uint(v, 0, 100, &s.sharpness);
            else if (key == "antialiasing") {
                ok = lv == "smaa" || lv == "off" || lv == "fsr3";
                if (ok) s.smaa = lv == "smaa", fsr3_on = lv == "fsr3";
            } else if (key == "fsr3_frame_generation") {
                ok = read_bool(lv, &s.fsr3_fg);
            } else if (key == "fsr3_mode") {
                ok = true;
                if (lv == "native") fsr3_mode = Settings::Fsr3::Native;
                else if (lv == "quality") fsr3_mode = Settings::Fsr3::Quality;
                else if (lv == "balanced") fsr3_mode = Settings::Fsr3::Balanced;
                else if (lv == "performance") fsr3_mode = Settings::Fsr3::Performance;
                else ok = false;
            }
            else if (key == "look") {
                if (lv == "plain") s.look = Settings::Look::Plain;
                else if (lv == "crt") s.look = Settings::Look::Crt;
                else ok = false;
            } else if (key == "scanlines") ok = read_uint(v, 0, 100, &s.scanlines);
            else if (key == "mask") ok = read_uint(v, 0, 100, &s.mask);
            else if (key == "vsync") ok = read_bool(lv, &s.vsync);
            else if (key == "frame_rate") {
                if (lv == "original" || lv == "30") s.frame_rate = Settings::FrameRate::Original;
                else if (lv == "60") s.frame_rate = Settings::FrameRate::Sixty;
                else if (lv == "display") s.frame_rate = Settings::FrameRate::Display;
                else if (lv == "unlimited") s.frame_rate = Settings::FrameRate::Unlimited;
                else ok = false;
            } else if (key == "low_latency") ok = read_bool(lv, &s.low_latency);
            else if (key == "performance_overlay") ok = read_bool(lv, &s.performance_overlay);
            else if (key == "anisotropy") ok = read_uint(v, 1, 16, &s.anisotropy);
            else if (key == "texture_packs") ok = read_bool(lv, &s.texture_packs);
            else if (key == "dump_textures") ok = read_bool(lv, &s.dump_textures);
            else if (key == "aspect") ok = aspect_given = read_aspect(lv, &s.aspect_w, &s.aspect_h);
            else if (key == "hud") {
                if (lv == "edges") s.hud = Settings::Hud::Edges;
                else if (lv == "middle") s.hud = Settings::Hud::Middle;
                else if (lv == "stretched") s.hud = Settings::Hud::Stretched;
                else ok = false;
            } else if (key == "hud_placement") {
                if (lv == "original") s.hud_placement = Settings::HudPlacement::Original;
                else if (lv == "custom") s.hud_placement = Settings::HudPlacement::Custom;
                else ok = false;
            } else if (key == "hud_inset_x") ok = read_uint(v, 0, 25, &s.hud_inset_x);
            else if (key == "hud_inset_y") ok = read_uint(v, 0, 25, &s.hud_inset_y);
            else if (key == "resolution") ok = lv == "auto" ? (s.resolution = 0, true) : read_uint(v, 1, 4, &s.resolution);
            else ok = false;
        } else if (section == "controls") {
            if (key == "rumble") {
                ok = read_bool(lv, &s.rumble);
            } else if (key == "rumble_strength") {
                ok = read_uint(v, 0, 100, &s.rumble_strength);
            } else if (key == "stick_deadzone") {
                ok = read_uint(v, 0, 50, &s.stick_deadzone);
            } else {
                uint32_t c = 0;
                while (c < kControlCount && key != control_name(Control(c))) ++c;
                if (c == kControlCount) {
                    ok = false;
                } else {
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
            ok = c < kControlCount && (from < kControlCount || lv == "none");
            if (ok) s.pad[c] = Control(from);
        } else if (section == "sound") {
            if (key == "volume") ok = read_uint(v, 0, 100, &s.volume);
            else if (key == "mute_unfocused") ok = read_bool(lv, &s.mute_unfocused);
            else if (key == "channels") {
                // Read aside: a value refused (4, say) leaves the setting as it was, as the warning says.
                uint32_t ch = 0;
                ok = read_uint(v, 0, 6, &ch) && (ch == 0 || ch == 2 || ch == 6);
                if (ok) s.channels = ch;
            } else if (key == "device") {
                ok = read_string(v, s.sound_device);
            }
            else ok = false;
        } else if (section == "console") {
            if (key == "language") {
                uint32_t lang = 0;
                ok = read_uint(v, 1, 6, &lang) && lang != 2;  // 2 Japanese: not on this disc
                if (ok) s.language = lang;
            }
            else if (key == "widescreen") ok = read_bool(lv, &widescreen);
            else ok = false;
        } else {
            ok = false;
        }
        if (!ok) warn("can't read \"" + line + "\"");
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
            std::printf("qilin_run: can't read or initialize the settings at %s; using defaults\n",
                        qilin::utf8_path(path).c_str());
            return defaults;
        }
    }
    std::vector<std::string> warnings;
    Settings s = parse_settings(text, warnings);
    for (const std::string& w : warnings) std::printf("qilin_run: %s, %s\n", qilin::utf8_path(path).c_str(), w.c_str());
    return s;
}

bool save_settings(const std::filesystem::path& folder, const Settings& s) {
    std::error_code ec;
    std::filesystem::create_directories(folder, ec);
    if (ec) return false;
    return atomic_write(settings_file(folder), settings_text(s));
}

}  // namespace qilin::platform
