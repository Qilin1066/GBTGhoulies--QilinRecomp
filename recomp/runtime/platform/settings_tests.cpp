// The settings file: what is written reads back the same, every key is
// there, and a line that can't be read is named and left at its default.
// No window, no game files. (platform_tests has the settings file's
// replacement, the HUD's placement, the dead zone and the rumble's strength.)
// From BarbieWildHorseRescue-QilinRecomp's settings_tests.
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <vector>
#include <utility>

#include <thread>

#include "file_store.hpp"
#include "path.hpp"
#include "settings.hpp"
#include "ui/menu_scale.hpp"

using namespace qilin::platform;

namespace {

int failures = 0;
#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

bool has(const std::string& text, const char* what) { return text.find(what) != std::string::npos; }

}  // namespace

int main() {
    {
        std::vector<std::string> warnings;
        Settings s = parse_settings("[ sound ]\nvolume = +20\nvolume = -4294967276\n[display]\naspect = 16 : 9\n", warnings);
        CHECK(s.volume == 20 && s.aspect_w == 16 && s.aspect_h == 9);
        CHECK(warnings.size() == 1 && warnings[0].ends_with("(ignored)"));
        std::string numeric = "[sound]\nvolume=25";
        numeric.push_back('\0');
        numeric += "trailing\n";
        warnings.clear();
        CHECK(parse_settings(numeric, warnings).volume == default_settings().volume && warnings.size() == 1);
        warnings.clear();
        // Sections, names and words in any case, as a hand edit may write
        // them; the sound device's name and the keys keep theirs.
        {
            const Settings c = parse_settings("[Display]\nVSync = Off\nFrame_Rate = Unlimited\nAntialiasing = FSR3\nFSR3_Mode = Quality\n"
                                              "Aspect = Auto\nResolution = AUTO\n[SOUND]\nMute_Unfocused = TRUE\nDevice = USB Headset\n"
                                              "[Controls]\nRumble = No\nA = Space, K\n[Controller]\nB = A\nX = None\n",
                                              warnings);
            CHECK(warnings.empty());
            CHECK(!c.vsync && c.frame_rate == Settings::FrameRate::Unlimited && c.fsr3 == Settings::Fsr3::Quality);
            CHECK(!c.aspect_w && !c.aspect_h && c.resolution == 0 && c.mute_unfocused && !c.rumble);
            CHECK(c.sound_device == "USB Headset" && c.keys[kCtlA] == std::vector<std::string>({"Space", "K"}));
            CHECK(c.pad[kCtlB] == kCtlA && c.pad[kCtlX] == kControlCount);
            CHECK(parse_settings("[display]\nvsync = maybe\n", warnings).vsync == default_settings().vsync && warnings.size() == 1);
            warnings.clear();
        }

        s.sound_device = "  USB #2 \"studio\" \\ path\nmodel\t";
        s.keys[kCtlA] = {",", "#", "Right Shift"};
        warnings.clear();
        Settings back = parse_settings(settings_text(s), warnings);
        CHECK(warnings.empty() && back.sound_device == s.sound_device && back.keys[kCtlA] == s.keys[kCtlA]);

        back = parse_settings("[controls]\na = f9, escape, F1, f11, Space, space, Z\nb = I\nb = \"incomplete\n", warnings);
        CHECK(back.keys[kCtlA] == std::vector<std::string>({"Space", "Z"}));
        CHECK(back.keys[kCtlB] == std::vector<std::string>({"I"}));
        CHECK(warnings.size() == 1);

        uint32_t x = 0, y = 0;
        s.resolution = 0;
        resolution_scale(s, std::numeric_limits<float>::quiet_NaN(), UINT32_MAX, &x, &y);
        CHECK(x == 4 && y == 4);
        resolution_scale(s, std::numeric_limits<float>::max(), 960, &x, &y);
        CHECK(x == 8 && y == 2);
    }


    // The defaults: written, read back, written again: the same text, no warnings.
    {
        const Settings d = default_settings();
        const std::string text = settings_text(d);
        std::vector<std::string> warnings;
        const Settings back = parse_settings(text, warnings);
        CHECK(warnings.empty());
        CHECK(settings_text(back) == text);
        for (const char* section : {"[display]", "[controls]", "[sound]", "[console]"}) CHECK(has(text, section));
        for (const char* key : {"fullscreen =", "scaling =", "smooth =", "fsr =", "sharpness =", "antialiasing =", "fsr3_mode =", "fsr3_frame_generation =", "performance_overlay =", "look =",
                                "scanlines =", "mask =", "vsync =", "frame_rate =", "low_latency =", "anisotropy =", "texture_packs =",
                                "shadow_resolution =", "shadow_softness =", "shadow_strength =", "shadow_distance =", "shadow_fade =",
                                "shadow_limit =", "shadow_waver =",
                                "dump_textures =", "aspect =", "resolution =", "hud =", "hud_placement =", "hud_inset_x =", "hud_inset_y =",
                                "rumble =", "rumble_strength =", "stick_deadzone =", "volume =", "mute_unfocused =", "channels =", "device =",
                                "language ="})
            CHECK(has(text, key));
        // Every control of the Xbox controller has a line, and the defaults give the keyboard the face buttons.
        for (uint32_t c = 0; c < kControlCount; ++c) CHECK(has(text, control_name(Control(c))));
        CHECK(!d.keys[kCtlA].empty() && !d.keys[kCtlStart].empty());
        CHECK(has(text, "Grabbed by the Ghoulies"));
        CHECK(settings_file("folder").filename() == "ghoulies.ini");
    }
    // Everything changed from its default survives the round trip.
    {
        Settings s = default_settings();
        s.fullscreen = true;
        s.scaling = Settings::Scaling::Integer;
        s.smooth = true;
        s.fsr = true;
        s.sharpness = 35;
        s.smaa = true;
        s.look = Settings::Look::Crt;
        s.scanlines = 10;
        s.mask = 90;
        s.vsync = false;
        s.frame_rate = Settings::FrameRate::Unlimited;
        s.low_latency = false;
        s.performance_overlay = true;
        s.anisotropy = 16;
        s.draw_distance = 16;
        s.texture_packs = false, s.dump_textures = true;
        s.aspect_w = 21, s.aspect_h = 9;
        s.resolution = 3;
        s.hud = Settings::Hud::Middle;
        s.hud_placement = Settings::HudPlacement::Custom;
        s.hud_inset_x = 5;
        s.hud_inset_y = 25;
        s.rumble = false;
        s.rumble_strength = 35;
        s.stick_deadzone = 12;
        s.keys[kCtlA] = {"Z", "Return"};
        s.keys[kCtlBlack].clear();
        s.volume = 5;
        s.mute_unfocused = true;
        s.channels = 6;
        s.sound_device = "USB interface";
        s.language = 4;
        std::vector<std::string> warnings;
        const Settings b = parse_settings(std::string("\xEF\xBB\xBF") + settings_text(s), warnings);  // read past an editor's byte-order mark
        CHECK(warnings.empty());
        CHECK(b.fullscreen && b.scaling == Settings::Scaling::Integer && b.smooth && b.fsr && b.sharpness == 35 && b.smaa);
        CHECK(b.look == Settings::Look::Crt && b.scanlines == 10 && b.mask == 90 && !b.vsync);
        CHECK(b.fsr3 == Settings::Fsr3::Off);
        // FSR 3 is the anti-aliasing, in its mode (either key first), and SMAA's off with it.
        const Settings f = parse_settings("[display]\nfsr3_mode = balanced\nantialiasing = fsr3\n", warnings);
        CHECK(warnings.empty() && f.fsr3 == Settings::Fsr3::Balanced && !f.smaa);
        CHECK(parse_settings(settings_text(f), warnings).fsr3 == Settings::Fsr3::Balanced);
        CHECK(parse_settings("[display]\nantialiasing = fsr3\n", warnings).fsr3 == Settings::Fsr3::Native);
        CHECK(parse_settings("[display]\nfsr3_frame_generation = on\n", warnings).fsr3_fg);
        CHECK(parse_settings("[display]\nfsr3_mode = performance\n", warnings).fsr3 == Settings::Fsr3::Off);
        CHECK(warnings.empty());
        CHECK(b.frame_rate == Settings::FrameRate::Unlimited && !b.low_latency && b.performance_overlay && b.anisotropy == 16 && b.draw_distance == 16);
        CHECK(!b.texture_packs && b.dump_textures);
        CHECK(b.aspect_w == 21 && b.aspect_h == 9 && b.resolution == 3 && b.hud == Settings::Hud::Middle);
        CHECK(b.hud_placement == Settings::HudPlacement::Custom && b.hud_inset_x == 5 && b.hud_inset_y == 25);
        CHECK(!b.rumble && b.rumble_strength == 35 && b.stick_deadzone == 12);
        CHECK(b.keys[kCtlA] == std::vector<std::string>({"Z", "Return"}) && b.keys[kCtlBlack].empty());
        CHECK(b.volume == 5 && b.mute_unfocused && b.channels == 6 && b.sound_device == "USB interface" && b.language == 4);
        CHECK(settings_text(b) == settings_text(s));
    }
    // Lines that can't be read: each named, each left at its default, the rest still read.
    {
        std::vector<std::string> warnings;
        const Settings d = default_settings();
        const Settings s = parse_settings("[display]\nvsync = maybe\nanisotropy = 99\nnonsense\nsharpness = 50\n"
                                          "[sound]\nvolume = 101\nchannels = 4\n[console]\nlanguage = 9\n[nowhere]\nkey = 1\n",
                                          warnings);
        CHECK(warnings.size() == 7);
        CHECK(s.vsync == d.vsync && s.anisotropy == d.anisotropy && s.volume == d.volume && s.channels == d.channels && s.language == d.language);
        CHECK(s.sharpness == 50);
        for (const std::string& w : warnings) CHECK(w.starts_with("line "));
    }
    // The shadows' settings: every one changed survives the round trip.
    {
        Settings s = default_settings();
        s.shadow_resolution = 4;
        s.shadow_softness = 45;
        s.shadow_strength = 70;
        s.shadow_distance = 2;
        s.shadow_fade = false;
        s.shadow_limit = 12;
        s.shadow_waver = false;
        std::vector<std::string> warnings;
        const Settings b = parse_settings(settings_text(s), warnings);
        CHECK(warnings.empty());
        CHECK(b.shadow_resolution == 4 && b.shadow_softness == 45 && b.shadow_strength == 70 && b.shadow_distance == 2);
        CHECK(!b.shadow_fade && b.shadow_limit == 12 && !b.shadow_waver);
        // Each is read into its own field, at both ends of what it takes.
        const Settings low = parse_settings("[display]\nshadow_resolution = 1\nshadow_softness = 0\nshadow_strength = 0\nshadow_distance = 1\n"
                                            "shadow_limit = 5\n", warnings);
        CHECK(low.shadow_resolution == 1 && low.shadow_softness == 0 && low.shadow_strength == 0 && low.shadow_distance == 1 && low.shadow_limit == 5);
        const Settings high = parse_settings("[display]\nshadow_resolution = 8\nshadow_softness = 100\nshadow_strength = 100\nshadow_distance = 4\n"
                                             "shadow_limit = 25\n", warnings);
        CHECK(high.shadow_resolution == 8 && high.shadow_softness == 100 && high.shadow_strength == 100 && high.shadow_distance == 4 && high.shadow_limit == 25);
        CHECK(parse_settings("[display]\nshadow_resolution = 2\nshadow_resolution = Auto\n", warnings).shadow_resolution == 0);
        CHECK(warnings.empty());
        // A file from before them has the defaults.
        const Settings old = parse_settings("[display]\nvsync = on\n", warnings), d = default_settings();
        CHECK(warnings.empty() && old.shadow_resolution == d.shadow_resolution && old.shadow_strength == 100 && old.shadow_distance == 1);
        CHECK(old.shadow_limit == d.shadow_limit && old.shadow_fade == d.shadow_fade && old.shadow_waver == d.shadow_waver);
    }
    // Shadow values out of range, or not one of the multiples: each named with what
    // it takes and left as it was (a multiple of 3 or a limit of 0 would reach the renderer).
    {
        std::vector<std::string> warnings;
        const Settings s = parse_settings("[display]\nshadow_resolution = 2\nshadow_resolution = 3\nshadow_resolution = 16\nshadow_softness = 101\n"
                                          "shadow_strength = -1\nshadow_distance = 2\nshadow_distance = 3\nshadow_distance = 8\nshadow_distance = 0\n"
                                          "shadow_fade = slowly\nshadow_limit = 4\nshadow_limit = 26\nshadow_waver = 2\n",
                                          warnings);
        const Settings d = default_settings();
        CHECK(s.shadow_resolution == 2 && s.shadow_distance == 2);
        CHECK(s.shadow_softness == d.shadow_softness && s.shadow_strength == d.shadow_strength && s.shadow_limit == d.shadow_limit);
        CHECK(s.shadow_fade == d.shadow_fade && s.shadow_waver == d.shadow_waver);
        CHECK(warnings.size() == 11);
        if (warnings.size() == 11) {
            CHECK(has(warnings[0], "auto, 1, 2, 4 or 8 expected") && has(warnings[2], "0-100 expected"));
            CHECK(has(warnings[4], "1, 2 or 4 expected") && has(warnings[7], "on or off expected") && has(warnings[8], "5-25 expected"));
        }
    }
    // The Original comparison draws the shadows as the console did; the
    // player's are what the file keeps meanwhile, and are back after it.
    {
        Settings s = default_settings();
        CHECK(!shadows_are_console(s));
        s.shadow_resolution = 8;
        s.shadow_softness = 30;
        s.shadow_strength = 60;
        s.shadow_distance = 4;
        s.shadow_fade = true;
        s.shadow_limit = 20;
        s.shadow_waver = false;
        const std::string mine = settings_text(s);
        set_original_display(s, true);
        CHECK(shadows_are_console(s));
        CHECK(s.shadow_resolution == 1 && s.shadow_softness == 0 && s.shadow_strength == 100 && s.shadow_distance == 1);
        CHECK(!s.shadow_fade && s.shadow_limit == 5 && s.shadow_waver);
        CHECK(settings_text(s) == mine);
        set_original_display(s, false);
        CHECK(!shadows_are_console(s) && settings_text(s) == mine);
        CHECK(s.shadow_resolution == 8 && s.shadow_softness == 30 && s.shadow_strength == 60 && s.shadow_distance == 4);
        CHECK(s.shadow_fade && s.shadow_limit == 20 && !s.shadow_waver);
        // The menu's two buttons touch the shadows only.
        s.anisotropy = 8;
        console_shadows(s);
        CHECK(shadows_are_console(s) && s.anisotropy == 8);
        default_shadows(s);
        Settings d = default_settings();
        d.anisotropy = 8;
        CHECK(settings_text(s) == settings_text(d));
    }
    // The picture's shape and the render resolution.
    {
        Settings s = default_settings();
        {
            // Shapes outside 4:3 to 4:1 are named and left at the default.
            std::vector<std::string> aspect_warnings;
            const Settings narrow = parse_settings("[display]\naspect = 1:1\n", aspect_warnings);
            const Settings wide = parse_settings("[display]\naspect = 5:1\n", aspect_warnings);
            CHECK(aspect_warnings.size() == 2 && narrow.aspect_w == default_settings().aspect_w && wide.aspect_h == default_settings().aspect_h);
            const Settings edge = parse_settings("[display]\naspect = 4:1\n", aspect_warnings);
            const Settings original = parse_settings("[display]\naspect = 4:3\n", aspect_warnings);
            CHECK(aspect_warnings.size() == 2 && edge.aspect_w == 4 && edge.aspect_h == 1 && original.aspect_h == 3);
        }
        CHECK(aspect_ratio(s, 2.0f) == 2.0f);  // auto: the screen's own
        s.aspect_w = 4, s.aspect_h = 3;
        CHECK(aspect_ratio(s, 2.0f) > 1.33f && aspect_ratio(s, 2.0f) < 1.34f);
        uint32_t x = 0, y = 0;
        s.resolution = 2;
        resolution_scale(s, 4.0f / 3.0f, 1440, &x, &y);
        CHECK(x == 2 && y == 2);
        s.resolution = 0;  // auto: the nearest whole multiple of 480 lines to what is shown
        resolution_scale(s, 4.0f / 3.0f, 1440, &x, &y);
        CHECK(y == 3 && x >= 3);
    }
    // The controller's layout: the defaults are its own, a changed one reads
    // back, a file from before [controller] keeps the defaults, and a line
    // naming no input is named and left alone.
    {
        std::vector<std::string> warnings;
        Settings s = default_settings();
        CHECK(s.pad == default_pad_map() && s.pad[kCtlBlack] == kCtlBlack);
        CHECK(has(settings_text(s), "[controller]") && has(settings_text(s), "black = black"));
        std::swap(s.pad[kCtlA], s.pad[kCtlB]);
        s.pad[kCtlStart] = kCtlRightTrigger;
        s.pad[kCtlBack] = kControlCount;
        Settings back = parse_settings(settings_text(s), warnings);
        CHECK(warnings.empty() && back.pad == s.pad);
        back = parse_settings("[controls]\na = Space\n", warnings);
        CHECK(warnings.empty() && back.pad == default_pad_map());
        back = parse_settings("[controller]\na = b\nb = jump\nnot_a_control = a\nx = none\n", warnings);
        CHECK(warnings.size() == 2 && back.pad[kCtlA] == kCtlB && back.pad[kCtlB] == kCtlB && back.pad[kCtlX] == kControlCount);
        default_pad(back);
        CHECK(back.pad == default_pad_map());
        CHECK(std::string(pad_input_label(kCtlBlack)) == "Right shoulder" && std::string(pad_input_label(kControlCount)) == "None");
    }
    // The keys the program keeps for itself can't be given to the game, even from the file.
    CHECK(key_reserved("Escape") && key_reserved("F1") && key_reserved("F3") && key_reserved("F9") && key_reserved("F11") && !key_reserved("Space"));
    {
        std::vector<std::string> warnings;
        const Settings s = parse_settings("[controls]\na = F9, Z, F3\n", warnings);
        CHECK(warnings.empty() && s.keys[kCtlA] == std::vector<std::string>({"Z"}));
    }

    // A file saved as UTF-16 (Notepad's "Unicode", either byte order, with
    // its byte-order mark) reads as the same text in UTF-8, characters
    // outside the basic plane too; and lines ended by a lone CR (an old Mac
    // editor's) are lines.
    {
        const std::u16string text = u"[sound]\r\nvolume = 33\r\ndevice = Kopfhörer \U0001F3A7\r\n[display]\r\nvsync = off\r\n";
        for (const bool big : {false, true}) {
            std::string bytes = big ? "\xfe\xff" : "\xff\xfe";
            for (const char16_t unit : text) {
                const char high = char(unit >> 8), low = char(unit & 0xFF);
                bytes.push_back(big ? high : low);
                bytes.push_back(big ? low : high);
            }
            std::vector<std::string> warnings;
            const Settings s = parse_settings(bytes, warnings);
            CHECK(warnings.empty() && s.volume == 33 && !s.vsync);
            CHECK(s.sound_device == "Kopfh\xc3\xb6rer \xf0\x9f\x8e\xa7");
        }
        std::vector<std::string> warnings;
        const Settings mac = parse_settings("[sound]\rvolume = 44\r[display]\rvsync = off\r", warnings);
        CHECK(warnings.empty() && mac.volume == 44 && !mac.vsync);
    }
    // Comments in either INI convention, '#' after a value or ';' starting a
    // line, are skipped, not warned about.
    {
        std::vector<std::string> warnings;
        const Settings s = parse_settings("; written by hand\n[sound]\n; volume = 3\nvolume = 7 # quieter\n[controls]\na = ;, Z\n", warnings);
        CHECK(warnings.empty() && s.volume == 7 && s.keys[kCtlA] == std::vector<std::string>({";", "Z"}));
    }
    // A warning says what was wrong, so a hand edit can be put right: the
    // values a setting takes, a name no section has, a section no file has,
    // a setting before any section.
    {
        std::vector<std::string> warnings;
        (void)parse_settings("volume = 3\n[sound]\nvolume = 150\nchannels = 4\n[display]\nvsink = on\nvsync = maybe\n[audio]\nvolume = 5\n",
                             warnings);
        CHECK(warnings.size() == 6);
        if (warnings.size() == 6) {
            CHECK(has(warnings[0], "line 1: ") && has(warnings[0], "before any [section]"));
            CHECK(has(warnings[1], "line 3: ") && has(warnings[1], "0-100 expected"));
            CHECK(has(warnings[2], "0, 2 or 6 expected"));
            CHECK(has(warnings[3], "\"vsink\" isn't a setting in [display]"));
            CHECK(has(warnings[4], "on or off expected"));
            CHECK(has(warnings[5], "[audio] isn't a section"));
        }
        for (const std::string& w : warnings) CHECK(w.ends_with("(ignored)"));
    }
    // Lines this version doesn't know (a newer version's setting, a section of
    // its own) are written back as they were, each in its section, so a save
    // here doesn't drop them; a known setting's value that can't be read
    // isn't (the setting's value in effect is written in its place).
    {
        std::vector<std::string> warnings;
        const Settings s = parse_settings("[display]\nvsync = off\nfuture_mode = Bright # a comment\n[controls]\nturbo = on\n"
                                          "[controller]\nturbo = a\n[Network]\nPort = 1234\n[sound]\nvolume = loud\n",
                                          warnings);
        CHECK(warnings.size() == 5 && !s.vsync);
        const std::string text = settings_text(s);
        CHECK(has(text, "\nfuture_mode = Bright\n") && has(text, "\nturbo = on\n") && has(text, "\nturbo = a\n"));
        CHECK(has(text, "\n[network]\nPort = 1234\n") && !has(text, "loud"));
        CHECK(text.find("future_mode") < text.find("[controls]") && text.find("turbo = on") < text.find("[controller]"));
        CHECK(text.find("turbo = a") > text.find("[controller]") && text.find("turbo = a") < text.find("[sound]"));
        // Read again and written again: the same text, nothing doubled.
        warnings.clear();
        const Settings again = parse_settings(text, warnings);
        CHECK(warnings.size() == 4 && settings_text(again) == text);
        // The defaults keep nothing extra.
        CHECK(default_settings().unknown.empty());
    }
    // The menu's text size and the two pauses: off (and 100) by default, kept
    // by the file, each read into its own field, out of range named.
    {
        std::vector<std::string> warnings;
        Settings s = default_settings();
        CHECK(s.menu_text_size == 100 && !s.pause_unfocused && !s.pause_controller_lost);
        s.menu_text_size = 150, s.pause_unfocused = true;
        Settings back = parse_settings(settings_text(s), warnings);
        CHECK(warnings.empty() && back.menu_text_size == 150 && back.pause_unfocused && !back.pause_controller_lost);
        back = parse_settings("[controls]\npause_controller_lost = on\n[display]\nmenu_text_size = 74\nmenu_text_size = 201\n", warnings);
        CHECK(warnings.size() == 2 && back.menu_text_size == 100 && back.pause_controller_lost && !back.pause_unfocused);
    }
    // ';' comments after a section's name and after a value; a key that is
    // ';', and a device's name holding one, aren't comments.
    {
        std::vector<std::string> warnings;
        const Settings s = parse_settings("[display] ; the picture\nsharpness = 50 ; softer\nlook = crt ;mine\n[sound] ; loud\nvolume = 7 ; quieter\n"
                                          "device = Desk ; left\n[controls]\na = Z, ;\n",
                                          warnings);
        CHECK(warnings.empty() && s.sharpness == 50 && s.look == Settings::Look::Crt && s.volume == 7);
        CHECK(s.sound_device == "Desk ; left" && s.keys[kCtlA] == std::vector<std::string>({"Z", ";"}));
    }
    // A draw distance that isn't one of the multiples is told which are; the
    // Original comparison has the console's, and gives the player's back.
    {
        std::vector<std::string> warnings;
        Settings s = parse_settings("[display]\ndraw_distance = 8\ndraw_distance = 3\n", warnings);
        CHECK(warnings.size() == 1 && has(warnings[0], "1, 2, 4, 8 or 16 expected") && s.draw_distance == 8);
        const std::string mine = settings_text(s);
        set_original_display(s, true);
        CHECK(s.draw_distance == 1 && settings_text(s) == mine);
        set_original_display(s, false);
        CHECK(s.draw_distance == 8);
    }
    // The edit kept as ghoulies.ini.bak isn't replaced at later starts by a
    // file whose only unread lines are a newer version's (which lose nothing).
    {
        namespace fs = std::filesystem;
        const fs::path folder = fs::temp_directory_path() / "qilin-ghoulies-settings-backup";
        std::error_code ec;
        fs::remove_all(folder, ec);
        fs::create_directories(folder, ec);
        CHECK(atomic_write(settings_file(folder), "[display]\nvsync = of\nfuture_mode = 2\n"));
        const Settings s = load_settings(folder);
        CHECK(save_settings(folder, s));
        (void)load_settings(folder);
        fs::path backup = settings_file(folder);
        backup += ".bak";
        std::string kept;
        CHECK(read_file(backup, kept) && has(kept, "vsync = of"));
        fs::remove_all(folder, ec);
    }
    // The settings menu's text: as it was at the usual sizes; by the width in
    // a narrow window; the display's own scale in a small one; and always
    // some 70 characters across, whatever size is asked.
    {
        using qilin::ui::menu_scale;
        const auto near = [](float a, float b) { return a > b - 0.01f && a < b + 0.01f; };
        CHECK(near(menu_scale(1280, 720, 1, 100), 1.25f) && near(menu_scale(960, 720, 1, 100), 1.25f));
        CHECK(near(menu_scale(2560, 1080, 1, 100), 1.875f) && near(menu_scale(3840, 2160, 1.5f, 100), 3.75f));
        CHECK(near(menu_scale(720, 1280, 1, 100), 1.0f));     // tall: by its width
        CHECK(near(menu_scale(1280, 720, 2, 100), 2.0f));     // small on a dense display
        CHECK(near(menu_scale(1280, 720, 1, 150), 1.875f));
        CHECK(near(menu_scale(960, 720, 1, 200), 960 / 490.0f));
        CHECK(near(menu_scale(160, 120, 1, 100), 0.75f) && near(menu_scale(160, 120, 3, 200), 0.75f));
    }
    // A key on more than one control (a hand edit) is named, once, with the
    // controls it presses; the defaults have none.
    {
        Settings s = default_settings();
        CHECK(shared_keys(s).empty());
        s.keys[kCtlA] = {"Return", "Space"};
        s.keys[kCtlX] = {"return"};
        const std::vector<std::string> notes = shared_keys(s);
        CHECK(notes.size() == 1);
        if (notes.size() == 1) CHECK(notes[0] == "Return presses all of A, X and Start");
        s.keys[kCtlX] = {"J"};
        const std::vector<std::string> two = shared_keys(s);
        CHECK(two.size() == 1 && two[0] == "Return presses both A and Start");
    }
    // A settings file that is a link to a copy elsewhere (a synced folder):
    // saved through the link, which stays a link. (Where links can't be made
    // without rights, as on Windows outside developer mode, not checked.)
    {
        namespace fs = std::filesystem;
        const fs::path base = fs::temp_directory_path() / "qilin-ghoulies-settings-link";
        std::error_code ec;
        fs::remove_all(base, ec);
        fs::create_directories(base / "synced", ec);
        fs::create_directories(base / "data", ec);
        const fs::path copy = base / "synced" / "ghoulies.ini";
        Settings s = default_settings();
        CHECK(atomic_write(copy, settings_text(s)));
        fs::create_symlink(copy, settings_file(base / "data"), ec);
        if (!ec) {
            s.volume = 12;
            CHECK(save_settings(base / "data", s));
            CHECK(fs::is_symlink(fs::symlink_status(settings_file(base / "data"))));
            std::string text;
            CHECK(read_file(copy, text));
            std::vector<std::string> warnings;
            CHECK(parse_settings(text, warnings).volume == 12 && load_settings(base / "data").volume == 12);
        }
        fs::remove_all(base, ec);
    }

    // A data folder outside the code page (on Windows, a Japanese or accented
    // user name in LOCALAPPDATA, which host/run.cpp's data folder starts
    // from): the settings are saved there and read back, and a log written
    // there reads back.
    {
        namespace fs = std::filesystem;
        const fs::path base = fs::temp_directory_path() / fs::path(u8"qilin-ghoulies-テスト-éè");
        std::error_code ec;
        fs::remove_all(base, ec);
        const fs::path folder = base / "qilin" / "ghoulies";
        Settings s = default_settings();
        s.volume = 5;
        s.sharpness = 35;
        s.hud_placement = Settings::HudPlacement::Custom;
        s.hud_inset_x = 7;
        s.hud_inset_y = 9;
        fs::create_directories(folder, ec);
        const auto entry = settings_file(folder);
        const auto first_contents = settings_text(s);
        Settings other = s;
        other.volume = 8;
        const auto second_contents = settings_text(other);
        bool first = false, second = false;
        std::thread first_writer([&] { first = atomic_create(entry, first_contents); });
        std::thread second_writer([&] { second = atomic_create(entry, second_contents); });
        first_writer.join();
        second_writer.join();
        CHECK(first != second);
        CHECK(load_settings(folder).volume == (first ? s.volume : other.volume));
        CHECK(!atomic_create(entry, "[sound]\nvolume = 99\n"));
        CHECK(fs::directory_iterator(folder) != fs::directory_iterator());
        CHECK(std::distance(fs::directory_iterator(folder), fs::directory_iterator()) == 1);
        const auto missing_target = folder / "missing_target";
        const auto linked_folder = folder / "linked";
        fs::create_directories(linked_folder, ec);
        fs::create_symlink(missing_target, settings_file(linked_folder), ec);
        if (!ec) {
            CHECK(load_settings(linked_folder).volume == default_settings().volume);
            CHECK(fs::is_symlink(fs::symlink_status(settings_file(linked_folder))));
            CHECK(!fs::exists(missing_target));
        }
        CHECK(save_settings(folder, s));  // the folders made on the way
        CHECK(fs::is_regular_file(settings_file(folder), ec));
        const Settings b = load_settings(folder);
        CHECK(b.volume == 5 && b.sharpness == 35);
        CHECK(b.hud_placement == Settings::HudPlacement::Custom && b.hud_inset_x == 7 && b.hud_inset_y == 9);
        if (std::FILE* f = qilin::open_file(folder / "run.log", "wb")) {
            CHECK(std::fputs("a log line\n", f) >= 0);
            std::fclose(f);
        } else {
            CHECK(!"the log opens");
        }
        std::string line;
        std::getline(std::ifstream(folder / "run.log", std::ios::binary), line);
        CHECK(line == "a log line");
        // A missing settings file is written with the defaults at the first start.
        const fs::path fresh = base / "fresh";
        CHECK(load_settings(fresh).volume == default_settings().volume && fs::is_regular_file(settings_file(fresh), ec));
        CHECK(!load_settings(fresh).unread);
        // A settings file that's there but can't be read (here a folder in
        // its place; for a player, a cloud copy not downloaded): the defaults,
        // which are never saved over it, by the menu or anything else.
        const fs::path blocked = base / "blocked";
        fs::create_directories(settings_file(blocked), ec);
        Settings unread = load_settings(blocked);
        CHECK(unread.unread && unread.volume == default_settings().volume);
        unread.volume = 9;
        CHECK(!save_settings(blocked, unread) && fs::is_directory(settings_file(blocked)));
        Settings kept = load_settings(fresh);
        kept.unread = true;  // (as if this one, readable now, hadn't been at the start)
        kept.volume = 9;
        CHECK(!save_settings(fresh, kept) && load_settings(fresh).volume == default_settings().volume);
        CHECK(fs::exists(base, ec));
        fs::remove_all(base, ec);
    }
    if (failures) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("all settings tests passed\n");
    return 0;
}
