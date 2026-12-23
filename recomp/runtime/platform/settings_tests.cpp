// The settings file: what is written reads back the same, every key is
// there, and a line that can't be read is named and left at its default.
// No window, no game files. (platform_tests has the settings file's
// replacement, the HUD's placement, the dead zone and the rumble's strength.)
// From BarbieWildHorseRescue-QilinRecomp's settings_tests.
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <limits>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>
#include <utility>

#include <thread>

#include "../../tests/temp_folder.hpp"
#include "file_store.hpp"
#include "ios_texts.hpp"
#include "path.hpp"
#include "settings.hpp"
#include "speech.hpp"
#include "steady_hands.hpp"
#include "ui/menu_shortcut.hpp"
#include "ui/named_controls.hpp"
#include "ui/menu_scale.hpp"
#include "ui/menu_text.hpp"
#include "ui/touch_controls.hpp"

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
        for (const char* key : {"name_sounds =", "rumble_sounds =", "read_menu =", "read_messages =", "reading_speed =", "stick_shift_stays =", "stick_keep =",
                                "shortest_press =", "ignore_repeats =", "steady_sticks =", "menu_hold =", "fullscreen =", "scaling =", "smooth =", "fsr =", "sharpness =", "antialiasing =", "fsr3_mode =", "fsr3_frame_generation =", "performance_overlay =", "look =",
                                "scanlines =", "mask =", "vsync =", "frame_rate =", "low_latency =", "anisotropy =", "texture_packs =", "texture_pack_size =",
                                "frame_limit =", "unfocused_limit =", "battery_limit =", "brightness =", "contrast =", "gamma =", "saturation =", "colour_aid =", "adaptive_vsync =", "own_rotation =", "exclusive_fullscreen =", "hud_size =", "ambient_occlusion =", "glow =", "beside =", "own_buttons =", "show_way =", "show_book =", "fight_auto =", "smooth_hud =",
                                "shadow_resolution =", "shadow_softness =", "shadow_strength =", "shadow_distance =", "shadow_fade =",
                                "shadow_limit =", "shadow_waver =",
                                "dump_textures =", "aspect =", "resolution =", "hud =", "hud_placement =", "hud_inset_x =", "hud_inset_y =",
                                "rumble =", "rumble_strength =", "stick_deadzone =", "volume =", "music_volume =", "effects_volume =", "speech_volume =", "movie_volume =", "balance =", "mono =", "night_mode =",
                                "headphones =", "show_sounds =", "delay =", "mute_unfocused =", "channels =", "device =",
                                "language ="})
            CHECK(has(text, key));
        // Every control of the Xbox controller has a line, and the defaults give the keyboard the face buttons.
        for (uint32_t c = 0; c < kControlCount; ++c) CHECK(has(text, control_name(Control(c))));
        CHECK(!d.keys[kCtlA].empty() && !d.keys[kCtlStart].empty());
        CHECK(has(text, "Grabbed by the Ghoulies"));
        CHECK(settings_file("folder").filename() == "ghoulies.ini");
    }
    // The helps for eyes, ears and hands: off as they start, kept in the file, and set several at once.
    {
        Settings s = default_settings();
        CHECK(!s.name_sounds && !s.rumble_sounds && !s.read_menu && !s.read_messages && s.reading_speed == 100 && !s.stick_shift_stays);
        CHECK(s.stick_keep == kControlCount && !s.shortest_press && !s.ignore_repeats && !s.steady_sticks && !s.menu_hold);
        s.name_sounds = s.rumble_sounds = s.read_menu = s.read_messages = s.stick_shift_stays = s.menu_hold = true;
        s.reading_speed = 170, s.stick_keep = kCtlLeftThumb, s.shortest_press = 60, s.ignore_repeats = 250, s.steady_sticks = 40;
        std::vector<std::string> warnings;
        Settings b = parse_settings(settings_text(s), warnings);
        CHECK(warnings.empty() && settings_text(b) == settings_text(s));
        CHECK(b.stick_keep == kCtlLeftThumb && b.shortest_press == 60 && b.ignore_repeats == 250 && b.steady_sticks == 40 && b.reading_speed == 170);
        b.fight_button = kCtlBlack, b.stick_deadzone = 31;  // (the first is on the Comfort page, the second isn't)
        default_comfort(b);  // (reading the menu aloud stays, as its text size does)
        CHECK(b.read_menu && b.reading_speed == 170 && !b.read_messages && !b.name_sounds);
        CHECK(b.fight_button == kControlCount && b.stick_deadzone == 31);
        Settings e = default_settings();
        e.menu_text_size = 200, e.message_time = 300;
        apply_ease(e, Ease::See);
        CHECK(e.menu_text_size == 200 && e.message_time == 300 && e.menu_contrast && e.show_health && e.hud_size == 150 && !e.show_sounds);
        apply_ease(e, Ease::Hear);
        CHECK(e.show_sounds && e.name_sounds && e.rumble_sounds && e.message_time == 300);
        apply_ease(e, Ease::Press);
        CHECK(e.hold_to_shake && !e.button_penalty && e.button_time == 300 && e.game_speed == 80 && !e.button_auto);
        apply_ease(e, Ease::Calm);
        CHECK(e.camera_shake == 0 && e.steady_lights && !e.scare_flash && e.camera_turn_speed == 60);
        warnings.clear();
        CHECK(settings_text(parse_settings(settings_text(e), warnings)) == settings_text(e) && warnings.empty());
        // With Original ticked, what it sets of the picture is the player's own, there as it is unticked.
        Settings shown = default_settings();
        set_original_display(shown, true);
        apply_ease(shown, Ease::See);
        CHECK(shown.enhanced_display && shown.gamma == 100 && shown.hud_placement == Settings::HudPlacement::Original && shown.menu_contrast);
        set_original_display(shown, false);
        CHECK(shown.gamma == 130 && shown.hud_placement == Settings::HudPlacement::Custom && shown.hud_size == 150);
    }
    // Hands: what counts as pressed, a tremble evened out, a push kept, a hold made a press.
    {
        SteadyPresses p;
        CHECK(p.taken(1, 1000, 0, 0) == 1 && p.taken(0, 1010, 0, 0) == 0 && p.taken(1, 1011, 0, 0) == 1);  // (0 and 0: as it is)
        SteadyPresses slow;
        CHECK(slow.taken(5, 1000, 80, 0) == 0 && slow.taken(5, 1079, 80, 0) == 0 && slow.taken(5, 1080, 80, 0) == 5 && slow.taken(4, 1081, 80, 0) == 4);
        SteadyPresses once;
        CHECK(once.taken(1, 1000, 0, 200) == 1 && once.taken(0, 1100, 0, 200) == 0);
        CHECK(once.taken(1, 1150, 0, 200) == 0 && once.taken(1, 1900, 0, 200) == 0);  // the tremble's press, for as long as it's held
        CHECK(once.taken(0, 1910, 0, 200) == 0 && once.taken(1, 1920, 0, 200) == 1);  // (counted from the press that was taken)
        SteadyStick still;
        float x = 0.5f, y = 0;
        still.follow(&x, &y, 1000, 50);
        CHECK(x == 0.5f);
        x = 1.0f, still.follow(&x, &y, 1016, 50);
        CHECK(x > 0.5f && x < 0.6f);
        for (uint64_t t = 1032; t < 3000; t += 16) x = 0, y = 0, still.follow(&x, &y, t, 50);
        CHECK(x == 0 && y == 0);
        x = 0.3f, still.follow(&x, &y, 3016, 0);
        CHECK(x == 0.3f);
        KeptPush k;
        int16_t sx = 20000, sy = -20000;
        k.apply(false, &sx, &sy), k.apply(true, &sx, &sy);
        sx = sy = 0, k.apply(false, &sx, &sy);
        CHECK(sx == 20000 && sy == -20000);
        sx = -32767, sy = 0, k.apply(false, &sx, &sy);  // turned
        sx = -12000, sy = 0, k.apply(false, &sx, &sy);  // (the stick on its way back slows nothing)
        CHECK(sx == -32767 && sy == 0);
        sx = sy = 0, k.apply(true, &sx, &sy);
        CHECK(sx == 0 && sy == 0 && !k.on());
        k.apply(false, &sx, &sy), k.apply(true, &sx, &sy);
        CHECK(sx == 0 && sy == 32767);  // no push: ahead
        Latch l;
        CHECK(!l.apply(false) && l.apply(true) && l.apply(true) && l.apply(false) && !l.apply(true) && !l.apply(false));
    }
    // Back held alone opens the menu once; with Start it is the pair's.
    {
        qilin::MenuShortcut m;
        CHECK(!m.button(1, false, true, false, true) && !m.back_held(1000, 1000) && !m.back_held(1999, 1000) && m.back_held(2000, 1000) && !m.back_held(4000, 1000));
        m.button(1, false, false, true, true), m.button(1, false, true, false, true);
        CHECK(!m.back_held(5000, 1000) && !m.back_held(5900, 1000));
        CHECK(m.button(1, true, true, false, true) && !m.back_held(9000, 1000));
    }
    // What is spoken, as Windows' voice takes it.
    CHECK(speech_markup("Tom & <b>", 3) == "<lang langid=\"407\">Tom &amp; &lt;b&gt;</lang>");
    CHECK(speech_rate(100) == 0 && speech_rate(300) == 10 && speech_rate(34) == -10 && speech_rate(50) == -6);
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
        s.brightness = 120, s.contrast = 85, s.gamma = 140, s.saturation = 0;
        s.colour_aid = Settings::ColourAid::Tritanopia;
        s.ambient_occlusion = 60, s.glow = 35, s.beside = 45, s.own_buttons = true, s.smooth_hud = true;
        s.vsync = false;
        s.adaptive_vsync = true;
        s.own_rotation = true;
        s.exclusive_fullscreen = false;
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
        s.hud_size = 150;
        s.frame_limit = 117, s.unfocused_limit = 15;
        s.texture_pack_size = 2048;
        s.rumble = false;
        s.rumble_strength = 35;
        s.stick_deadzone = 12;
        s.keys[kCtlA] = {"Z", "Return"};
        s.keys[kCtlBlack].clear();
        s.volume = 5;
        s.mute_unfocused = true;
        s.music_volume = 40, s.effects_volume = 90, s.speech_volume = 95, s.movie_volume = 70;
        s.show_sounds = true;
        s.balance = -35;
        s.mono = s.night_mode = s.headphones = true;
        s.sound_delay = 120;
        s.channels = 6;
        s.sound_device = "USB interface";
        s.language = 4;
        std::vector<std::string> warnings;
        const Settings b = parse_settings(std::string("\xEF\xBB\xBF") + settings_text(s), warnings);  // read past an editor's byte-order mark
        CHECK(warnings.empty());
        CHECK(b.fullscreen && b.scaling == Settings::Scaling::Integer && b.smooth && b.fsr && b.sharpness == 35 && b.smaa);
        CHECK(b.look == Settings::Look::Crt && b.scanlines == 10 && b.mask == 90 && !b.vsync);
        CHECK(b.brightness == 120 && b.contrast == 85 && b.gamma == 140 && b.saturation == 0 && b.colour_aid == Settings::ColourAid::Tritanopia);
        CHECK(b.adaptive_vsync && b.own_rotation && !b.exclusive_fullscreen && Settings{}.exclusive_fullscreen);
        CHECK(b.fsr3 == Settings::Fsr3::Off);
        CHECK(b.ambient_occlusion == 60 && b.glow == 35 && b.beside == 45 && b.own_buttons && b.smooth_hud);
        {  // The effects aren't the console's: off as the game starts and while Original shows its picture, the player's again after.
            const Settings fresh = default_settings();
            CHECK(!fresh.ambient_occlusion && !fresh.glow && !fresh.beside && !fresh.own_buttons && !fresh.smooth_hud);
            Settings shown = b;
            set_original_display(shown, true);
            CHECK(!shown.ambient_occlusion && !shown.glow && !shown.beside && !shown.smooth_hud);
            set_original_display(shown, false);
            CHECK(shown.ambient_occlusion == 60 && shown.glow == 35 && shown.beside == 45 && shown.smooth_hud);
        }
        // FSR 3 is the anti-aliasing, in its mode (either key first), and SMAA's off with it.
        const Settings f = parse_settings("[display]\nfsr3_mode = balanced\nantialiasing = fsr3\n", warnings);
        CHECK(warnings.empty() && f.fsr3 == Settings::Fsr3::Balanced && !f.smaa);
        CHECK(parse_settings(settings_text(f), warnings).fsr3 == Settings::Fsr3::Balanced);
        CHECK(parse_settings("[display]\nantialiasing = fsr3\n", warnings).fsr3 == Settings::Fsr3::Native);
        CHECK(parse_settings("[display]\nfsr3_frame_generation = on\n", warnings).fsr3_fg);
        CHECK(parse_settings("[display]\nfsr3_mode = performance\n", warnings).fsr3 == Settings::Fsr3::Off);
        CHECK(warnings.empty());
        CHECK(b.frame_rate == Settings::FrameRate::Unlimited && !b.low_latency && b.performance_overlay && b.anisotropy == 16 && b.draw_distance == 16);
        CHECK(!b.texture_packs && b.dump_textures && b.texture_pack_size == 2048);
        CHECK(b.hud_size == 150 && b.frame_limit == 117 && b.unfocused_limit == 15);
        CHECK(b.aspect_w == 21 && b.aspect_h == 9 && b.resolution == 3 && b.hud == Settings::Hud::Middle);
        CHECK(b.hud_placement == Settings::HudPlacement::Custom && b.hud_inset_x == 5 && b.hud_inset_y == 25);
        CHECK(!b.rumble && b.rumble_strength == 35 && b.stick_deadzone == 12);
        CHECK(b.keys[kCtlA] == std::vector<std::string>({"Z", "Return"}) && b.keys[kCtlBlack].empty());
        CHECK(b.music_volume == 40 && b.effects_volume == 90 && b.speech_volume == 95 && b.show_sounds && b.movie_volume == 70 && b.balance == -35);
        CHECK(b.mono && b.night_mode && b.headphones && b.sound_delay == 120);
        CHECK(parse_settings("[sound]\nvolume = 200\nbalance = 100\n", warnings).volume == 200 && warnings.empty());
        // A file from before the voices had their own: they were with the effects. Either order otherwise.
        CHECK(parse_settings("[sound]\neffects_volume = 30\n", warnings).speech_volume == 30);
        CHECK(parse_settings("[sound]\nspeech_volume = 80\neffects_volume = 30\n", warnings).speech_volume == 80 && warnings.empty());
        for (const char* bad : {"speech_volume = 101", "balance = -101", "balance = --5", "balance = -", "delay = 19", "music_volume = 101", "volume = 201"}) {
            std::vector<std::string> refused;
            CHECK(settings_text(parse_settings(std::string("[sound]\n") + bad + "\n", refused)) == settings_text(default_settings()));
            CHECK(refused.size() == 1);
        }
        CHECK(b.volume == 5 && b.mute_unfocused && b.channels == 6 && b.sound_device == "USB interface" && b.language == 4);
        CHECK(settings_text(b) == settings_text(s));
    }
    // [comfort]: the game as it was made by default; every setting survives the
    // round trip, and a value out of its range is named and left alone.
    {
        std::vector<std::string> warnings;
        const std::string changed = "[comfort]\ngame_speed = 80\ndamage_taken = 50\nreaper_time = 200\nmessage_time = 300\n"
                                    "button_scene_time = 150\nbutton_scene_penalty = off\nbutton_scene_auto = on\nhold_to_shake = on\n"
                                    "camera_shake = 0\ncamera_turn_speed = 60\nsteady_lights = on\nshow_health = on\n"
                                    "skip_cutscenes = on\nquick_transitions = on ; a note\nskip_intro = on\n"
                                    "button_scene_fail = off\nscare_flash = off\nshow_hud = off\n"
                                    "damage_dealt = 150\ncamera_follow = 0\ncamera_distance = 125\ncamera_height = 200\nmark_ghouls = on\nscene_clock = on\nmedal_in_reach = on\n"
                                    "show_way = stuck\n"
                                    "show_book = on\n"
                                    "fight_auto = on\n";
        const Settings made = parse_settings("", warnings);
        CHECK(made.button_fail && made.scare_flash && made.show_hud && !made.skip_intro);
        CHECK(made.damage_dealt == 100 && made.camera_follow == 100 && made.camera_distance == 100 && made.camera_height == 100 && !made.mark_ghouls && !made.scene_clock && !made.medal_in_reach);
        CHECK(made.show_way == Settings::ShowWay::Off && !made.show_book && !made.fight_auto);
        const Settings s = parse_settings(settings_text(parse_settings(changed, warnings)), warnings);
        CHECK(warnings.empty());
        CHECK(s.game_speed == 80 && s.damage_taken == 50 && s.reaper_time == 200 && s.message_time == 300 && s.button_time == 150);
        CHECK(!s.button_penalty && s.button_auto && s.hold_to_shake && s.camera_shake == 0 && s.camera_turn_speed == 60);
        CHECK(s.steady_lights && s.show_health && s.skip_cutscenes && s.quick_transitions && s.skip_intro);
        CHECK(!s.button_fail && !s.scare_flash && !s.show_hud);
        CHECK(s.damage_dealt == 150 && s.camera_follow == 0 && s.camera_distance == 125 && s.camera_height == 200 && s.mark_ghouls && s.scene_clock && s.medal_in_reach);
        CHECK(s.show_way == Settings::ShowWay::Stuck && s.show_book && s.fight_auto);
        CHECK(parse_settings("[comfort]\nshow_way = always\n", warnings).show_way == Settings::ShowWay::Always && warnings.empty());
        const Settings bad = parse_settings("[comfort]\ngame_speed = 40\ndamage_taken = 101\ncamera_shake = 101\ndamage_dealt = 50\ncamera_distance = 50\n", warnings);
        CHECK(warnings.size() == 5 && bad.damage_dealt == 100 && bad.camera_distance == 100 && bad.game_speed == 100 && bad.damage_taken == 100 && bad.camera_shake == 100);
    }
    // [saves]: written and read back, the folder's case, spaces and " ;" kept.
    {
        Settings s = default_settings();
        CHECK(s.backup_saves && s.backup_folder.empty());
        s.backup_saves = false;
        s.backup_folder = "D:\\My Cloud ; two\\Saves #1";
        std::vector<std::string> warnings;
        const Settings b = parse_settings(settings_text(s), warnings);
        CHECK(warnings.empty() && !b.backup_saves && b.backup_folder == s.backup_folder);
        CHECK(!parse_settings("[Saves]\nBackup = Off ; not here\n", warnings).backup_saves && warnings.empty());
    }
    // Lines that can't be read: each named, each left at its default, the rest still read.
    {
        std::vector<std::string> warnings;
        const Settings d = default_settings();
        const Settings s = parse_settings("[display]\nvsync = maybe\nanisotropy = 99\nnonsense\nsharpness = 50\n"
                                          "[sound]\nvolume = 201\nchannels = 4\n[console]\nlanguage = 9\n[nowhere]\nkey = 1\n",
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
        CHECK(aspect_ratio(s, 1.34f) == 4.0f / 3.0f);  // the console's shape is exact
        {
            // 21:9 fills the screens sold as that, which aren't quite 64:27; not a 16:9 one, nor with no screen known.
            Settings wide = s;
            wide.aspect_w = 64, wide.aspect_h = 27;
            for (const float screen : {2560.0f / 1080, 3440.0f / 1440, 3840.0f / 1600}) CHECK(aspect_ratio(wide, screen) == screen);
            for (const float screen : {16.0f / 9, 32.0f / 9, 0.0f}) CHECK(aspect_ratio(wide, screen) == 64.0f / 27);
            wide.aspect_w = 16, wide.aspect_h = 9;
            CHECK(aspect_ratio(wide, 1366.0f / 768) == 1366.0f / 768 && aspect_ratio(wide, 1.6f) == 16.0f / 9);
        }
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
        (void)parse_settings("volume = 3\n[sound]\nvolume = 250\nchannels = 4\n[display]\nvsink = on\nvsync = maybe\n[audio]\nvolume = 5\n",
                             warnings);
        CHECK(warnings.size() == 6);
        if (warnings.size() == 6) {
            CHECK(has(warnings[0], "line 1: ") && has(warnings[0], "before any [section]"));
            CHECK(has(warnings[1], "line 3: ") && has(warnings[1], "0-200 expected"));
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
        CHECK(has(text, "\n[network]\nPort = 1234\n") && !has(text, "volume = loud"));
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
        CHECK(s.pause_phone && !s.cool_when_hot);
        s.pause_phone = false, s.cool_when_hot = true;
        warnings.clear();
        back = parse_settings(settings_text(s), warnings);
        CHECK(warnings.empty() && !back.pause_phone && back.cool_when_hot);
        s.touch_controls = Settings::TouchShown::Never, s.touch_size = 150, s.touch_opacity = 80, s.touch_height = 0;
        back = parse_settings(settings_text(s), warnings);
        CHECK(warnings.empty() && back.touch_controls == Settings::TouchShown::Never && back.touch_size == 150 && back.touch_opacity == 80 && back.touch_height == 0);
        back = parse_settings("[controls]\ntouch_controls = some\ntouch_size = 201\ntouch_opacity = 9\ntouch_height = 101\n", warnings);
        CHECK(warnings.size() == 4 && back.touch_controls == Settings::TouchShown::Auto && back.touch_height == 35);
    }
    // The controller drawn on an iPhone's or iPad's screen: every control on
    // it and clear of the others, at every size and height, and what a finger
    // on each presses.
    {
        using qilin::ui::TouchControls;
        for (const auto& [w, h] : {std::pair{780.0f, 369.0f}, {667.0f, 354.0f}, {1180.0f, 800.0f}, {1366.0f, 1004.0f}, {600.0f, 720.0f}, {320.0f, 480.0f}})
            for (const uint32_t size : {50u, 100u, 200u})
                for (const uint32_t height : {0u, 35u, 100u}) {
                    TouchControls t;
                    t.place(10, 20, w, h, size, height);
                    const auto& all = t.controls();
                    for (size_t i = 0; i < all.size(); ++i) {
                        CHECK(all[i].x - all[i].radius >= 9.9f && all[i].x + all[i].radius <= 10.1f + w && all[i].y - all[i].radius >= 19.9f &&
                              all[i].y + all[i].radius <= 20.1f + h);
                        for (size_t k = 0; size <= 100 && k < i; ++k)
                            CHECK(std::hypot(all[i].x - all[k].x, all[i].y - all[k].y) >= all[i].radius + all[k].radius - 0.1f);
                    }
                }
        TouchControls t;
        t.place(0, 0, 1180, 800, 100, 35);
        const auto at = [&](size_t i) { return t.controls()[i]; };
        CHECK(at(0).y > 400 && at(0).y < 650);  // an iPad's stick by the hand that holds its side, not in its corner
        bool menu = false;
        CHECK(!t.down(1, 590, 400, &menu) && t.down(2, at(0).x + at(0).radius * 2 / 3, at(0).y, &menu) && t.down(3, at(7).x, at(7).y, &menu) && !menu);
        auto in = t.inputs();
        CHECK(in[kCtlA] == 32767 && in[kCtlLeftStickRight] > 21000 && in[kCtlLeftStickRight] < 22700 && in[kCtlLeftStickLeft] == 0 && in[kCtlLeftStickUp] == 0);
        CHECK(t.move(2, at(0).x, at(0).y - 500) && !t.move(1, 0, 0) && t.inputs()[kCtlLeftStickUp] == 32767);
        CHECK(t.up(2) && !t.up(2) && t.inputs()[kCtlLeftStickUp] == 0 && t.inputs()[kCtlA] == 32767);
        CHECK(t.down(4, at(6).x - at(6).radius * 0.8f, at(6).y, &menu) && t.inputs()[kCtlLeft] == 32767 && t.inputs()[kCtlUp] == 0);
        CHECK(t.down(5, at(13).x, at(13).y, &menu) && menu && t.release_all() && !t.release_all() && t.inputs()[kCtlA] == 0);
    }
    // The iPad app's own messages: in every language, with the places English has.
    for (const auto& row : kIosTexts)
        for (const char* said : row) {
            CHECK(said && *said);
            for (const char* place : {"{0}", "{1}"}) CHECK(std::string_view(row[0]).contains(place) == std::string_view(said).contains(place));
        }
    CHECK(ios_text(IosText::NoStart, "de", "X", "2") == "Das Spiel konnte nicht starten (2)." && ios_text(IosText::Quit, "nl") == "Quit");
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
        const fs::path folder = qilin::test::temp_place("qilin-ghoulies-settings-backup");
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
    // The picture's levels are the console's under Original, and back after it;
    // limits and replacement sizes that aren't ones are named and left.
    {
        std::vector<std::string> warnings;
        Settings s = parse_settings("[display]\nbrightness = 80\ngamma = 150\nframe_limit = 29\nframe_limit = off\nunfocused_limit = 30\n"
                                    "texture_pack_size = 1024\ntexture_pack_size = 1000\ntexture_pack_size = 256\nhud_size = 201\n", warnings);
        CHECK(warnings.size() == 4 && has(warnings[0], "0 or 30-500") && has(warnings[1], "0, 512, 1024"));
        CHECK(s.frame_limit == 0 && s.unfocused_limit == 30 && s.texture_pack_size == 1024 && s.hud_size == 100);
        const std::string mine = settings_text(s);
        set_original_display(s, true);
        CHECK(s.brightness == 100 && s.contrast == 100 && s.gamma == 100 && settings_text(s) == mine);
        set_original_display(s, false);
        CHECK(s.brightness == 80 && s.gamma == 150 && settings_text(s) == mine);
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
        const fs::path base = qilin::test::temp_place("qilin-ghoulies-settings-link");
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
        const fs::path base = qilin::test::temp_place(fs::path(u8"qilin-ghoulies-テスト-éè"));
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
        CHECK(std::distance(fs::directory_iterator(folder), fs::directory_iterator()) == 2);  // (and .last)
        {
            // Full of zeros after a power cut: the last start's settings again, the damaged file kept.
            const auto damaged_folder = base / "damaged";
            fs::create_directories(damaged_folder, ec);
            CHECK(atomic_write(settings_file(damaged_folder), first_contents) && load_settings(damaged_folder).volume == 5);
            CHECK(atomic_write(settings_file(damaged_folder), std::string(first_contents.size(), '\0')));
            CHECK(load_settings(damaged_folder).volume == 5 && load_settings(damaged_folder).sharpness == 35);
            CHECK(fs::exists(damaged_folder / "ghoulies.ini.damaged"));
        }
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
    {
        // The menu's words: each phrase in every language, with the same
        // places to fill in (a %s too few reads memory that isn't there),
        // only letters its font has, and still in the source as written (a
        // label changed there would silently be English again).
        using namespace qilin::ui;
        namespace fs = std::filesystem;
        const auto source_of = [](std::initializer_list<const char*> files) {
            std::string source;
            for (const char* file : files) {
                std::string text;
                CHECK(read_file(fs::path(QILIN_RUNTIME_SOURCE) / file, text));
                std::erase(text, '\r');
                source += text;
            }
            // Literals written in pieces, put together ("a "\n   "b").
            std::string joined;
            for (size_t i = 0; i < source.size(); ++i) {
                if (source[i] == '"' && i && source[i - 1] != '\\') {
                    size_t next = i + 1;
                    while (next < source.size() && (source[next] == ' ' || source[next] == '\n')) ++next;
                    if (next > i + 1 && next < source.size() && source[next] == '"' && source.substr(i, next - i).find('\n') != std::string::npos) {
                        i = next;
                        continue;
                    }
                }
                joined += source[i];
            }
            return joined;
        };
        const std::string pages = source_of({"ui/menu.cpp", "ui/saves_section.cpp"});
        const std::string joined = pages + source_of({"platform/settings.cpp", "ui/menu_widgets.hpp", "host/spoken_text.hpp", "host/comfort.cpp"});
        // Messages put together elsewhere, which the table has whole: each of
        // a phrase's own pieces has to be in one of these.
        const std::string elsewhere = source_of({"host/d3d.cpp", "host/play_tools.cpp", "host/texture_packs.cpp", "platform/saves.cpp"});
        const auto made_elsewhere = [&](const std::string& english) {
            static const std::regex place("\\{[0-9]\\}");
            for (std::sregex_token_iterator it(english.begin(), english.end(), place, -1), end; it != end; ++it)
                for (std::string piece = it->str(); !piece.empty(); piece.clear()) {
                    // (A sentence's end is often added by itself, "." or ")", as a word that has a plural is.)
                    while (!piece.empty() && std::string_view(".) (:").find(piece.back()) != std::string_view::npos) piece.pop_back();
                    bool found = elsewhere.find(piece) != std::string::npos;
                    for (size_t at = piece.find(' ', 1); !found && at != std::string::npos; at = piece.find(' ', at + 1))
                        found = elsewhere.find('"' + piece.substr(0, at) + '"') != std::string::npos && elsewhere.find('"' + piece.substr(at)) != std::string::npos;
                    if (!found) return false;
                }
            return true;
        };
        std::set<std::string> english, explanations;
        for (const Help& h : kHelp) {
            explanations.insert(h.text);
            CHECK(find_phrase(h.text) && help_for(h.label) == std::string_view(h.text));
        }
        const auto places = [](const std::string& text, const char* pattern) {
            std::vector<std::string> found;
            const std::regex form(pattern);
            for (std::sregex_iterator it(text.begin(), text.end(), form), end; it != end; ++it) found.push_back(it->str());
            return found;
        };
        for (const Phrase& p : kPhrases) {
            CHECK(english.insert(p.english).second);
            std::string literal;
            for (const char ch : std::string_view(p.english)) literal += ch == '"' ? "\\\"" : std::string(1, ch);
            if (!explanations.contains(p.english) && joined.find('"' + literal + '"') == std::string::npos && !made_elsewhere(p.english)) {
                std::fprintf(stderr, "not in the menu's source any more: %s\n", p.english);
                ++failures;
            }
            auto marks = places(p.english, "\\{[0-9]\\}");
            std::ranges::sort(marks);
            for (const char* other : p.other) {
                CHECK(other && *other);
                auto theirs = places(other, "\\{[0-9]\\}");
                std::ranges::sort(theirs);
                CHECK(theirs == marks && places(other, "%[a-z%]") == places(p.english, "%[a-z%]"));
                for (const char* c = other; *c; ++c) {
                    const bool pair = uint8_t(*c) == 0xC2 || uint8_t(*c) == 0xC3;
                    CHECK(uint8_t(*c) < 0x80 || pair);
                    if (pair) CHECK((uint8_t(*++c) & 0xC0) == 0x80);
                }
            }
        }
        for (const Help& h : kHelp) CHECK(joined.find('"' + std::string(h.label) + '"') != std::string::npos);
        const auto stands_for_a_setting = [](const std::string& name) {
            const bool any_end = name.ends_with('*');
            return std::ranges::any_of(default_lines(), [&](const auto& line) {
                return any_end ? line.first.starts_with(name.substr(0, name.size() - 1)) : line.first == name;
            });
        };
        // What the menu shows and has no translation: words in its source that
        // are neither in the table nor here, the same in every language or not shown.
        {
            static const std::set<std::string> kAsTheyAre = {
                "SMAA", "ZL", "ZR", "SL", "SR", "Menu", "Options", "View", "Create", "Share", "Select", "English", "Deutsch", "Fran\\xc3\\xa7", "ais", "Espa\\xc3\\xb1ol", "Italiano", "21:9 ultrawide", "32:9 super ultrawide",
                "%.1f fps  %.2f ms", "1%% low %.1f  0.1%% low %.1f", "%d ms", " Hz)", "gamecontrollerdb.txt",
                // The report's text, the log's, addresses and ImGui's names.
                "Grabbed by the Ghoulies QilinRecomp ", "\\nSystem: ", "\\nGraphics: ", "Window: ", ", full screen, ",
                " Hz\\nSettings not at their defaults:\\n", "qilin: Vulkan error %d in the settings menu\\n",
                "qilin_run: the settings can't be saved to %s\\n", "file://", "file:///", "partition1", "Settings", "pages", "keys", "hold", "letters", "QILIN_TEXT_SCALE"};
            const auto letters = [](const std::string& text) {  // two together, but for a format's and what ImGui hides
                size_t run = 0;
                for (size_t i = 0; i < text.size(); ++i) {
                    if (text[i] == '#' && i + 1 < text.size() && text[i + 1] == '#') return false;
                    if (text[i] == '\\' && i + 1 < text.size()) ++i, run = 0;
                    else if (std::isalpha(uint8_t(text[i]))) { if (++run == 2) return true; }
                    else run = 0;
                }
                return false;
            };
            // The names a section's settings go by (Fold): each stands for one of the file's at least.
            const auto names_settings = [](const std::string& text) {
                const size_t dot = text.find('.');
                return (text.starts_with("display.") || text.starts_with("controls.") || text.starts_with("sound.")) && dot + 1 < text.size() && std::islower(uint8_t(text[dot + 1]));
            };
            for (size_t i = 0; i < pages.size(); ++i) {
                if (pages[i] == '/' && i + 1 < pages.size() && pages[i + 1] == '/') i = std::min(pages.find('\n', i), pages.size());
                else if (pages[i] == '\'') i = pages.find('\'', i + (pages[i + 1] == '\\' ? 3 : 2));  // a letter, '"' among them
                else if (pages[i] == '#') i = std::min(pages.find('\n', i), pages.size());            // #include and #if
                if (i >= pages.size() || pages[i] != '"') continue;
                std::string literal;
                for (++i; i < pages.size() && pages[i] != '"'; ++i) {
                    if (pages[i] == '\\' && pages[i + 1] == '"') ++i;
                    else if (pages[i] == '\\') literal += pages[i++];
                    literal += pages[i];
                }
                if (names_settings(literal)) {
                    std::istringstream names(literal);
                    for (std::string name; std::getline(names, name, ',');) CHECK(stands_for_a_setting(name));
                    continue;
                }
                if (letters(literal) && !kAsTheyAre.contains(literal) && !english.contains(literal)) {
                    std::fprintf(stderr, "no translation in menu_phrases.inc: %s\n", literal.c_str());
                    ++failures;
                }
            }
        }
        // Each setting says what it does at the menu's foot, but for these,
        // whose names or the words beside them say all there is.
        {
            static const std::set<std::string> kPlain = {
                "##find", "Balance (left to right)", "Fade out with distance (off: they vanish at it, as the original)", "HUD size", "Horizontal inset",
                "Vertical inset", "Headphones (speaker sounds as from a room)", "Plain", "Right stick dead zone", "Rumble", "Show where sounds come from", "Shadow strength",
                "Sound kept ready", "Volume", "Waver by candles and fires (as the original)"};
            static const std::regex setting("\\b(Checkbox|SliderInt|Combo|BeginCombo|RadioButton|InputTextWithHint|slider|percent|limit|wait|pad_input_choice|pick(?:<uint32_t>)?)\\(\"([^\"]+)\"");
            for (std::sregex_iterator it(pages.begin(), pages.end(), setting), end; it != end; ++it)
                if (const std::string label = (*it)[2].str(); !help_for(label) && !kPlain.contains(label)) {
                    std::fprintf(stderr, "no explanation in menu_help.inc: %s\n", label.c_str());
                    ++failures;
                }
            // Which of the file's settings each is (menu_settings.inc), for its dot, for going back to its default
            // and for Find's "Only what I have changed"; and none of the file's is left out.
            static const std::set<std::string> kNoSetting = {  // the window's as it is, several at once, the next start's
                "##find", "Original", "Full screen (F11 or Alt+Enter)", "Screen", "Window size", "Quality", "At the next start",
                "Only what I have changed", "This kind of controller has its own buttons"};
            for (std::sregex_iterator it(pages.begin(), pages.end(), setting), end; it != end; ++it)
                if (const std::string label = (*it)[2].str(); !setting_of(label) && !kNoSetting.contains(label)) {
                    std::fprintf(stderr, "no setting named in menu_settings.inc: %s\n", label.c_str());
                    ++failures;
                }
            std::set<std::string> known, labels;
            for (const SettingOf& k : kSettingOf) {
                CHECK(labels.insert(k.label).second && joined.find('"' + std::string(k.label) + '"') != std::string::npos);
                std::istringstream names(k.names);
                for (std::string name; std::getline(names, name, ',');) {
                    CHECK(stands_for_a_setting(name));
                    for (const auto& [line, value] : default_lines())
                        if (name.ends_with('*') ? line.starts_with(name.substr(0, name.size() - 1)) : line == name) known.insert(line);
                }
            }
            for (const auto& [line, value] : default_lines())
                if (!known.contains(line) && line != "display.fullscreen") {
                    std::fprintf(stderr, "no label for it in menu_settings.inc: %s\n", line.c_str());
                    ++failures;
                }
            // The other words Find knows a setting by.
            labels.clear();
            for (const Also& a : kAlso) {
                CHECK(labels.insert(a.label).second && joined.find('"' + std::string(a.label) + '"') != std::string::npos);
                for (const char* words : a.words) CHECK(words && folded(words).find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789 '-:./") == std::string::npos);
            }
        }
        {
            const Searched aa({"Anti-aliasing", "Kantengl\xc3\xa4ttung"}), full({"Full screen (F11 or Alt+Enter)", nullptr});
            const auto finds = [](const Searched& in, const char* words) { return in.has_all(search_words(words)); };
            CHECK(finds(aa, "antialias") && finds(aa, "anti aliasing") && finds(aa, "KANTENGL\xc3\x84TTUNG") && !finds(aa, "antix"));
            CHECK(finds(full, "fullscreen") && finds(full, "screen full") && finds(full, "  Full-Screen ") && !finds(full, "full shadow"));
            CHECK(search_words("  a  b ").size() == 2 && search_words(" ").empty());
            CHECK(std::string(also_called(Lang::German, "Frame rate")).find("ruckeln") != std::string::npos && !also_called(Lang::English, "no such words"));
        }
        {
            std::set<std::string> names;
            for (const Phrase& p : kKeyWords) {
                CHECK(names.insert(p.english).second);
                for (const char* other : p.other) CHECK(other && *other);
            }
            CHECK(key_words(Lang::German, "Backspace") == "R\xc3\xbc" "cktaste" && key_words(Lang::Italian, "Keypad 8") == "Tast. num. 8");
            CHECK(key_words(Lang::French, "W") == "W" && key_words(Lang::English, "Space") == "Space");
            // Messages made elsewhere: whole, by sentences, and one no phrase fits.
            CHECK(translated_message(Lang::German, "Screenshot: C:/a. b/{0}.png") == "Bildschirmfoto: C:/a. b/{0}.png");
            CHECK(translated_message(Lang::French, "Captured 12 frames to x (not packed: disk full)").find("(non compress\xc3\xa9" "es\u00a0: disk full)") != std::string::npos);
            CHECK(translated_message(Lang::Italian, "Texture packs: 12 replacements. Archives have to be extracted.") ==
                  "Pacchetti di texture: 12 sostituzioni. Gli archivi vanno estratti.");
            CHECK(translated_message(Lang::Spanish, "Something new. And more.") == "Something new. And more.");
        }
        CHECK(menu_lang(0, 4) == Lang::French && menu_lang(1, 4) == Lang::English && menu_lang(0, 7) == Lang::English);
        CHECK(std::string(translated(Lang::German, "Shadows")) == "Schatten" && std::string(translated(Lang::German, "no such words")) == "no such words");
        CHECK(fill("{1} for {0}, {2}", {"a", "b"}) == "b for a, {2}");
        CHECK(found_in("\xc3\x89" "cran", "ecran") && found_in("Shadow distance", "dist") && !found_in("Shadow", "hud"));
    }
    {
        // The controls' newer settings: kept by the file, refused out of range.
        Settings s = default_settings();
        std::vector<std::string> notes;
        CHECK(s.stick_curve == 100 && s.trigger_full == 100 && !s.stick_outer && !s.trigger_deadzone && !s.right_stick_deadzone && !s.mouse_stick);
        s.right_stick_deadzone = 0, s.stick_outer = 7, s.stick_curve = 150, s.trigger_deadzone = 9, s.trigger_full = 55;
        s.fight_keys = {"G", "Mouse Left"}, s.fight_button = kCtlBlack, s.damage_taken = 0, s.reaper_time = 1000;
        s.mouse_stick = true, s.mouse_speed = 220, s.walk_keys = {"C", ","}, s.menu_language = 4, s.menu_contrast = true;
        s.hold[kCtlLeftTrigger] = Hold::Toggle, s.hold[kCtlA] = s.hold[kCtlRightThumb] = Hold::Repeat;
        s.pad[kCtlX] = Control(kExtraPaddle2), s.pad[kCtlY] = kControlCount;
        s.keys[kCtlB] = {"Mouse Right"};
        const Settings b = parse_settings(settings_text(s), notes);
        CHECK(notes.empty() && b.right_stick_deadzone == 0u && b.stick_outer == 7 && b.stick_curve == 150 && b.trigger_deadzone == 9 && b.trigger_full == 55);
        // The menu's F keys step aside for a key given to any row of its table.
        Settings given = default_settings();
        given.keys[kCtlA].push_back("f10"), given.fight_keys = {"F8"}, given.walk_keys = {"F6"};
        CHECK(key_given(given, "F10") && key_given(given, "F8") && key_given(given, "F6") && !key_given(given, "F2") && !key_given(s, "F8"));
        CHECK(b.fight_keys == s.fight_keys && b.fight_button == kCtlBlack && !b.damage_taken && b.reaper_time == 1000);
        CHECK(b.mouse_stick && b.mouse_speed == 220 && b.walk_keys == s.walk_keys && b.menu_language == 4 && b.menu_contrast);
        CHECK(b.hold == s.hold && b.pad == s.pad && b.keys[kCtlB] == s.keys[kCtlB]);
        CHECK(mouse_button_from_name("mouse wheel up") == kWheelUp && std::string(mouse_button_name(kWheelDown)) == "Mouse Wheel Down");
        CHECK(mouse_button_from_name("mouse right") == 3 && !mouse_button_from_name("M") && !mouse_button_name(6) && !mouse_button_name(0));
        const Settings bad = parse_settings("[controls]\nstick_curve = 20\nright_stick_deadzone = 51\ntoggled = left_stick_up\nrepeated = a, zz\n"
                                            "[controller]\na = paddle9\n[display]\nmenu_language = klingon\n", notes);
        CHECK(notes.size() == 6 && bad.stick_curve == 100 && !bad.right_stick_deadzone && bad.hold == default_settings().hold &&
              bad.pad == default_pad_map() && !bad.menu_language);

        // The laptop's limit, the shared controllers, one hand's stick, the gyroscope, and a kind's own layout.
        {
            Settings l = default_settings();
            std::vector<std::string> said;
            CHECK(!l.battery_limit && !l.stick_direct && !l.shared_controllers && l.stick_shift == kControlCount && l.gyro == Settings::Gyro::Off &&
                  l.own_pads.empty());
            l.battery_limit = 40, l.stick_direct = l.shared_controllers = true, l.stick_shift = Control(kExtraPaddle4);
            l.gyro = Settings::Gyro::Left, l.gyro_speed = 250, l.gyro_button = kCtlLeftTrigger;
            l.own_pads["057e:2009"] = default_pad_map();
            change_pad(l.own_pads["057e:2009"], PadChange::SwapFaces);
            l.unknown = {{"controller 057e:2009", "newer = 1"}};
            Settings r = parse_settings(settings_text(l), said);
            CHECK(said.size() == 1 && r.unknown == l.unknown);  // (the newer version's line)
            CHECK(r.battery_limit == 40 && r.stick_direct && r.shared_controllers && r.stick_shift == l.stick_shift);
            CHECK(r.gyro == l.gyro && r.gyro_speed == 250 && r.gyro_button == kCtlLeftTrigger && r.own_pads == l.own_pads && r.pad == default_pad_map());
            CHECK(settings_text(r) == settings_text(l));
            default_controls(r);
            CHECK(r.own_pads.empty() && r.gyro == Settings::Gyro::Off && r.battery_limit == 40);
            said.clear();
            r = parse_settings("[display]\nbattery_limit = 14\n[controls]\ngyro = up\nstick_shift = jump\n[Controller 057E:2009]\na = b ; swapped\n"
                               "[controller pad]\na = b\n", said);
            CHECK(said.size() == 4 && !r.battery_limit && r.gyro == Settings::Gyro::Off && r.stick_shift == kControlCount);
            CHECK(r.own_pads.size() == 1 && r.own_pads["057e:2009"][kCtlA] == kCtlB && r.own_pads["057e:2009"][kCtlB] == kCtlB && r.pad[kCtlA] == kCtlA);
        }

        // The backups' folder as it is typed, quoted or not, and as the file writes it.
        for (const char* typed : {"C:\\Users\\new\\table", "\"C:\\Users\\new\\table\"", "\"C:\\\\Users\\\\new\\\\table\""}) {
            std::vector<std::string> none;
            const Settings f = parse_settings(std::string("[saves]\nfolder = ") + typed + "\n", none);
            CHECK(none.empty() && f.backup_folder == "C:\\Users\\new\\table");
            CHECK(parse_settings(settings_text(f), none).backup_folder == f.backup_folder && none.empty());
        }

        // A page back to its defaults, the others and a newer version's lines kept.
        s.volume = 12, s.vsync = false, s.menu_text_size = 150, s.fullscreen = true, s.unknown = {{"display", "newer = 1"}};
        Settings page = s;
        default_display(page);
        CHECK(page.vsync && page.menu_text_size == 150 && page.menu_language == 4 && page.menu_contrast && page.fullscreen);
        CHECK(page.volume == 12 && page.stick_curve == 150 && page.hold == s.hold && page.unknown == s.unknown);
        page = s;
        default_controls(page);
        CHECK(page.stick_curve == 100 && page.walk_keys.empty() && page.pad == default_pad_map() && page.hold == default_settings().hold);
        CHECK(page.keys[kCtlB] == default_settings().keys[kCtlB] && !page.vsync && page.volume == 12);
        page = s;
        set_original_display(page, true);  // while Original is ticked: still so after
        default_sound(page);
        CHECK(page.volume == 100 && page.enhanced_display && !page.enhanced_display->vsync && page.resolution == 1);
    }
    {
        // The presets know themselves, and leave the picture's shape alone.
        Settings s = default_settings();
        CHECK(preset_of(s) == Preset::Default);
        s.aspect_w = 4, s.aspect_h = 3, s.frame_rate = Settings::FrameRate::Original;
        for (const Preset p : {Preset::Fast, Preset::Fine, Preset::Default}) {
            apply_preset(s, p);
            CHECK(preset_of(s) == p && s.aspect_w == 4 && s.frame_rate == Settings::FrameRate::Original);
        }
        s.anisotropy = 4;
        CHECK(preset_of(s) == Preset::None);
        // No ready-made layout has a key on two controls, or leaves one without.
        for (const KeyLayout l : {KeyLayout::Default, KeyLayout::NoKeypad, KeyLayout::LeftHanded, KeyLayout::Mouse}) {
            s.walk_keys = {"Space", "V"}, s.fight_keys = {"Space", "G"};
            apply_key_layout(s, l);
            CHECK(shared_keys(s).empty() && s.mouse_stick == (l == KeyLayout::Mouse) && s.walk_keys == std::vector<std::string>{"V"} && s.fight_keys == std::vector<std::string>{"G"});
            for (const auto& list : s.keys) CHECK(!list.empty() && !key_reserved(list[0]));
        }
        {
            // Keyboard and mouse in one step: kept by the file, and back to what was there; after a new start to the default keys.
            Settings t = default_settings();
            CHECK(!t.mouse_camera && !t.mouse_invert && !t.mouse_menus && !t.fight_ahead && !plays_with_mouse(t));
            t.keys[kCtlA] = {"P"}, t.fight_keys = {"U"}, t.mouse_stick = true;
            const std::string before = settings_text(t);
            play_with_mouse(t);
            CHECK(plays_with_mouse(t) && mouse_turns_camera(t) && mouse_works_menus(t) && t.fight_ahead && !t.mouse_stick && t.own_buttons && shared_keys(t).empty());
            for (const auto& list : t.keys) CHECK(!list.empty() && !key_reserved(list[0]));
            t.mouse_invert = true;
            std::vector<std::string> said;
            Settings read = parse_settings(settings_text(t), said);
            CHECK(said.empty() && settings_text(read) == settings_text(t) && read.mouse_invert && plays_with_mouse(read));
            t.mouse_invert = false;
            play_with_mouse(t);
            CHECK(settings_text(t) == before && !t.before_mouse);
            read.mouse_invert = false, play_with_mouse(read);
            CHECK(settings_text(read) == settings_text(default_settings()));
            play_with_mouse(read), apply_key_layout(read, KeyLayout::Default);
            CHECK(settings_text(read) == settings_text(default_settings()));
            t.mouse_camera = true, t.frame_rate = Settings::FrameRate::Original;
            CHECK(!mouse_turns_camera(t));
        }
        for (const PadChange c : {PadChange::SwapSticks, PadChange::SwapFaces, PadChange::InvertRightY, PadChange::InvertRightX}) {
            Settings t = default_settings();
            change_pad(t.pad, c);
            CHECK(t.pad != default_pad_map());
            change_pad(t.pad, c);
            CHECK(t.pad == default_pad_map());
        }
        {
            // The camera on the right stick: whichever way round, and back.
            Settings t = default_settings();
            turn_with_stick(t.pad, t.fight_button);
            CHECK(stick_turns_camera(t.pad) && t.pad[kCtlRightStickUp] == kControlCount && t.pad[kCtlRightStickLeft] == kControlCount && t.fight_button == kCtlRightTrigger);
            std::swap(t.pad[kCtlLeftTrigger], t.pad[kCtlRightTrigger]);
            turn_with_stick(t.pad, t.fight_button);
            CHECK(t.pad == default_pad_map() && t.fight_button == kControlCount);
            t.fight_button = kCtlBlack;  // (the player's own stays)
            turn_with_stick(t.pad, t.fight_button);
            turn_with_stick(t.pad, t.fight_button);
            CHECK(t.fight_button == kCtlBlack);
        }
        {
            // What a message names.
            using qilin::ui::controls_named;
            const auto is = [](std::string_view message, std::initializer_list<qilin::ui::NamedControl> named) { return controls_named(message) == std::vector<qilin::ui::NamedControl>(named); };
            CHECK(is("Crivens: Press the A Button to pick up a weapon and move the Right Thumbstick. The Right Thumbstick, mind!", {{kCtlA, "A"}, {kCtlRightStickUp, "Right Thumbstick"}}));
            CHECK(is("Drücken Sie A, um eine Waffe aufzuheben, und bewegen Sie den rechten Ministick", {{kCtlA, "A"}, {kCtlRightStickUp, "rechter Ministick"}}));
            CHECK(is("en appuyant sur la touche B. Le stick analogique gauche", {{kCtlB, "B"}, {kCtlLeftStickUp, "stick analogique gauche"}}));
            CHECK(is("el stick anal. der. suavemente, el botón A", {{kCtlRightStickUp, "stick anal. der."}, {kCtlA, "A"}}));
            CHECK(is("il pulsante Avanti; la touche Appuyez; RESTARTED; THE BANANA Button", {}) && controls_named("").empty());
        }
    }
    {
        // Saving: a file that already says the same isn't written again; one
        // edited by hand since it was read is kept beside it. Profiles.
        namespace fs = std::filesystem;
        const fs::path folder = qilin::test::temp_place("ghoulies-settings-saving");
        std::error_code ec;
        fs::remove_all(folder, ec);
        Settings s = load_settings(folder);
        const auto long_ago = fs::file_time_type::clock::now() - std::chrono::hours(48);
        fs::last_write_time(settings_file(folder), long_ago, ec);
        const auto stamp = fs::last_write_time(settings_file(folder), ec);
        CHECK(save_settings(folder, s) && fs::last_write_time(settings_file(folder), ec) == stamp);
        s.volume = 40;
        CHECK(save_settings(folder, s) && fs::last_write_time(settings_file(folder), ec) != stamp);
        fs::path edited = settings_file(folder);
        edited += ".edited";
        CHECK(!fs::exists(edited));
        CHECK(atomic_write(settings_file(folder), "[sound]\nvolume = 77\n"));
        s.volume = 41;
        std::string kept;
        CHECK(save_settings(folder, s) && read_file(edited, kept) && has(kept, "volume = 77") && load_settings(folder).volume == 41);
        CHECK(atomic_write(settings_file(folder), "[sound]\nvolume = x\nnewer = 1\n") && load_settings(folder).lines_refused == 1);

        Settings now = default_settings();
        CHECK(!load_profile(folder, 1, now) && !save_profile(folder, 0, s) && !save_profile(folder, kProfiles + 1, s));
        s.fullscreen = true, s.language = 4;
        CHECK(save_profile(folder, 2, s));
        {
            // The keys from before "Play with keyboard and mouse", after a new start too.
            Settings t = default_settings();
            t.keys[kCtlA] = {"P"}, t.fight_keys = {"U"};
            const std::string before = settings_text(t);
            play_with_mouse(t, folder);
            std::vector<std::string> said;
            Settings again = parse_settings(settings_text(t), said);
            CHECK(said.empty() && plays_with_mouse(again) && !again.before_mouse);
            play_with_mouse(again, folder);
            CHECK(settings_text(again) == before && !std::filesystem::exists(folder / "ghoulies-before-mouse.ini"));
        }
        now.language_mask = (1u << 1) | (1u << 2);  // the Japanese disc: no French
        now.unread = true;
        const auto loaded = load_profile(folder, 2, now);
        CHECK(loaded && loaded->volume == 41 && !loaded->fullscreen && loaded->language == 1 && loaded->language_mask == now.language_mask && loaded->unread);
        fs::remove_all(folder, ec);
    }
    {
        // Single settings: which are changed, and one put back without the rest.
        Settings s = default_settings();
        CHECK(setting_lines(s) == default_lines() && default_lines().at("sound.volume") == "100" && !default_lines().contains("volume"));
        s.volume = 40, s.effects_volume = 30, s.speech_volume = 70, s.gamma = 120, s.keys[0] = {"P"}, s.unread = true;
        s.unknown.emplace_back("sound", "newer = 1");
        reset_settings(s, {"sound.effects_volume", "no.such"});
        CHECK(s.effects_volume == 100 && s.speech_volume == 70 && s.volume == 40 && s.gamma == 120 && s.keys[0] == std::vector<std::string>{"P"} && s.unread && s.unknown.size() == 1);
        reset_settings(s, {"sound.speech_volume", "sound.volume"});
        CHECK(s.speech_volume == 100 && s.volume == 100 && s.gamma == 120);
        // While Original shows the console's picture, the player's own is what changes.
        set_original_display(s, true);
        s.smooth = false;
        reset_settings(s, {"display.gamma"});
        CHECK(s.enhanced_display && s.gamma == 100 && s.enhanced_display->gamma == 100);
        set_original_display(s, false);
        CHECK(s.gamma == 100 && s.keys[0] == std::vector<std::string>{"P"});
    }
    {
        // Whole pictures: the console's is what Original shows, and kept; a
        // handheld's leaves what is larger already.
        Settings s = default_settings(), shown = default_settings();
        s.steady_lights = true, s.frame_rate = Settings::FrameRate::Display;
        apply_setup(s, Setup::Console);
        set_original_display(shown, true);
        shown.enhanced_display.reset(), shown.steady_lights = true, shown.scaling = Settings::Scaling::Fit;
        CHECK(!s.enhanced_display && settings_text(s) == settings_text(shown));
        s.menu_text_size = 200, s.battery_limit = 30;
        apply_setup(s, Setup::Handheld);
        CHECK(s.menu_text_size == 200 && s.battery_limit == 30 && s.pause_unfocused && s.hud_size == 125 && s.hud_placement == Settings::HudPlacement::Custom);
        apply_setup(s = default_settings(), Setup::Handheld);
        CHECK(s.menu_text_size == 150 && s.battery_limit == 40 && s.hud_inset_x == 2);
    }
    {
        // The file with nothing in it after a good start (a power cut), and
        // one an editor changes beside the game.
        namespace fs = std::filesystem;
        const fs::path folder = qilin::test::temp_place("ghoulies-settings-edited");
        std::error_code ec;
        fs::remove_all(folder, ec);
        fs::create_directories(folder, ec);
        CHECK(atomic_write(settings_file(folder), "[sound]\nvolume = 5\n") && load_settings(folder).volume == 5);
        CHECK(!load_settings(folder).restored && atomic_write(settings_file(folder), ""));
        Settings s = load_settings(folder);
        CHECK(s.volume == 5 && s.restored);
        CHECK(!take_edited_settings(folder, s));
        CHECK(atomic_write(settings_file(folder), "") && !take_edited_settings(folder, s));
        CHECK(atomic_write(settings_file(folder), "[sound]\nvolume = 61\nmusic_volume = loud\n"));
        set_original_display(s, true);
        s.language_mask = 2;
        const auto edited = take_edited_settings(folder, s);
        CHECK(edited && edited->volume == 61 && edited->lines_refused == 1 && edited->enhanced_display && edited->language_mask == 2);
        CHECK(fs::exists(folder / "ghoulies.ini.bak") && edited && !take_edited_settings(folder, *edited));
        // Taken up, it isn't an edit to be put aside as the menu saves.
        CHECK(edited && save_settings(folder, *edited) && !fs::exists(folder / "ghoulies.ini.edited"));
        fs::remove_all(folder, ec);
    }
    if (failures) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("all settings tests passed\n");
    return 0;
}
