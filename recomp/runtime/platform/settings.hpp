// The settings file: ghoulies.ini in the data folder, as the sister
// projects keep theirs (punchout.ini in PunchOutWii--QilinRecomp, apb.ini in
// ApbArcade--QilinRecomp): [display], [controls], [comfort], [sound] and [console]
// sections, written with every key and comments the first time the game runs. The settings menu (F1 or Esc in the game)
// changes them and saves them back; the file can be edited by hand too. A
// line that can't be read is named in the log and left at its default.
#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace qilin::platform {
// A text file of the player's as UTF-8: Notepad's "Unicode" (UTF-16, either order) converted, a UTF-8 mark dropped, every line ended by \n.
std::string normalized_text(const std::string& text);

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
// The mouse's buttons among the keys, which SDL's key names don't have:
// "Mouse Left" for SDL's button 1, and so on to 5; null for any other. The
// wheel's two ways, "Mouse Wheel Up" and "Mouse Wheel Down", are kWheelUp and
// kWheelDown: numbers no mouse's button has.
inline constexpr uint32_t kWheelUp = 29, kWheelDown = 30;
const char* mouse_button_name(uint32_t button);
uint32_t mouse_button_from_name(const std::string& name);  // 1-5 or the wheel's, in any case; 0: not one of them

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
// Buttons an Xbox controller doesn't have (a Steam Deck's or an Elite's
// paddles, a touchpad's click, the share or microphone button), which a
// control can be given; after kControlCount, which stays "none".
enum ExtraInput : uint32_t {
    kExtraPaddle1 = kControlCount + 1, kExtraPaddle2, kExtraPaddle3, kExtraPaddle4, kExtraTouchpad, kExtraMisc,
    kExtraMisc2, kExtraMisc3, kExtraMisc4, kExtraMisc5, kExtraMisc6, kPadInputCount  // (Flydigi's C and Z, a GameCube trigger's click)
};
const char* pad_input_label(Control input);  // as the menu shows it: "Right shoulder", "None"
const char* pad_input_name(Control input);   // as the file names it: "black", "paddle1", "none"

// How a control acts while its button is held: as it is; pressed once it
// stays on until pressed again; or pressed over and over.
enum class Hold : uint8_t { Normal, Toggle, Repeat };
constexpr bool can_hold(Control c) { return c < kCtlLeftStickUp || c == kCtlLeftThumb || c == kCtlRightThumb; }  // (not a stick's directions)

struct Settings {
    std::shared_ptr<const Settings> enhanced_display;  // set only during Original comparison
    std::shared_ptr<const Settings> before_mouse;      // what play_with_mouse puts back; not kept in the file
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
    // The picture's colours, in percent of the game's own (100: as it has them).
    uint32_t brightness = 100, contrast = 100, gamma = 100;  // 50-150, 50-150, 50-200
    uint32_t saturation = 100;                               // 0 (black and white) to 200
    // Effects the console's picture doesn't have, 0 (off) to 100: the shade
    // in corners and where things meet, and the glow around lights.
    uint32_t ambient_occlusion = 0, glow = 0;
    // The game's own textures made larger, their outlines sharp and their detail
    // brought out (host/sharp_textures.hpp): 0 (as they are) to 100 percent.
    uint32_t sharp_textures = 0;
    // The picture's own colours, soft and darker, beside one narrower than the
    // window (the storybook's pages, a 4:3 picture on a wide screen): how
    // bright, 0 (black, as the console has it) to 100.
    uint32_t beside = 0;
    // Colours that a kind of colour blindness confuses, moved apart.
    enum class ColourAid : uint8_t { Off, Protanopia, Deuteranopia, Tritanopia } colour_aid = ColourAid::Off;
    bool vsync = true;                 // at the display's refresh, no tearing; off: the lowest latency
    bool adaptive_vsync = false;       // with vsync, a late frame shown at once (it may tear), not a refresh later
    bool match_refresh = false;        // full screen at a multiple of 60 Hz where the desktop's isn't, for 30 and 60 frames a second
    bool exclusive_fullscreen = true;  // Windows: the driver may give a full-screen game the whole screen, past the desktop
    bool own_rotation = false;         // on a phone or tablet, frames drawn the way round its screen is built
    // Frames per second: the console's 30, 60, the display's refresh rate
    // (the game's time step from the clock, not the console's vblanks), or
    // as many as the computer draws (capped at the refresh rate with vsync).
    enum class FrameRate : uint8_t { Original, Sixty, Display, Unlimited } frame_rate = FrameRate::Display;
    // At most this many frames a second with the last two (30-500; 0: as many
    // as they give), and with any but the console's 30 while another window
    // has the focus (15-500; 0: as with it).
    uint32_t frame_limit = 0, unfocused_limit = 0;
    // The same (15-500; 0: none) while the computer runs on its battery. With
    // it on, the wait for a frame's time spins less there too (sched::spare_battery).
    uint32_t battery_limit = 0;
    // With vsync, one frame at most waiting for the display (fewer swapchain
    // images): the least lag, a little less slack for a GPU near its limit.
    bool low_latency = true;
    // The frame rate counter, top left (F3 switches it): frames a second, the
    // 1% and 0.1% lows, the worst frame and a graph of the last four seconds.
    bool performance_overlay = false;
    // The game waits for its last frame to be on its way before it looks at the
    // controls, where frames pile up before the display or the graphics card
    // (gfx/short_queue.hpp): less lag still, and less slack. low_latency holds
    // with it. Not with `original`.
    bool shortest_delay = false;
    // The graphics card that draws, by its name (gfx/card_choice.hpp), from the
    // next start; empty: the best one, which draws too where this one can't.
    std::string graphics_card;
    uint32_t draw_distance = 1;  // camera far plane and frustum
    uint32_t view_width = 100;   // percent of the game's own view in play, 100-150, on shapes other than 4:3 (host/aspect.cpp)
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
    // Texture packs (host/texture_packs.hpp): PNG and DDS files in textures/load
    // in the data folder drawn in their textures' place; every texture drawn
    // saved to textures/dump, once.
    bool texture_packs = true;
    bool dump_textures = false;
    uint32_t texture_pack_size = 0;    // replacements larger than this made smaller: 512 to 8192 texels a side; 0: any size
    // The picture's shape, width:height: 4:3 the original, wider ones show more
    // at the sides (up to 4:1); 0:0 is "auto", the screen's own shape.
    uint32_t aspect_w = 0, aspect_h = 0;
    // The render resolution, in multiples of the game's 480 lines (1-4; its
    // width follows the picture's shape); 0 is "auto", the window's size.
    uint32_t resolution = 0;
    // The HUD where the picture is wider than 4:3 (the game stretches it with
    // its frame): at the screen's edges, in the middle 4:3, or stretched.
    enum class Hud : uint8_t { Edges, Middle, Stretched } hud = Hud::Edges;
    // The HUD's corners: where the game puts them at its size, or moved to the
    // insets below from the screen's edges (0: against them), at the size below.
    enum class HudPlacement : uint8_t { Original, Custom } hud_placement = HudPlacement::Original;
    uint32_t hud_inset_x = 0, hud_inset_y = 0;  // percentages of the framebuffer, 0-25
    bool smooth_hud = false;                    // the HUD, text and pages enlarged by a finer filter than the console's
    uint32_t hud_size = 100;                    // percent of the game's size, 50-200
    // The settings menu's text (and the hint's and the frame times'), in
    // percent of the size the window gives it.
    uint32_t menu_text_size = 100;     // 75-200
    // The settings menu's language: 0 the game's own (`language` below, where
    // the menu has it), else an XC_LANGUAGE the menu has (1, 3, 4, 5 or 6).
    uint32_t menu_language = 0;
    bool menu_contrast = false;        // the menu white and yellow on solid black
    // The settings menu opens, pausing the game, when another window takes the
    // focus: on a phone by default, where that is a call, the notifications
    // pulled down or the way back from another app.
#if defined(__ANDROID__) || defined(QILIN_IOS)
    bool pause_unfocused = true;
#else
    bool pause_unfocused = false;
#endif
    // ... and when the computer slept, or its screen went dark: a fight went on
    // before anyone had taken up the controller again. (On a phone that is
    // the app out of the front, pause_unfocused's.)
    bool pause_asleep = true;
    // A phone or tablet that is too hot (phone.hpp): at most 30 frames a
    // second until it has cooled down.
    bool cool_when_hot = false;
    // [controls]
    bool pause_controller_lost = false;  // ... and when a controller is disconnected (its battery flat)
    // On an iPhone or iPad, the controller drawn on the screen: while no
    // controller or keyboard is connected, always, or never.
    enum class TouchShown : uint8_t { Auto, Always, Never } touch_controls = TouchShown::Auto;
    uint32_t touch_size = 100;           // 50-200 percent
    uint32_t touch_opacity = 50;         // 10-100 percent
    uint32_t touch_height = 35;          // 0-100: how far up a large screen's sides they stand
    bool pause_phone = true;             // ... and, on a phone, for a call and when the headphones are unplugged
    bool rumble = true;
    uint32_t rumble_strength = 100;    // the motors at this percentage of what the game asks for, 0-100
    // How much of each stick's travel from the centre reads as the centre,
    // 0-50 percent, the rest stretched over the whole range; 0: the game's own only.
    uint32_t stick_deadzone = 0;
    std::optional<uint32_t> right_stick_deadzone;  // the right stick's own (0-50); none: the same as above
    uint32_t stick_outer = 0;          // how much of the travel's far end reads as fully pushed, 0-30 percent (a worn stick)
    uint32_t stick_curve = 100;        // the response: 100 straight; more is finer near the centre, less quicker (50-200)
    uint32_t trigger_deadzone = 0;     // of a trigger's travel, 0-50 percent
    uint32_t trigger_full = 100;       // where a trigger reads as fully pressed, 10-100 percent of its travel
    bool mouse_stick = false;          // moving the mouse pushes the right stick
    uint32_t mouse_speed = 100;        // ... this readily, 10-400 percent
    bool mouse_camera = false;         // moving the mouse turns the game's camera by as much (host/comfort.cpp), in mouse_stick's place
    bool mouse_invert = false;         // ... the other way round
    bool mouse_menus = false;          // the mouse works the game's own menus, messages and book (Input::mouse_use)
    // The sticks start where the game's own dead zone ends (30% of each axis),
    // past at least 8% of their own: a small or slanting push counts as it is.
    bool stick_direct = false;
    bool shared_controllers = false;   // every controller plays as controller 1 (two people, or a hand on each)
    // Of several controllers the one whose button is pressed becomes controller 1
    // (who_plays.hpp), and the game sees that one alone. Off, or with frame_rate
    // = original: the console's four ports, and the game keeps the one that began.
    bool any_controller = true;
    bool dpad_walks = false;           // the direction pad pushes the left stick too (an arcade stick has none)
    // What only some controllers can do; as they are here, nothing.
    bool light_bar = false;            // controller 1's light shows Cooper's health
    uint32_t trigger_rumble = 0;       // 0-100 percent: the game's rumble in the triggers too (Xbox One and later)
    uint32_t trigger_resistance = 0;   // 0-100 percent: how hard a DualSense's triggers are to press
    Control stick_shift = kControlCount;  // the controller's input that makes its left stick the right one while held; kControlCount: none
    bool stick_shift_stays = false;       // ... from one press to the next instead
    // Help for hands that tremble, tire or can't hold on (steady_hands.hpp).
    Control stick_keep = kControlCount;   // the controller's input that keeps the left stick's push until it's pressed again; kControlCount: none
    Control fight_button = kControlCount; // the controller's input that pushes the right stick towards the nearest ghoul while held; kControlCount: none
    uint32_t shortest_press = 0;          // ms a button must be held to count, 0-500
    uint32_t ignore_repeats = 0;          // ms after a button is let go in which it doesn't count again, 0-1000
    uint32_t steady_sticks = 0;           // 0-100: how much a stick's trembling is evened out
    bool own_buttons = false;             // the game's pictures of buttons are the player's own keys and buttons (ui/button_pictures.hpp)
    bool menu_hold = false;               // holding Back alone for a second opens the settings menu too
    // Turning a controller that has a gyroscope pushes a stick, while
    // gyro_button is held (kControlCount: always).
    enum class Gyro : uint8_t { Off, Right, Left } gyro = Gyro::Off;
    uint32_t gyro_speed = 100;         // 10-400 percent
    Control gyro_button = kControlCount;
    std::array<Hold, kControlCount> hold{};
    bool fight_ahead = false;            // fight and fight_button hit where the camera looks, not at the nearest ghoul
    std::vector<std::string> walk_keys;  // held: the keyboard pushes the left stick only half way
    std::vector<std::string> fight_keys; // held: as fight_button
    std::vector<std::string> keys[kControlCount];  // SDL's key names ("Space", "W")
    // [controller]: the controller's input each control reads (by default its own).
    PadMap pad = default_pad_map();
    // [controller 054c:0ce6]: the same for one kind of controller, by its
    // maker's and its own number (Input::pad_kind), in place of `pad`.
    std::map<std::string, PadMap> own_pads;
    // [comfort]: the game made easier to see, to play or to sit through
    // (host/comfort.cpp); as they are here, it plays as it was made.
    uint32_t game_speed = 100;         // 50-100 percent, while the player is in control
    uint32_t damage_taken = 100;       // 0-100 percent of what a hit takes from the player
    uint32_t defeat_help = 0;          // 0-50 percent less from each hit for every defeat in this part of the story (host/comfort.cpp, damage_share)
    uint32_t damage_dealt = 100;       // 100-300 percent of what a hit takes from a ghoul
    uint32_t reaper_time = 100;        // 100-1000: how long the Grim Reaper's countdown lasts, in percent
    uint32_t message_time = 100;       // 100-400: the same for messages that close by themselves
    uint32_t button_time = 100;        // 100-400: the same for the beats of the scary scenes' buttons
    bool button_penalty = true;        // a wrong button there locks the right one out for a second
    bool button_auto = false;          // those buttons press themselves
    bool button_fail = true;           // too few pressed in time there: thrown back and hurt
    bool hold_to_shake = false;        // the stick held to a side shakes a ghoul off
    uint32_t camera_shake = 100;       // 0-100 percent of the game's shakes
    uint32_t camera_turn_speed = 100;  // 25-200 percent, turned with the triggers
    uint32_t camera_follow = 100;      // 0-100 percent of how far it swings round behind Cooper by itself
    uint32_t camera_distance = 100;    // 75-150 percent of the scene's own,
    uint32_t camera_height = 100;      // ... 75-200 percent
    bool steady_lights = false;        // no flickering lights, and faint lightning
    bool scare_flash = true;           // the screen flashes red at a scare
    bool show_health = false;          // the health stays on the screen
    bool show_hud = true;              // the health, score and countdowns are drawn at all
    bool mark_ghouls = false;          // an arrow over each ghoul in view
    // How much health the ghouls in view have left, a bar over each: never, over those that lost some, or over all.
    enum class GhoulHealth : uint8_t { Off, Hurt, Always } ghoul_health = GhoulHealth::Off;
    bool room_rules = false;           // what a locked room asks, in words, and what is left of it (host/room_rules.cpp)
    // An arrow to what the scene waits for (host/way.cpp): never, once nothing
    // has moved on for a minute, or always.
    enum class ShowWay : uint8_t { Off, Stuck, Always } show_way = ShowWay::Off;
    bool show_book = false;            // an arrow to the scene's bonus book while it isn't found (host/books.cpp)
    bool fight_auto = false;           // Cooper hits the ghouls in reach by himself (host/fight_nearest.cpp)
    bool play_as_amber = false;        // the story played as Amber, from the next scene on (host/play_as.cpp)
    bool other_ghouls = false;         // other ghouls in the story's rooms, from the room after the next on (host/other_ghouls.cpp),
    uint32_t mansion = 1;              // ... by this number, 1-999: the same number, the same ghouls
    bool show_sounds = false;          // sounds out of view marked at the screen's edge
    bool name_sounds = false;          // ... with the name of who makes them
    bool rumble_sounds = false;        // a foe heard out of view gives a pulse on its side of the controller
    bool read_menu = false;            // the settings menu and its notes read aloud (platform/speech.hpp)
    bool read_messages = false;        // the game's messages read aloud
    uint32_t reading_speed = 100;      // 50-300 percent of the voice's own
    bool skip_cutscenes = false;       // Start skips the book's story pages the first time too
    bool fast_cutscenes = false;       // Start held in a room's cutscene runs it some eight times as fast (host/fast_scene.cpp)
    bool quick_transitions = false;    // the screens between scenes, the book's pages, the pause menu and messages come and go three times as fast, and a room's start waits less
    bool skip_intro = false;           // the game starts at its book, without the opening
    bool medal_in_reach = false;       // in a challenge: the next medal, and at which number (host/play_tools.cpp)
    bool goals = false;                // goals to reach, told as they are and listed in the menu (host/goals.cpp)
    bool run_clock = false;            // the time of a run through the whole story, its best kept (host/run_clock.cpp)
    bool scene_clock = false;          // the time a scene of the story takes on the screen, its best kept (host/play_tools.cpp)
    // [sound]
    uint32_t volume = 100;             // 0-200: over 100 louder than the console's, the peaks held by a limiter
    uint32_t music_volume = 100;       // 0-100 of the game's own: the music,
    uint32_t effects_volume = 100;     // ... the effects,
    uint32_t speech_volume = 100;      // ... the characters' voices (a file without it: as the effects, which had them)
    uint32_t movie_volume = 100;       // ... and the movies' and cutscenes'
    int32_t balance = 0;               // -100 the left side only ... 100 the right only
    bool mono = false;                 // the same in both ears
    bool night_mode = false;           // quiet sounds brought up, loud ones down
    bool headphones = false;           // the speakers' part of the sound as from speakers in a room
    uint32_t sound_delay = 60;         // milliseconds of sound kept ahead of the device, 20-200
    bool mute_unfocused = false;       // silent while another window has the focus
    bool muted = false;                // no sound, the volume kept
    std::string mute_key, mute_button; // what turns it off and on in play: a key by SDL's name, a button by ui/mute_button.hpp's; empty: none
    uint32_t channels = 0;             // 0 the device's own (5.1 where it has six speakers), 2 stereo, 6 5.1
    std::string sound_device;          // the playback device by its name; empty: the system's default, followed when it changes
    // [console]: what the game reads as the Xbox's own settings
    uint32_t language = 1;             // XC_LANGUAGE, persisted in ghoulies.ini
    uint32_t language_mask = (1u << 1) | (1u << 3) | (1u << 4) | (1u << 5) | (1u << 6);
    bool supports_language(uint32_t value) const { return value < 32 && (language_mask & (1u << value)); }
    // [saves]: a copy of all the saves in one file as the game starts, when
    // they changed since the last (platform/saves.hpp).
    bool backup_saves = true;
    std::string backup_folder;         // where; empty: save-backups in the data folder
    // [mods]: the folders in the data folder's mods that are on, the first
    // going before the others where two have the same file (host/mods.hpp).
    // Read as the game starts.
    std::vector<std::string> mods;
    // Lines this version doesn't know (a setting a newer version wrote, or a
    // section of its own), by their section's name: written back as they
    // were, in their section, so saving here doesn't drop them.
    std::vector<std::pair<std::string, std::string>> unknown;
    // The file is there but couldn't be read (a cloud copy not downloaded,
    // held by another program, no permission): these are the defaults, and
    // save_settings won't write them over the player's own.
    bool unread = false;
    bool first_start = false;  // this run made the file (or put the defaults in its place): not a setting
    bool restored = false;  // it was damaged: these are the last good start's, for the menu to say
    uint32_t lines_refused = 0;  // lines load_settings couldn't read a value from (kept in ghoulies.ini.bak), for the menu to say
};

// How many times smaller FSR 3 draws the scene in each mode (1 off and native).
inline float fsr3_ratio(Settings::Fsr3 f) {
    return f == Settings::Fsr3::Quality ? 1.5f : f == Settings::Fsr3::Balanced ? 1.7f : f == Settings::Fsr3::Performance ? 2.0f : 1.0f;
}
// The shape asked for: width over height, or `screen` (the screen's own) for
// auto and for a shape within 2% of it. `screen` 0: not known.
float aspect_ratio(const Settings& s, float screen);
// The render resolution's scale across and down, for a picture `aspect` wide
// shown `shown_lines` high (auto rounds to the nearest whole multiple of 480).
void resolution_scale(const Settings& s, float aspect, uint32_t shown_lines, uint32_t* x, uint32_t* y);
// How many lines high a picture `aspect` wide is shown in a window of
// width x height, as `scaling` has it (the renderer's fit).
uint32_t lines_shown(const Settings& s, float aspect, uint32_t width, uint32_t height);

Settings default_settings();
void default_keys(Settings& s);  // the keyboard's controls back to the defaults (docs/input.md)
void default_pad(Settings& s);   // the controllers' back to their own layout, and none kept for one kind
// Both, and what turning the camera with the mouse or the right stick had set beside them (play_with_mouse, turn_with_stick).
void default_keys_and_buttons(Settings& s, const std::filesystem::path& folder = {});

// The projected shadows' settings (shadow_*) as the console drew them, or
// back to the defaults; and whether they are the console's now.
void console_shadows(Settings& s);
void default_shadows(Settings& s);
bool shadows_are_console(const Settings& s);

// A page's settings back to the defaults. The display's leave full screen
// (the window's own state) and the menu's text size, language and contrast,
// which reading the menu may depend on; the sound's leave the language.
void default_display(Settings& s);
void default_controls(Settings& s);
void default_sound(Settings& s);
void default_comfort(Settings& s);
void default_extras(Settings& s);  // (in the file they are in [comfort])

// The file's lines as data: each setting by its section and name
// ("display.gamma") with its value as the file has it. With default_lines, the
// menu tells what is changed.
using SettingLines = std::map<std::string, std::string, std::less<>>;
SettingLines setting_lines(const Settings& s);
const SettingLines& default_lines();
// These settings alone back to their defaults, by the same names.
void reset_settings(Settings& s, const std::vector<std::string>& names);

// Several settings at once for one need, beside what is set already (a
// setting already further that way stays): easier to see, to play without
// hearing, to press, or calmer for the eyes.
enum class Ease : uint8_t { See, Hear, Press, Calm };
void apply_ease(Settings& s, Ease e);

// The picture's settings that cost or save speed, all at once: for a slow
// computer, the defaults, or a finer picture than those. Others (the shape,
// the frame rate, the HUD) stay as they are. preset_of: which one `s` has.
enum class Preset : uint8_t { Fast, Default, Fine, None };
void apply_preset(Settings& s, Preset p);
Preset preset_of(const Settings& s);

// The picture for one kind of player, kept until it's changed: as the console
// drew it (what Original shows only to compare), or for a handheld (larger
// words and HUD, 40 frames a second on its battery, a pause when it is put aside).
enum class Setup : uint8_t { Console, Handheld };
void apply_setup(Settings& s, Setup setup);

// The keyboard's ready-made layouts: the defaults; the right stick on the
// arrow keys, for a keyboard without a number pad; moving with the arrow
// keys and the rest under the left hand; and the right stick on the mouse
// (mouse_stick), the attack buttons on its own.
enum class KeyLayout : uint8_t { Default, NoKeypad, LeftHanded, Mouse };
void apply_key_layout(Settings& s, KeyLayout layout);
// All that a player with only a keyboard and a mouse needs, in one step: the
// mouse turns the camera, its left button hits where that looks, it works the
// game's menus, and the other keys are round W, A, S and D. Done again: as it
// was before (Settings::before_mouse; after a new start ghoulies-before-mouse.ini
// in `folder`, the settings'), or the default keys without either.
bool plays_with_mouse(const Settings& s);
void play_with_mouse(Settings& s, const std::filesystem::path& folder = {});
// The mouse is the camera's: not with the console's frame rate, which keeps the console's controls.
inline bool mouse_turns_camera(const Settings& s) { return s.mouse_camera && s.frame_rate != Settings::FrameRate::Original; }
inline bool one_controller_plays(const Settings& s) { return s.any_controller && !s.shared_controllers && s.frame_rate != Settings::FrameRate::Original; }
inline bool mouse_works_menus(const Settings& s) { return s.mouse_menus && s.frame_rate != Settings::FrameRate::Original; }

// The controller's layout changed in one step, whatever it is now: the two
// sticks exchanged; A with B and X with Y (Nintendo's letters are placed so);
// the right stick's up and down, or left and right, turned round.
enum class PadChange : uint8_t { SwapSticks, SwapFaces, InvertRightY, InvertRightX };
void change_pad(PadMap& pad, PadChange change);
// The right stick's left and right turn the camera, as the triggers do on the
// console, and its place in a fight is taken by `fight_button` (the right
// trigger where none is chosen); done again: as it was by default.
bool stick_turns_camera(const PadMap& pad);
void turn_with_stick(PadMap& pad, Control& fight_button);
// For `pad`, one of the settings' own: the fighting button is all controllers', and stays while another's stick turns the camera.
void turn_with_stick(Settings& s, PadMap& pad);
void forget_own_pad(Settings& s, const std::string& kind);  // that kind of controller has the common layout again
bool is_pad_kind(std::string_view kind);  // "054c:0ce6", as Settings::own_pads has them

// Settings kept aside by the player, ghoulies-1.ini to ghoulies-3.ini beside
// the settings file: written as that is, so one can be copied to or from
// another computer. Loaded, they take the place of `now`'s, but for what
// belongs to this run (full screen, the disc's languages). None: no such
// file, or it can't be read.
constexpr uint32_t kProfiles = 3;
std::filesystem::path profile_file(const std::filesystem::path& folder, uint32_t profile);  // 1 to kProfiles
bool save_profile(const std::filesystem::path& folder, uint32_t profile, const Settings& s);
std::optional<Settings> load_profile(const std::filesystem::path& folder, uint32_t profile, const Settings& now);

// ghoulies.ini in `folder`: read it, or write the defaults there if it's missing.
Settings load_settings(const std::filesystem::path& folder);
// Write it back (through a temporary file, so a failure leaves the old one);
// false if it can't be written, or wasn't read (Settings::unread). Nothing
// is written when the file already says the same; a file changed by hand
// since it was last read or written here is kept as ghoulies.ini.edited first.
bool save_settings(const std::filesystem::path& folder, const Settings& s);
// The same on the file thread (file_worker.hpp), for the thread that draws the
// picture: a disk's sync takes 10 to 150 ms. Of several asked for in a row only
// the newest is written. What came of it: settings_save_failed, once for each
// failure. save_settings, take_edited_settings and finish_settings_writes wait
// for those still under way.
void save_settings_later(const std::filesystem::path& folder, const Settings& s);
bool settings_save_failed();
void finish_settings_writes();
// XC_LANGUAGE's number for a language as systems name it ("de", "de_AT"); 0 for one the game has on no disc.
constexpr uint32_t console_language(std::string_view code) {
    constexpr std::string_view kCodes[] = {"en", "ja", "de", "fr", "es", "it", "ko", "zh"};
    if (code.size() > 2 && code[2] != '_' && code[2] != '-') return 0;  // ("fil")
    for (uint32_t i = 0; i < 8; ++i)
        if (code.substr(0, 2) == kCodes[i]) return i + 1;
    return 0;
}
// The file as someone else has changed it since it was last read or written
// here (a player with an editor beside the game), to be used in place of
// `now`; nothing where it is the same, or empty or damaged (half saved).
std::optional<Settings> take_edited_settings(const std::filesystem::path& folder, const Settings& now);
std::filesystem::path settings_file(const std::filesystem::path& folder);

// The text, and reading it (problems into `warnings`, one per line).
void set_original_display(Settings& s, bool original);
std::string settings_text(const Settings& s);
Settings parse_settings(const std::string& text, std::vector<std::string>& warnings);
// A key given to more than one control (a hand edit: the menu moves a key
// it's given), which presses them all: one line for each, for the log and
// the menu ("Return presses both A and Start"). Empty when there's none.
std::vector<std::string> shared_keys(const Settings& s);
// The same as data, for the menu's own wording: each such key and its controls.
std::vector<std::pair<std::string, std::vector<Control>>> shared_key_list(const Settings& s);
// Whether the player has given the key to a control, to walking or to
// fighting: the menu's own use of it (F2, F6, F8, F10) then steps aside.
bool key_given(const Settings& s, std::string_view key);

}  // namespace qilin::platform
