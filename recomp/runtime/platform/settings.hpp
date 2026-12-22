// The settings file: ghoulies.ini in the data folder, as the sister
// projects keep theirs (punchout.ini in PunchOutWii--QilinRecomp, apb.ini in
// ApbArcade--QilinRecomp): [display], [controls], [sound] and [console]
// sections, written with every key and comments the first time the game runs. The settings menu (F1 or Esc in the game)
// changes them and saves them back; the file can be edited by hand too. A
// line that can't be read is named in the log and left at its default.
#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace qilin::platform {

// The Xbox controller's controls the keyboard can press, in the menu's order.
enum Control : uint32_t {
    kCtlA, kCtlB, kCtlX, kCtlY, kCtlBlack, kCtlWhite, kCtlLeftTrigger, kCtlRightTrigger,
    kCtlStart, kCtlBack, kCtlUp, kCtlDown, kCtlLeft, kCtlRight,
    kCtlLeftStickUp, kCtlLeftStickDown, kCtlLeftStickLeft, kCtlLeftStickRight,
    kCtlRightStickUp, kCtlRightStickDown, kCtlRightStickLeft, kCtlRightStickRight,
    kCtlLeftThumb, kCtlRightThumb, kControlCount
};
const char* control_name(Control c);   // as the file names it: "left_stick_up"
const char* control_label(Control c);  // as the menu shows it: "Left stick up"
// Keys kept for the program: Escape and F1 (the menu), F3 (the frame times), F9 (a capture), F11 (full screen).
bool key_reserved(const std::string& sdl_key_name);

// A controller's own buttons, triggers and stick directions, named by the
// control each is by default (kCtlBlack: the right shoulder button, kCtlWhite
// the left; on any controller the face buttons by position, as the Xbox
// pad's); kControlCount is none.
using PadMap = std::array<Control, kControlCount>;
constexpr PadMap default_pad_map() {
    PadMap m{};
    for (uint32_t c = 0; c < kControlCount; ++c) m[c] = Control(c);
    return m;
}
const char* pad_input_label(Control input);  // as the menu shows it: "Right shoulder", "None"

struct Settings {
    std::shared_ptr<const Settings> enhanced_display;  // set only during Original comparison
    // [display]
    bool fullscreen = false;           // borderless, at the desktop's mode (F11 or Alt+Enter switch it)
    enum class Scaling : uint8_t { Integer, Fit, Stretch } scaling = Scaling::Fit;
    bool smooth = false;               // bilinear; off: sharp pixels
    bool fsr = false;                  // AMD FSR 1 where the picture is shown larger than it's drawn
    uint32_t sharpness = 80;           // FSR's sharpening, 0-100
    bool smaa = false;                 // SMAA 1x anti-aliasing
    // AMD FSR 3's temporal anti-aliasing and upscaling of the 3D scene (not
    // with smaa): drawn at the render resolution (Native) or smaller, by
    // 1.5 (Quality), 1.7 (Balanced) or 2 (Performance), and made whole.
    enum class Fsr3 { Off, Native, Quality, Balanced, Performance };
    Fsr3 fsr3 = Fsr3::Off;
    bool fsr3_fg = false;  // with FSR 3, its frame generation: a frame made between each two
    enum class Look : uint8_t { Plain, Crt } look = Look::Plain;
    uint32_t scanlines = 60;           // CRT: the gaps between raster lines, 0-100 (percent dark)
    uint32_t mask = 30;                // CRT: the phosphor stripes, 0-100
    bool vsync = true;                 // at the display's refresh, no tearing; off: the lowest latency
    // Frames per second: the console's 30, 60, the display's refresh rate
    // (the game's time step from the clock, not the console's vblanks), or
    // as many as the computer draws (capped at the refresh rate with vsync).
    enum class FrameRate : uint8_t { Original, Sixty, Display, Unlimited } frame_rate = FrameRate::Display;
    // With vsync, one frame at most waiting for the display (fewer swapchain
    // images): the least lag, a little less slack for a GPU near its limit.
    bool low_latency = true;
    // The frame rate counter, top left (F3 switches it): frames a second, the
    // 1% and 0.1% lows, the worst frame and a graph of the last four seconds.
    bool performance_overlay = false;
    uint32_t draw_distance = 1;  // camera far plane and frustum
    uint32_t anisotropy = 1;           // texture filtering: 1 (the console's), 2, 4, 8 or 16
    // The characters' projected shadows. As the console drew them: softness 0,
    // strength 100, distance 1, no fade, limit 5.
    uint32_t shadow_resolution = 0;    // the silhouettes' own scale, 1, 2, 4 or 8; 0: the render resolution's
    uint32_t shadow_softness = 0;      // the edges' blur, 0-100
    uint32_t shadow_strength = 100;    // how dark, 0-100 percent of the game's own
    uint32_t shadow_distance = 1;      // how far from the camera they are drawn: 1 (the game's 350 units), 2 or 4
    bool shadow_fade = true;           // faded out toward that distance instead of cut off at it
    uint32_t shadow_limit = 25;        // at most this many characters' at once, 5 (the console's) to 25
    bool shadow_waver = true;          // candles and fires make them waver
    // Texture packs (host/texture_packs.hpp): PNG files in textures/load in the
    // data folder drawn in their textures' place; every texture drawn saved to
    // textures/dump, once.
    bool texture_packs = true;
    bool dump_textures = false;
    // The picture's shape, width:height: 4:3 the original, wider ones show more
    // at the sides (up to 4:1); 0:0 is "auto", the screen's own shape.
    uint32_t aspect_w = 0, aspect_h = 0;
    // The render resolution, in multiples of the game's 480 lines (1-4; its
    // width follows the picture's shape); 0 is "auto", the window's size.
    uint32_t resolution = 0;
    // The HUD where the picture is wider than 4:3 (the game stretches it with
    // its frame): at the screen's edges, in the middle 4:3, or stretched.
    enum class Hud : uint8_t { Edges, Middle, Stretched } hud = Hud::Edges;
    // The HUD's corners: where the game puts them, or moved (without changing
    // their size) to the insets below from the screen's edges (0: against them).
    enum class HudPlacement : uint8_t { Original, Custom } hud_placement = HudPlacement::Original;
    uint32_t hud_inset_x = 0, hud_inset_y = 0;  // percentages of the framebuffer, 0-25
    // The settings menu's text (and the hint's and the frame times'), in
    // percent of the size the window gives it.
    uint32_t menu_text_size = 100;     // 75-200
    bool pause_unfocused = false;      // the settings menu opens, pausing the game, when another window takes the focus
    // [controls]
    bool pause_controller_lost = false;  // ... and when a controller is disconnected (its battery flat)
    bool rumble = true;
    uint32_t rumble_strength = 100;    // the motors at this percentage of what the game asks for, 0-100
    // How much of each stick's travel from the centre reads as the centre,
    // 0-50 percent, the rest stretched over the whole range; 0: the game's own only.
    uint32_t stick_deadzone = 0;
    std::vector<std::string> keys[kControlCount];  // SDL's key names ("Space", "W")
    // [controller]: the controller's input each control reads (by default its own).
    PadMap pad = default_pad_map();
    // [sound]
    uint32_t volume = 100;             // 0-100
    bool mute_unfocused = false;       // silent while another window has the focus
    uint32_t channels = 0;             // 0 the device's own (5.1 where it has six speakers), 2 stereo, 6 5.1
    std::string sound_device;          // the playback device by its name; empty: the system's default, followed when it changes
    // [console]: what the game reads as the Xbox's own settings
    uint32_t language = 1;             // XC_LANGUAGE, persisted in ghoulies.ini
    uint32_t language_mask = (1u << 1) | (1u << 3) | (1u << 4) | (1u << 5) | (1u << 6);
    bool supports_language(uint32_t value) const { return value < 32 && (language_mask & (1u << value)); }
    // Lines this version doesn't know (a setting a newer version wrote, or a
    // section of its own), by their section's name: written back as they
    // were, in their section, so saving here doesn't drop them.
    std::vector<std::pair<std::string, std::string>> unknown;
    // The file is there but couldn't be read (a cloud copy not downloaded,
    // held by another program, no permission): these are the defaults, and
    // save_settings won't write them over the player's own.
    bool unread = false;
};

// How many times smaller FSR 3 draws the scene in each mode (1 off and native).
inline float fsr3_ratio(Settings::Fsr3 f) {
    return f == Settings::Fsr3::Quality ? 1.5f : f == Settings::Fsr3::Balanced ? 1.7f : f == Settings::Fsr3::Performance ? 2.0f : 1.0f;
}
// The shape asked for: width over height, or `screen` (the screen's own) for auto.
float aspect_ratio(const Settings& s, float screen);
// The render resolution's scale across and down, for a picture `aspect` wide
// shown `shown_lines` high (auto rounds to the nearest whole multiple of 480).
void resolution_scale(const Settings& s, float aspect, uint32_t shown_lines, uint32_t* x, uint32_t* y);

Settings default_settings();
void default_keys(Settings& s);  // the keyboard's controls back to the defaults (docs/input.md)
void default_pad(Settings& s);   // the controller's back to its own layout

// The projected shadows' settings (shadow_*) as the console drew them, or
// back to the defaults; and whether they are the console's now.
void console_shadows(Settings& s);
void default_shadows(Settings& s);
bool shadows_are_console(const Settings& s);

// ghoulies.ini in `folder`: read it, or write the defaults there if it's missing.
Settings load_settings(const std::filesystem::path& folder);
// Write it back (through a temporary file, so a failure leaves the old one);
// false if it can't be written, or wasn't read (Settings::unread).
bool save_settings(const std::filesystem::path& folder, const Settings& s);
std::filesystem::path settings_file(const std::filesystem::path& folder);

// The text, and reading it (problems into `warnings`, one per line).
void set_original_display(Settings& s, bool original);
std::string settings_text(const Settings& s);
Settings parse_settings(const std::string& text, std::vector<std::string>& warnings);
// A key given to more than one control (a hand edit: the menu moves a key
// it's given), which presses them all: one line for each, for the log and
// the menu ("Return presses both A and Start"). Empty when there's none.
std::vector<std::string> shared_keys(const Settings& s);

}  // namespace qilin::platform
