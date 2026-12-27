// The settings file: what is written reads back the same, every key is
// there, and a line that can't be read is named and left at its default.
// No window, no game files. (platform_tests has the settings file's
// replacement, the HUD's placement, the dead zone and the rumble's strength.)
// From BarbieWildHorseRescue-QilinRecomp's settings_tests.
#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <limits>
#include <map>
#include <mutex>
#include <regex>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>
#include <utility>

#include <thread>

#if defined(_WIN32)
#include <share.h>
#endif

#include "../../tests/temp_folder.hpp"
#include "file_store.hpp"
#include "file_worker.hpp"
#include "gfx/card_choice.hpp"
#include "ios_texts.hpp"
#include "path.hpp"
#include "settings.hpp"
#include "speech.hpp"
#include "steady_hands.hpp"
#include "ui/goals.hpp"
#include "ui/room_rules.hpp"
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

// A named check: these two run a story each.
void named(bool ok, const char* what) {
    if (ok) return;
    std::fprintf(stderr, "settings_tests: failed: %s\n", what);
    ++failures;
}
// The menu's Back+Start (menu_shortcut.hpp): neither button reaches the game
// on the way to the menu, a lone press still does (a little late), and a tap
// shorter than the wait isn't lost.
void shortcut_checks() {
    using qilin::MenuShortcut;
    const auto shortcut = named;
    constexpr unsigned back = MenuShortcut::kBack, start = MenuShortcut::kStart;
    {
        MenuShortcut m;
        shortcut(!m.button(1, true, true, false, true, 1000), "Start alone doesn't open the menu");
        shortcut(m.game_buttons(1, start, 1000) == 0, "the chord's first button is kept from the game");
        shortcut(m.game_buttons(1, start, 1100) == 0, "... while the other may still come");
        shortcut(m.button(1, false, true, false, true, 1120), "Back then opens the menu");
        shortcut(m.game_buttons(1, start | back, 1130) == 0, "neither button reaches the game");
        shortcut(m.game_buttons(1, start | back, 5000) == 0, "... however long they're held");
        m.button(1, true, false, true, true, 5100);
        shortcut(m.game_buttons(1, back, 5110) == 0, "Back still held after Start is let go: still hidden");
        m.button(1, false, false, true, true, 5200);
        shortcut(m.game_buttons(1, 0, 5210) == 0, "both let go");
        shortcut(m.game_buttons(1, start, 6000) == start, "a later press is the game's again (no state left)");
    }
    {
        MenuShortcut m;
        m.button(2, true, true, false, true, 0);
        shortcut(m.game_buttons(2, start, 10) == 0, "Start pressed at time 0 is held back");
        shortcut(m.game_buttons(2, start, MenuShortcut::kChordMs) == start, "a lone Start reaches the game after the wait");
        m.button(2, true, false, false, true, 400);
        shortcut(m.game_buttons(2, 0, 410) == 0, "and is let go as usual");
    }
    {
        MenuShortcut m;
        m.button(3, true, true, false, true, 2000);
        shortcut(m.game_buttons(3, start, 2010) == 0, "a quick tap: held back");
        m.button(3, true, false, false, true, 2040);
        shortcut(m.game_buttons(3, 0, 2050) == start, "the tap is still delivered after it's let go");
        shortcut(m.game_buttons(3, 0, 2040 + MenuShortcut::kTapMs) == 0, "for a moment only");
    }
    {
        MenuShortcut m;
        shortcut(m.button(4, false, true, false, true, 0) == false && m.button(4, true, true, false, true, 30), "Back then Start opens");
        shortcut(m.game_buttons(4, back | start, 40) == 0, "Back first is not seen by the game either");
    }
    {
        MenuShortcut m;
        shortcut(m.button(5, true, true, true, true, 0), "with the menu open, Start alone closes it");
        shortcut(m.game_buttons(5, start, 10) == 0 && m.game_buttons(5, start, 1000) == 0,
              "the Start that closed the menu doesn't press Start in the game");
        m.button(5, true, false, false, true, 1100);
        shortcut(m.game_buttons(5, 0, 1110) == 0, "let go");
    }
    {
        MenuShortcut m;
        m.button(6, true, true, false, false, 0);  // not allowed (another window has the focus, a binding is being set)
        shortcut(m.game_buttons(6, start, 10) == start, "when the shortcut can't fire, nothing is held back");
    }
    {
        MenuShortcut m;
        m.button(7, true, true, false, true);  // a caller without times
        shortcut(m.button(7, false, true, false, true), "without times: the chord still opens the menu");
        shortcut(m.game_buttons(8, start, 0) == start, "another controller is untouched");
    }
    {
        MenuShortcut m;
        shortcut(m.game_buttons(9, start, 90) == start, "the game saw Start before the menu heard of it");
        m.button(9, true, true, false, true, 100);
        shortcut(m.game_buttons(9, start, 101) == start, "it isn't let go and pressed again for the wait");
    }
    {
        MenuShortcut m;
        m.button(1, false, true, false, true, 0);
        shortcut(m.game_buttons(1, back, 10, start) == back, "a button with another control on it isn't held back");
    }
}
// The file thread (file_worker.hpp): jobs in order and off the caller's
// thread, the newest of a slot in place of an older one waiting, notes handed
// back, and wait() and the destructor doing what is left.
void file_worker_checks() {
    const auto files = named;
    using namespace std::chrono_literals;
    {  // order, off-thread, notes
        FileWorker worker;
        std::mutex lock;
        std::vector<int> ran;
        std::atomic<bool> elsewhere{true};
        const auto caller = std::this_thread::get_id();
        for (int i = 0; i < 5; ++i)
            worker.post([&, i]() -> std::string {
                if (std::this_thread::get_id() == caller) elsewhere = false;
                const std::lock_guard hold(lock);
                ran.push_back(i);
                return i == 3 ? "three" : "";
            });
        files(worker.wait(5s), "wait returns once the jobs have run");
        files(worker.idle(), "idle after wait");
        files(ran == std::vector<int>({0, 1, 2, 3, 4}), "jobs run in the order posted");
        files(elsewhere, "jobs run off the caller's thread");
        const auto notes = worker.take_notes();
        files(notes.size() == 1 && notes[0] == "three", "a job's note is handed back");
        files(worker.take_notes().empty(), "notes are taken once");
    }
    {  // a slot: the newest waiting replaces the older one; other jobs are kept
        FileWorker worker;
        std::atomic<bool> release{false};
        std::mutex lock;
        std::vector<std::string> written;
        worker.post([&]() -> std::string {
            while (!release) std::this_thread::sleep_for(1ms);
            return {};
        });
        const auto write = [&](std::string what) {
            return [&, what]() -> std::string {
                const std::lock_guard hold(lock);
                written.push_back(what);
                return {};
            };
        };
        worker.post(write("settings 1"), kSettingsFileSlot);
        worker.post(write("capture"));
        worker.post(write("settings 2"), kSettingsFileSlot);
        worker.post(write("settings 3"), kSettingsFileSlot);
        files(!worker.wait(20ms), "wait gives up at its limit while a job runs");
        release = true;
        files(worker.wait(5s), "wait after the release");
        files(written == std::vector<std::string>({"settings 3", "capture"}), "only the newest settings are written, once");
    }
    {  // a throwing job is reported, the next still runs
        FileWorker worker;
        std::atomic<bool> after{false};
        worker.post([]() -> std::string { throw std::runtime_error("disk gone"); });
        worker.post([&]() -> std::string {
            after = true;
            return {};
        });
        files(worker.wait(5s), "wait after a throwing job");
        files(after, "the job after a throwing one runs");
        const auto notes = worker.take_notes();
        files(notes.size() == 1 && notes[0].find("disk gone") != std::string::npos, "a throwing job's failure is said");
    }
    {  // wait() from a job returns at once instead of waiting for itself
        FileWorker worker;
        std::atomic<int> from_job{-1};
        worker.post([&]() -> std::string {
            from_job = worker.wait(5s) ? 1 : 0;
            return {};
        });
        files(worker.wait(5s), "the outer wait");
        files(from_job == 0, "wait from a job doesn't wait for itself");
    }
    {  // the destructor runs what is left
        std::atomic<int> count{0};
        {
            FileWorker worker;
            for (int i = 0; i < 20; ++i)
                worker.post([&]() -> std::string {
                    std::this_thread::sleep_for(1ms);
                    ++count;
                    return {};
                });
        }
        files(count == 20, "the destructor drains the queue");
    }
    {  // notes nobody takes are capped
        FileWorker worker;
        for (int i = 0; i < 40; ++i) worker.post([i]() -> std::string { return std::to_string(i); });
        files(worker.wait(5s), "wait for the notes");
        const auto notes = worker.take_notes();
        files(notes.size() == FileWorker::kNotesKept && notes.back() == "39", "the newest notes are kept, up to the cap");
    }
    files(&file_writes() == &file_writes(), "one program-wide worker");
}
// Settings saved from the file thread: the newest is what the file holds, a
// save at once and the next look at the file come after it, and a failure is told once.
void later_saves(const std::filesystem::path& folder) {
    Settings s = load_settings(folder);
    CHECK(s.first_start && !load_settings(folder).first_start);
    for (const uint32_t v : {10u, 20u, 30u}) s.brightness = 100 + v, save_settings_later(folder, s);
    finish_settings_writes();
    CHECK(load_settings(folder).brightness == 130 && !settings_save_failed());
    s.brightness = 140, save_settings_later(folder, s);
    s.brightness = 150;
    CHECK(save_settings(folder, s) && load_settings(folder).brightness == 150);
    s.brightness = 160, save_settings_later(folder, s);
    CHECK(!take_edited_settings(folder, s));  // (ours, not another program's)
    const std::filesystem::path file = folder / "a file";
    std::ofstream(file) << "x";
    save_settings_later(file, s);  // (no folder: nothing can be kept in it)
    finish_settings_writes();
    CHECK(settings_save_failed() && !settings_save_failed());
}
}  // namespace

int main() {
    shortcut_checks();
    file_worker_checks();
    {
        const std::filesystem::path folder = std::filesystem::temp_directory_path() / ("qilin_later_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        std::filesystem::create_directories(folder);
        later_saves(folder);
        std::error_code ec;
        std::filesystem::remove_all(folder, ec);
    }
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
                                "scanlines =", "mask =", "vsync =", "frame_rate =", "low_latency =", "shortest_delay =", "anisotropy =", "texture_packs =", "sharp_textures =", "texture_pack_size =",
                                "frame_limit =", "unfocused_limit =", "battery_limit =", "brightness =", "contrast =", "gamma =", "saturation =", "colour_aid =", "adaptive_vsync =", "match_refresh =", "own_rotation =", "exclusive_fullscreen =", "hud_size =", "view_width =", "ambient_occlusion =", "glow =", "beside =", "own_buttons =", "show_way =", "show_book =", "fight_auto =", "play_as_amber =", "other_ghouls =", "mansion =", "room_rules =", "ghoul_health =", "defeat_help =", "smooth_hud =",
                                "shadow_resolution =", "shadow_softness =", "shadow_strength =", "shadow_distance =", "shadow_fade =",
                                "shadow_limit =", "shadow_waver =",
                                "dump_textures =", "aspect =", "resolution =", "hud =", "hud_placement =", "hud_inset_x =", "hud_inset_y =",
                                "any_controller =", "dpad_walks =", "light_bar =", "trigger_rumble =", "trigger_resistance =", "rumble =", "rumble_strength =", "stick_deadzone =", "volume =", "music_volume =", "effects_volume =", "speech_volume =", "movie_volume =", "balance =", "mono =", "night_mode =",
                                "headphones =", "show_sounds =", "delay =", "mute_unfocused =", "channels =", "device =", "graphics_card =",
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
        // With the mouse or the right stick turning the camera, the fighting stays where the Controls page put it.
        b = default_settings();
        play_with_mouse(b), default_comfort(b);
        CHECK(plays_with_mouse(b) && b.fight_ahead);
        b = default_settings();
        turn_with_stick(b.own_pads["045e:0b13"] = default_pad_map(), b.fight_button), default_comfort(b);
        CHECK(b.fight_button == kCtlRightTrigger && !b.fight_ahead);
        // The Controls page's defaults take that back, and leave the Comfort page's own choice.
        default_controls(b);
        CHECK(b.fight_button == kControlCount && b.own_pads.empty());
        play_with_mouse(b), default_controls(b);
        CHECK(!b.fight_ahead && b.fight_keys.empty());
        b.fight_button = kCtlBlack, b.fight_ahead = true, b.stick_deadzone = 31, default_controls(b);
        CHECK(b.fight_button == kCtlBlack && b.fight_ahead && !b.stick_deadzone);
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
        // The game's looks 67 ms apart (15 a second), in presses of real length: one of 80 ms or more counts,
        // as near as such looks can tell, a brush doesn't, and one let go for longer than is ignored is a new one.
        {
            const auto presses = [](std::initializer_list<std::pair<uint64_t, uint64_t>> down, uint64_t apart, uint64_t from, uint32_t shortest, uint32_t again) {
                SteadyPresses hands;
                uint32_t seen = 0, before = 0;
                for (uint64_t now = 1000 + from, last = 0; now < 3500; last = now, now += apart) {
                    const bool held = std::ranges::any_of(down, [&](const auto& d) { return now >= d.first && now < d.second; });
                    const uint32_t taken = hands.taken(held, now, shortest, again, last ? SteadyPresses::how_late(now - last) : 0);
                    seen += taken && !before, before = taken;
                }
                return seen;
            };
            for (uint64_t from = 0; from < 67; ++from) {
                CHECK(presses({{1500, 1634}}, 67, from, 80, 0) == 1 && presses({{1500, 1560}}, 67, from, 80, 0) == 0);
                CHECK(presses({{1500, 1600}, {1850, 1950}}, 67, from, 0, 200) == 2);
            }
            for (uint64_t from = 0; from < 17; ++from) CHECK(presses({{1500, 1597}}, 16, from, 80, 0) == 1 && presses({{1500, 1579}}, 16, from, 80, 0) == 0);
            // A stop of 300 ms, the button let go early in it: what comes after is no tremble.
            SteadyPresses stop;
            CHECK(stop.taken(1, 1000, 0, 100) == 1 && stop.taken(0, 1300, 0, 100, SteadyPresses::how_late(300)) == 0 && stop.taken(1, 1367, 0, 100, SteadyPresses::how_late(67)) == 1);
            CHECK(!SteadyPresses::how_late(16) && !SteadyPresses::how_late(34) && SteadyPresses::how_late(500) == 100 && !SteadyPresses::how_late(5000));
        }
        // The wheel's steps are each seen, down and up again, however far apart the looks are;
        // at 60 and 30 a second they come as they did by the clock: 50 ms down, 50 up.
        {
            const auto steps = [](uint32_t count, uint64_t apart, uint64_t from, uint32_t shortest) {
                Taps wheel;
                SteadyPresses hands;
                const uint32_t on = shortest ? shortest + 100 : 50;
                wheel.add(1000, count);
                uint32_t seen = 0, before = 0;
                for (uint64_t now = 1000 + from, last = 0; now < 9000; last = now, now += apart) {
                    const bool down = wheel.look(now, on, shortest);
                    if (apart <= 34) CHECK(down == ((now - 1000) / (on + 50) < count && (now - 1000) % (on + 50) < on));
                    const uint32_t taken = hands.taken(down, now, shortest, 0, last ? SteadyPresses::how_late(now - last) : 0);
                    seen += taken && !before, before = taken;
                }
                return seen;
            };
            for (const uint64_t apart : {4, 16, 17, 33, 40, 50, 67, 100, 150, 300, 500})
                for (uint64_t from = 0; from < apart; from += 3)
                    for (const uint32_t shortest : {0u, 80u, 150u})
                        for (uint32_t count = 1; count <= 4; ++count) CHECK(steps(count, apart, from, shortest) == count);
            Taps old;
            old.add(1000, 2), old.add(3000, 1);  // nobody looked: the last one only
            CHECK(old.glance(3010, 50, 0) && old.look(3010, 50, 0) && !old.look(3060, 50, 0) && !old.look(3110, 50, 0) && !old.look(3120, 50, 0));
        }
        // A press between two looks is seen at the next, once.
        {
            QuickPresses<4> quick;
            const std::bitset<4> none, first(1);
            quick.look(none, 1000), quick.press(0);
            CHECK(quick.glance(none, 1067) == first && quick.look(none, 1067) == first && quick.look(none, 1134) == none);
            quick.press(0);
            CHECK(quick.look(first, 1200) == none && quick.look(none, 1267) == none);  // it was seen itself
            quick.look(first, 1300), quick.press(0);
            CHECK(quick.look(none, 1367) == none);  // (or bounced)
            quick.press(0);
            CHECK(quick.look(none, 1384) == none && quick.look(none, 1450) == none);  // 60 looks a second: as ever
            quick.press(0), quick.drop();
            CHECK(quick.look(none, 1550) == none);
            quick.press(0);
            CHECK(quick.look(none, 9000) == none);  // the game was loading
        }
        // A held button that repeats, 15, 10 and 7 looks a second: by turns. From 20 a second on, by the clock.
        for (const uint64_t apart : {67, 100, 140}) {
            Repeats hold;
            bool before = hold.look(1000, 4);
            CHECK(before);
            for (uint64_t now = 1000 + apart; now < 5000; now += apart) {
                CHECK((hold.down(now, 4) != 0) != before && (hold.look(now, 4) != 0) != before);
                before = !before;
            }
        }
        {
            Repeats hold;
            for (uint64_t now = 1010; now < 3000; now += 16) CHECK((hold.look(now, 1) != 0) == (((now - 1010) / 50 & 1) == 0));
            // A tap of one look is a press whenever it comes, beside another that is held too.
            for (uint64_t now = 5000, k = 0; now < 7000; now += 16, ++k) {
                const bool tap = k % 7 == 3;
                CHECK(((hold.look(now, tap ? 9 : 1) & 8) != 0) == tap);
            }
        }
        // The gyroscope's readings, 4 ms apart, read together at a slow frame's end: each has its own time.
        {
            constexpr uint64_t kMs = 1'000'000;
            ReadingTimes apart, close;
            (void)apart.passed(1000 * kMs, 50 * kMs), (void)close.passed(1000 * kMs, 50 * kMs);
            for (uint64_t k = 1; k <= 16; ++k) CHECK(std::fabs(apart.passed(1067 * kMs + k * 1000, (50 + 4 * k) * kMs) - 0.004f) < 1e-6f);
            CHECK(std::fabs(close.passed(1016 * kMs, 54 * kMs) - 0.016f) < 1e-6f && close.passed(1016 * kMs + 1000, 58 * kMs) < 1e-5f);  // at 60 as it was
            ReadingTimes none;  // (a controller that doesn't say)
            (void)none.passed(1000 * kMs, 0);
            CHECK(std::fabs(none.passed(1067 * kMs, 0) - 0.067f) < 1e-6f);
        }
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
        s.ambient_occlusion = 60, s.glow = 35, s.beside = 45, s.own_buttons = true, s.smooth_hud = true, s.sharp_textures = 70;
        s.vsync = false;
        s.adaptive_vsync = true;
        s.match_refresh = true;
        s.own_rotation = true;
        s.exclusive_fullscreen = false;
        s.frame_rate = Settings::FrameRate::Unlimited;
        s.low_latency = false, s.shortest_delay = true;
        s.performance_overlay = true;
        s.anisotropy = 16;
        s.draw_distance = 16, s.view_width = 133;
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
        s.mute_unfocused = s.muted = true, s.mute_key = "M", s.mute_button = "misc1";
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
        CHECK(b.match_refresh && !Settings{}.match_refresh && b.adaptive_vsync && b.own_rotation && !b.exclusive_fullscreen && Settings{}.exclusive_fullscreen);
        CHECK(b.fsr3 == Settings::Fsr3::Off);
        CHECK(b.ambient_occlusion == 60 && b.glow == 35 && b.beside == 45 && b.own_buttons && b.smooth_hud && b.sharp_textures == 70);
        {  // The effects aren't the console's: off as the game starts and while Original shows its picture, the player's again after.
            const Settings fresh = default_settings();
            CHECK(!fresh.ambient_occlusion && !fresh.glow && !fresh.beside && !fresh.own_buttons && !fresh.smooth_hud && !fresh.sharp_textures);
            Settings shown = b;
            set_original_display(shown, true);
            CHECK(!shown.ambient_occlusion && !shown.glow && !shown.beside && !shown.smooth_hud && !shown.sharp_textures);
            set_original_display(shown, false);
            CHECK(shown.ambient_occlusion == 60 && shown.glow == 35 && shown.beside == 45 && shown.smooth_hud && shown.sharp_textures == 70);
        }
        // FSR 3 is the anti-aliasing, in its mode (either key first), and SMAA's off with it.
        const Settings f = parse_settings("[display]\nfsr3_mode = balanced\nantialiasing = fsr3\n", warnings);
        CHECK(warnings.empty() && f.fsr3 == Settings::Fsr3::Balanced && !f.smaa);
        CHECK(parse_settings(settings_text(f), warnings).fsr3 == Settings::Fsr3::Balanced);
        CHECK(parse_settings("[display]\nantialiasing = fsr3\n", warnings).fsr3 == Settings::Fsr3::Native);
        CHECK(parse_settings("[display]\nfsr3_frame_generation = on\n", warnings).fsr3_fg);
        CHECK(parse_settings("[display]\nfsr3_mode = performance\n", warnings).fsr3 == Settings::Fsr3::Off);
        CHECK(warnings.empty());
        CHECK(b.frame_rate == Settings::FrameRate::Unlimited && !b.low_latency && b.shortest_delay && !Settings{}.shortest_delay && b.performance_overlay && b.anisotropy == 16 && b.draw_distance == 16 && b.view_width == 133);
        CHECK(!b.texture_packs && b.dump_textures && b.texture_pack_size == 2048);
        CHECK(b.hud_size == 150 && b.frame_limit == 117 && b.unfocused_limit == 15);
        CHECK(b.aspect_w == 21 && b.aspect_h == 9 && b.resolution == 3 && b.hud == Settings::Hud::Middle);
        CHECK(b.hud_placement == Settings::HudPlacement::Custom && b.hud_inset_x == 5 && b.hud_inset_y == 25);
        CHECK(!b.rumble && b.rumble_strength == 35 && b.stick_deadzone == 12);
        CHECK(b.keys[kCtlA] == std::vector<std::string>({"Z", "Return"}) && b.keys[kCtlBlack].empty());
        CHECK(b.music_volume == 40 && b.effects_volume == 90 && b.speech_volume == 95 && b.show_sounds && b.movie_volume == 70 && b.balance == -35);
        CHECK(b.muted && b.mute_key == "M" && b.mute_button == "misc1" && !Settings{}.muted);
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
                                    "skip_cutscenes = on\nfast_cutscenes = on\nquick_transitions = on ; a note\nskip_intro = on\n"
                                    "button_scene_fail = off\nscare_flash = off\nshow_hud = off\n"
                                    "damage_dealt = 150\ncamera_follow = 0\ncamera_distance = 125\ncamera_height = 200\nmark_ghouls = on\nscene_clock = on\nmedal_in_reach = on\ngoals = on\nrun_clock = on\n"
                                    "show_way = stuck\n"
                                    "show_book = on\n"
                                    "fight_auto = on\n"
                                    "play_as_amber = on\n"
                                    "other_ghouls = on\nmansion = 417\n"
                                    "room_rules = on\nghoul_health = hurt\ndefeat_help = 25\n";
        const Settings made = parse_settings("", warnings);
        CHECK(made.button_fail && made.scare_flash && made.show_hud && !made.skip_intro && !made.fast_cutscenes);
        CHECK(made.damage_dealt == 100 && made.camera_follow == 100 && made.camera_distance == 100 && made.camera_height == 100 && !made.mark_ghouls && !made.scene_clock && !made.medal_in_reach && !made.goals && !made.run_clock);
        CHECK(made.show_way == Settings::ShowWay::Off && !made.show_book && !made.fight_auto && !made.play_as_amber && !made.other_ghouls && made.mansion == 1);
        CHECK(!made.room_rules && made.ghoul_health == Settings::GhoulHealth::Off && made.defeat_help == 0);
        const Settings s = parse_settings(settings_text(parse_settings(changed, warnings)), warnings);
        CHECK(warnings.empty());
        CHECK(s.game_speed == 80 && s.damage_taken == 50 && s.reaper_time == 200 && s.message_time == 300 && s.button_time == 150);
        CHECK(!s.button_penalty && s.button_auto && s.hold_to_shake && s.camera_shake == 0 && s.camera_turn_speed == 60);
        CHECK(s.steady_lights && s.show_health && s.skip_cutscenes && s.fast_cutscenes && s.quick_transitions && s.skip_intro);
        CHECK(!s.button_fail && !s.scare_flash && !s.show_hud);
        CHECK(s.damage_dealt == 150 && s.camera_follow == 0 && s.camera_distance == 125 && s.camera_height == 200 && s.mark_ghouls && s.scene_clock && s.medal_in_reach && s.goals && s.run_clock);
        CHECK(s.show_way == Settings::ShowWay::Stuck && s.show_book && s.fight_auto && s.play_as_amber && s.other_ghouls && s.mansion == 417);
        CHECK(parse_settings("[comfort]\nmansion = 1000\n", warnings).mansion == 1 && std::exchange(warnings, {}).size() == 1);
        CHECK(s.room_rules && s.ghoul_health == Settings::GhoulHealth::Hurt && s.defeat_help == 25);
        CHECK(parse_settings("[comfort]\nghoul_health = always\n", warnings).ghoul_health == Settings::GhoulHealth::Always && warnings.empty());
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
    // [mods]: none by default; written and read back in their order, whatever is in a name.
    {
        Settings s = default_settings();
        CHECK(s.mods.empty());
        s.mods = {"Better Kitchen", "a, b ; c #2", "Zombis \u00e9t\u00e9"};
        std::vector<std::string> warnings;
        CHECK(parse_settings(settings_text(s), warnings).mods == s.mods && warnings.empty());
        CHECK(parse_settings("[Mods]\nUse = Two, One,, Two\n", warnings).mods == std::vector<std::string>({"Two", "One"}) && warnings.empty());
        CHECK(parse_settings("[mods]\nuse = \"One\n", warnings).mods.empty() && warnings.size() == 1);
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
        // The lines shown: whole multiples of 480 alone with the integer
        // scaling (1200 lines show 960, drawn as 960), the window's stretched.
        s.scaling = Settings::Scaling::Fit;
        CHECK(lines_shown(s, 4.0f / 3.0f, 1920, 1200) == 1200 && lines_shown(s, 16.0f / 9, 1280, 800) == 720);
        s.scaling = Settings::Scaling::Integer;
        CHECK(lines_shown(s, 4.0f / 3.0f, 1920, 1200) == 960 && lines_shown(s, 4.0f / 3.0f, 1280, 800) == 480);
        CHECK(lines_shown(s, 4.0f / 3.0f, 1280, 960) == 960 && lines_shown(s, 4.0f / 3.0f, 400, 300) == 300);
        resolution_scale(s, 4.0f / 3.0f, lines_shown(s, 4.0f / 3.0f, 1920, 1200), &x, &y);
        CHECK(x == 2 && y == 2);
        s.scaling = Settings::Scaling::Stretch;
        CHECK(lines_shown(s, 16.0f / 9, 1280, 1024) == 1024);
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
    // A file 0.54.0 wrote, every setting off its default ('|' ends a line): each is known, means the same and is written back.
    {
        std::string text =
            R"([display]|fullscreen = on|scaling = integer|smooth = on|fsr = on|sharpness = 55|antialiasing = fsr3|)"
            R"(fsr3_mode = balanced|fsr3_frame_generation = on|look = crt|scanlines = 45|mask = 20|brightness = 120|contrast = 110|)"
            R"(gamma = 90|saturation = 80|colour_aid = deuteranopia|vsync = off|adaptive_vsync = on|own_rotation = on|)"
            R"(frame_rate = unlimited|frame_limit = 141|unfocused_limit = 30|battery_limit = 40|low_latency = off|)"
            R"(performance_overlay = on|anisotropy = 16|draw_distance = 4|shadow_resolution = 2|shadow_softness = 50|)"
            R"(shadow_strength = 70|shadow_distance = 2|shadow_fade = off|shadow_limit = 10|shadow_waver = off|texture_packs = off|)"
            R"(dump_textures = on|texture_pack_size = 2048|aspect = 21:9|resolution = 3|hud = middle|hud_placement = custom|)"
            R"(hud_inset_x = 7|hud_inset_y = 9|hud_size = 130|menu_text_size = 125|menu_language = german|menu_contrast = on|)"
            R"(pause_unfocused = on|cool_when_hot = on|)"
            R"([controls]|pause_controller_lost = on|pause_phone = off|touch_controls = always|touch_size = 120|touch_opacity = 70|)"
            R"(touch_height = 20|rumble = off|rumble_strength = 60|stick_deadzone = 12|right_stick_deadzone = 14|stick_outer = 5|)"
            R"(stick_curve = 150|trigger_deadzone = 11|trigger_full = 80|mouse_stick = on|mouse_speed = 250|stick_direct = on|)"
            R"(shared_controllers = on|stick_shift = white|stick_shift_stays = on|stick_keep = black|shortest_press = 50|)"
            R"(ignore_repeats = 40|steady_sticks = 3|menu_hold = on|gyro = right|gyro_speed = 140|gyro_button = left_trigger|)"
            R"(toggled = x|repeated = a, b|walk = Left Ctrl|a = Z|b = X|x = ;|y = Mouse Left|black = C|white = V|)"
            R"(left_trigger = Mouse Right|right_trigger = B|start = Return, P|back = F10|dpad_up = T|dpad_down = G|)"
            R"(dpad_left = Keypad 1|dpad_right = Keypad 2|left_stick_up = Y|left_stick_down = N|left_stick_left = R|)"
            R"(left_stick_right = U|right_stick_up = M|right_stick_down = ","|right_stick_left = Keypad 7|)"
            R"(right_stick_right = Keypad 9|left_stick_click = =|right_stick_click = \|)"
            R"([controller]|a = x|b = y|x = black|y = white|black = left_trigger|white = right_trigger|left_trigger = start|)"
            R"(right_trigger = back|start = dpad_up|back = dpad_down|dpad_up = dpad_left|dpad_down = dpad_right|)"
            R"(dpad_left = left_stick_up|dpad_right = left_stick_down|left_stick_up = left_stick_left|)"
            R"(left_stick_down = left_stick_right|left_stick_left = right_stick_up|left_stick_right = right_stick_down|)"
            R"(right_stick_up = right_stick_left|right_stick_down = right_stick_right|right_stick_left = left_stick_click|)"
            R"(right_stick_right = right_stick_click|left_stick_click = paddle1|right_stick_click = touchpad|)"
            R"([controller 045e:0b13]|a = b|b = a|x = x|)"
            R"([comfort]|game_speed = 80|damage_taken = 50|damage_dealt = 150|reaper_time = 200|message_time = 300|)"
            R"(button_scene_time = 250|button_scene_penalty = off|button_scene_auto = on|button_scene_fail = off|hold_to_shake = on|)"
            R"(camera_shake = 25|camera_turn_speed = 130|camera_follow = 70|camera_distance = 120|camera_height = 90|)"
            R"(steady_lights = on|scare_flash = off|show_health = on|show_hud = off|mark_ghouls = on|show_sounds = on|)"
            R"(name_sounds = on|rumble_sounds = on|read_menu = on|read_messages = on|reading_speed = 160|skip_cutscenes = on|)"
            R"(quick_transitions = on|skip_intro = on|)"
            R"([sound]|volume = 150|music_volume = 60|effects_volume = 90|speech_volume = 95|movie_volume = 70|balance = -20|)"
            R"(mono = on|night_mode = on|headphones = on|delay = 100|mute_unfocused = on|muted = on|mute_key = M|mute_button = misc1|channels = 6|)"
            R"(device = Speakers (Realtek; 'HD')|)"
            R"([console]|language = 3|)"
            R"([saves]|backup = off|folder = "D:\\Saves # 1; old"|)";
        std::ranges::replace(text, '|', '\n');
        std::vector<std::string> warnings;
        const Settings s = parse_settings(text, warnings);
        CHECK(warnings.empty() && s.unknown.empty());
        const auto now = setting_lines(s), untouched = setting_lines(default_settings());
        std::istringstream in(text);
        std::string section;
        for (std::string line; std::getline(in, line);) {
            if (line.front() == '[') {
                section = line.substr(1, line.size() - 2) + ".";
                continue;
            }
            const size_t at = line.find(" = ");
            const std::string name = section + line.substr(0, at), value = line.substr(at + 3);
            CHECK(now.contains(name) && now.at(name) == value);
            CHECK(section == "controller 045e:0b13." || (untouched.contains(name) && untouched.at(name) != value));
        }
        // What is new since keeps to its default.
        for (const auto& [name, value] : untouched)
            CHECK(now.contains(name) && (now.at(name) == value || text.contains("\n" + name.substr(name.find('.') + 1) + " = ")));
    }
    // What 0.54.0 refuses: beside the nearest it takes, which counts only while it is as written.
    {
        const Control misc2 = Control(kExtraMisc2);
        std::vector<std::string> warnings;
        Settings s = default_settings();
        s.damage_taken = 0, s.reaper_time = 1000, s.stick_shift = misc2, s.fight_button = misc2, s.pad[kCtlA] = misc2;
        s.own_pads["045e:0b13"] = default_pad_map(), s.own_pads["045e:0b13"][kCtlB] = misc2;
        std::string text = settings_text(s);
        for (const char* line : {"damage_taken = 25", "damage_taken_newer = 0", "reaper_time = 400", "reaper_time_newer = 1000", "stick_shift = none",
                                 "stick_shift_newer = misc2", "fight_button = none", "fight_button_newer = misc2", "a = a", "a_newer = misc2", "b = b", "b_newer = misc2"})
            CHECK(has(text, ("\n" + std::string(line) + "\n").c_str()));
        const Settings back = parse_settings(text, warnings);
        CHECK(warnings.empty() && back.unknown.empty() && settings_text(back) == text);
        CHECK(back.damage_taken == 0 && back.reaper_time == 1000 && back.stick_shift == misc2 && back.fight_button == misc2 && back.pad == s.pad && back.own_pads == s.own_pads);
        CHECK(setting_lines(s).at("comfort.damage_taken") == "0" && !setting_lines(s).contains("comfort.damage_taken_newer"));
        text.replace(text.find("damage_taken = 25"), 17, "damage_taken = 50");  // (set there since)
        const Settings since = parse_settings(text, warnings);
        CHECK(warnings.empty() && since.damage_taken == 50 && since.reaper_time == 1000 && !has(settings_text(since), "damage_taken_newer"));
        CHECK(!has(settings_text(default_settings()), "_newer"));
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
        CHECK(s.pause_phone && s.pause_asleep && !s.cool_when_hot);
        s.pause_phone = s.pause_asleep = false, s.cool_when_hot = true;
        warnings.clear();
        back = parse_settings(settings_text(s), warnings);
        CHECK(warnings.empty() && !back.pause_phone && !back.pause_asleep && back.cool_when_hot);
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
    // The graphics card by its name: kept in the file, found again in another order, gone, unable to draw, and two alike.
    {
        using qilin::gfx::Card;
        const auto id = [](uint8_t n) { std::array<uint8_t, 16> u{}; u[0] = n; return u; };
        const auto chosen = [](std::vector<Card> cards, const std::string& wanted) {
            Settings s;
            s.graphics_card = wanted;
            std::vector<std::string> none;
            const std::string kept = parse_settings(settings_text(s), none).graphics_card;
            CHECK(none.empty() && kept == wanted);
            qilin::gfx::label_cards(cards);
            const int at = qilin::gfx::choose_card(cards, kept);
            return at < 0 ? std::string("none") : cards[size_t(at)].label + "/" + std::to_string(cards[size_t(at)].id[0]);
        };
        const Card fast{"Fast #1 ; \"Ti\"", id(1), false, 4}, twin{"Fast #1 ; \"Ti\"", id(2), false, 4}, small{"Small (TM)", id(3), false, 3}, cpu{"llvmpipe", id(4), true, 1};
        Card broken = small;
        broken.score = 0;
        CHECK(chosen({fast, small, cpu}, "") == fast.name + "/1" && chosen({fast, small, cpu}, small.name) == "Small (TM)/3" && chosen({cpu, small, fast}, small.name) == "Small (TM)/3");
        CHECK(chosen({fast, cpu}, small.name) == fast.name + "/1" && chosen({broken, fast}, small.name) == fast.name + "/1");
        CHECK(chosen({fast, small, twin}, twin.name + " (2)") == twin.name + " (2)/2" && chosen({fast, twin}, "") == fast.name + "/1");
        // Listed twice, it is one card, and no second one is offered; the processor is no choice, but draws where nothing else can.
        CHECK(chosen({fast, fast, small}, fast.name + " (2)") == fast.name + "/1" && chosen({broken, cpu}, "llvmpipe") == "/4" && chosen({broken}, "") == "none");
        std::vector<std::string> none;
        CHECK(parse_settings("[display]\ngraphics_card = Radeon ; 780M\n", none).graphics_card == "Radeon ; 780M" && none.empty());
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
            // A second one is kept beside the first, the same one once more not again.
            for (int twice = 0; twice < 2; ++twice) {
                CHECK(atomic_write(settings_file(damaged_folder), std::string("[sound]\n\0", 9)) && load_settings(damaged_folder).volume == 5);
                std::string first_kept, second_kept;
                CHECK(read_file(damaged_folder / "ghoulies.ini.damaged", first_kept) && first_kept == std::string(first_contents.size(), '\0'));
                CHECK(read_file(damaged_folder / "ghoulies.ini.damaged.1", second_kept) && second_kept.size() == 9);
                CHECK(!fs::exists(damaged_folder / "ghoulies.ini.damaged.2"));
            }
        }
        {  // A read-only file (copied from an archive, say) is written over like any other.
            const auto locked = base / "read-only.ini";
            CHECK(atomic_write(locked, "before"));
            fs::permissions(locked, fs::perms::owner_write | fs::perms::group_write | fs::perms::others_write, fs::perm_options::remove, ec);
            CHECK(!ec && !atomic_create(locked, "not over it"));
            CHECK((fs::status(locked, ec).permissions() & fs::perms::owner_write) == fs::perms::none);
            CHECK(atomic_write(locked, "after"));
            std::string now;
            std::getline(std::ifstream(locked, std::ios::binary), now);
            CHECK(now == "after");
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
#if defined(_WIN32)
        {   // Held by another program for a moment, without sharing: read once it is let go.
            Settings mine = load_settings(fresh);
            mine.volume = 3;
            CHECK(save_settings(fresh, mine));
            std::FILE* const held = _wfsopen(settings_file(fresh).c_str(), L"rb", _SH_DENYRW);
            CHECK(held != nullptr);
            std::thread lets_go([held] {
                std::this_thread::sleep_for(std::chrono::milliseconds(150));
                if (held) std::fclose(held);
            });
            const Settings read = load_settings(fresh);
            lets_go.join();
            CHECK(!read.unread && read.volume == 3);
            CHECK(save_settings(fresh, default_settings()));
        }
#endif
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
        const std::string pages = source_of({"ui/menu.cpp", "ui/saves_section.cpp", "ui/run_section.cpp", "ui/mods_section.cpp"});
        const std::string joined = pages + source_of({"platform/settings.cpp", "ui/menu_widgets.hpp", "ui/goals.hpp", "ui/run_clock.hpp", "ui/room_rules.hpp", "host/spoken_text.hpp", "host/comfort.cpp", "host/start_up.cpp"});
        // Messages put together elsewhere, which the table has whole: each of
        // a phrase's own pieces has to be in one of these.
        const std::string elsewhere = source_of({"host/d3d.cpp", "host/play_tools.cpp", "host/run_clock.cpp", "host/texture_packs.cpp", "host/mods.cpp", "platform/saves.cpp"});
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
        // (The goals' words are in a table of their own.)
        for (const qilin::Goal& goal : qilin::kGoals)
            for (const char* words : {goal.name, goal.what, goal.group, qilin::fair_words(goal.fair)}) CHECK(!words || find_phrase(words));
        // Every rule of a room and every kind of ghoul one may be about has its words in the table.
        for (uint32_t kind = 0; kind < qilin::kRoomRuleKinds; ++kind)
            for (const uint32_t ghoul : {0u, 60u})
                if (const char* const words = qilin::room_rule_words({kind, 1, ghoul})) CHECK(find_phrase(words));
                else CHECK(kind == 6);
        for (uint32_t kind = 0; kind < qilin::kActorKinds; ++kind) CHECK(find_phrase(qilin::ghoul_name(kind)));
        for (const Phrase& p : kPhrases) {
            CHECK(english.insert(p.english).second);
            std::string literal;
            for (const char ch : std::string_view(p.english)) literal += ch == '"' ? "\\\"" : std::string(1, ch);
            const bool shared = &p < kPhrases + std::size(kSharedPhrases);
            if (!shared && !explanations.contains(p.english) && joined.find('"' + literal + '"') == std::string::npos && !made_elsewhere(p.english)) {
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
        {
            // The boxes before the game's window: what start_up.cpp says there is in the table.
            const std::string boxes = source_of({"host/start_up.cpp"});
            static const std::regex said("(?:tell\\(box, |\\bsay\\(|[?:] )\"([A-Z][^\"]{9,})\"");
            size_t found = 0;
            for (std::sregex_iterator it(boxes.begin(), boxes.end(), said), end; it != end; ++it, ++found)
                if (!english.contains((*it)[1].str())) {
                    std::fprintf(stderr, "no translation in menu_phrases.inc: %s\n", (*it)[1].str().c_str());
                    ++failures;
                }
            CHECK(found >= 10);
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
                "SMAA", "ZL", "ZR", "SL", "SR", "RB", "LB", "SR (R)", "SL (L)", "SL (R)", "SR (L)", "Fn (R)", "Fn (L)", "Menu", "Options", "View", "Create", "Share", "Select", "English", "Deutsch", "Fran\\xc3\\xa7", "ais", "Espa\\xc3\\xb1ol", "Italiano", "21:9 ultrawide", "32:9 super ultrawide",
                "%.1f fps  %.2f ms", "1%% low %.1f  0.1%% low %.1f", "%d ms", " Hz)", "gamecontrollerdb.txt",
                // The report's text, the log's, addresses and ImGui's names.
                "Grabbed by the Ghoulies QilinRecomp ", "\\nSystem: ", "\\nGraphics: ", "Window: ", ", full screen, ",
                " Hz\\nSettings not at their defaults:\\n", "qilin: Vulkan error %d in the settings menu\\n",
                "qilin_run: the settings can't be saved to %s\\n", "file://", "file:///", "partition1", "Settings", "pages", "keys", "hold", "letters", "runs", "QILIN_TEXT_SCALE", "Keypad "};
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
            // What "This page's defaults" puts back is what the page shows: each setting changed by itself, then every page's defaults.
            {
                struct PageOf { const char* function; void (*defaults)(Settings&); std::set<std::string> kept; };
                const PageOf kPagesOf[] = {
                    {"controls_page", default_controls, {}}, {"display_page", default_display, {}},
                    // (The sound alone, as the menu says; and reading aloud stays.)
                    {"game_page", default_sound, {"console.language", "display.menu_language", "display.menu_text_size", "display.menu_contrast", "saves.backup", "saves.folder", "mods.use"}},
                    {"comfort_page", default_comfort, {"comfort.read_menu", "comfort.reading_speed"}}, {"extras_page", default_extras, {}}};
                // A page's source with that of the parts it calls.
                const auto drawn_by = [&](const char* function) {
                    std::vector<std::string> names = {function};
                    std::string source;
                    static const std::regex call("\\b([a-z_]+)\\(");
                    for (size_t k = 0; k < names.size(); ++k) {
                        const size_t from = pages.find("void Menu::" + names[k] + "(");
                        if (from == std::string::npos) continue;
                        const std::string body = pages.substr(from, pages.find("\n}\n", from) - from);
                        source += body;
                        for (std::sregex_iterator it(body.begin(), body.end(), call), end; it != end; ++it)
                            if (const std::string name = (*it)[1].str(); std::ranges::find(names, name) == names.end()) names.push_back(name);
                    }
                    return source;
                };
                std::map<std::string, Settings> changed;
                for (const auto& [name, value] : default_lines())
                    for (const char* other : {"on", "off", "50", "100", "150", "300", "30", "7", "2", "paddle1", "K", "a", "always", "stuck", "left", "french", "protanopia", "crt", "integer", "fit",
                                              "middle", "custom", "original", "smaa", "native", "quality", "16:9", "wide", "center", "1024", "some"}) {
                        std::vector<std::string> none;
                        const size_t dot = name.find('.');
                        const Settings s = parse_settings("[" + name.substr(0, dot) + "]\n" + (name == "display.fsr3_mode" ? "antialiasing = fsr3\n" : "") + name.substr(dot + 1) + " = " + other + "\n", none);
                        if (setting_lines(s).at(name) == value) continue;
                        changed.emplace(name, s);
                        break;
                    }
                for (const auto& [name, value] : default_lines())
                    if (!changed.contains(name)) std::fprintf(stderr, "no other value tried for %s\n", name.c_str()), ++failures;
                std::set<std::string> shown_somewhere;
                for (const PageOf& page : kPagesOf) {
                    const std::string source = drawn_by(page.function);
                    std::set<std::string> shown;
                    for (const SettingOf& k : kSettingOf) {
                        if (source.find('"' + std::string(k.label) + '"') == std::string::npos) continue;
                        std::istringstream names(k.names);
                        for (std::string name; std::getline(names, name, ',');)
                            for (const auto& [line, value] : default_lines())
                                if (name.ends_with('*') ? line.starts_with(name.substr(0, name.size() - 1)) : line == name) shown.insert(line);
                    }
                    for (const auto& [name, settings] : changed) {
                        const bool here = shown.contains(name);
                        if (here) shown_somewhere.insert(name);
                        if (name == "display.fullscreen") continue;  // (the window's as it is)
                        Settings s = settings;
                        page.defaults(s);
                        if ((setting_lines(s).at(name) == default_lines().at(name)) != (here && !page.kept.contains(name))) {
                            std::fprintf(stderr, "%s: \"This page's defaults\" and what the page shows differ in %s\n", page.function, name.c_str());
                            ++failures;
                        }
                    }
                }
                for (const auto& [name, settings] : changed)
                    if (!shown_somewhere.contains(name) && name != "display.fullscreen") std::fprintf(stderr, "on no page: %s\n", name.c_str()), ++failures;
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
            CHECK(l.any_controller && !l.dpad_walks && !l.light_bar && !l.trigger_rumble && !l.trigger_resistance);
            l.any_controller = false, l.dpad_walks = l.light_bar = true, l.trigger_rumble = 30, l.trigger_resistance = 60;
            l.fight_button = Control(kExtraMisc6), l.unknown.clear(), said.clear();
            const Settings t = parse_settings(settings_text(l), said);
            CHECK(said.empty() && !t.any_controller && t.dpad_walks && t.light_bar && t.trigger_rumble == 30 && t.trigger_resistance == 60);
            CHECK(t.fight_button == Control(kExtraMisc6) && settings_text(t) == settings_text(l));
            default_controls(r);
            CHECK(r.own_pads.empty() && r.gyro == Settings::Gyro::Off && r.battery_limit == 40);
            said.clear();
            r = parse_settings("[display]\nbattery_limit = 14\n[controls]\ngyro = up\nstick_shift = jump\n[Controller 057E:2009]\na = b ; swapped\n"
                               "[controller pad]\na = b\n", said);
            CHECK(said.size() == 4 && !r.battery_limit && r.gyro == Settings::Gyro::Off && r.stick_shift == kControlCount);
            CHECK(r.own_pads.size() == 1 && r.own_pads["057e:2009"][kCtlA] == kCtlB && r.own_pads["057e:2009"][kCtlB] == kCtlB && r.pad[kCtlA] == kCtlA);
        }

        // A note after a number, a word or a list of keys, ';' being a key too.
        {
            std::vector<std::string> none;
            const Settings f = parse_settings("[controls]\nrumble_strength = 50 ; mine\nmouse_menus = on ; too\na = Space, E ; jump\n"
                                              "b = Space, ;\nx = ; ; that key\ny = Space, ; , E\nwalk = Left Ctrl ; slow\n", none);
            using Keys = std::vector<std::string>;
            CHECK(none.empty() && f.rumble_strength == 50 && f.mouse_menus && f.walk_keys == Keys{"Left Ctrl"});
            CHECK((f.keys[kCtlA] == Keys{"Space", "E"} && f.keys[kCtlB] == Keys{"Space", ";"} && f.keys[kCtlX] == Keys{";"}));
            CHECK((f.keys[kCtlY] == Keys{"Space", ";", "E"}));
        }
        // A network's folder, written plainly in quotes or with each backslash doubled.
        for (const char* typed : {"\\\\nas\\my saves", "\"\\\\nas\\my saves\"", "\"\\\\nas\\my saves\\\"", "\"\\\\nas\\my saves\\\" # mine", "\"\\\\\\\\nas\\\\my saves\""}) {
            std::vector<std::string> none;
            Settings f = parse_settings(std::string("[saves]\nfolder = ") + typed + "\n", none);
            if (f.backup_folder.ends_with('\\')) f.backup_folder.pop_back();
            CHECK(none.empty() && f.backup_folder == "\\\\nas\\my saves");
            f.backup_folder += ", 2";  // (written in quotes)
            CHECK(parse_settings(settings_text(f), none).backup_folder == f.backup_folder && none.empty());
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
            // A key of its set anew and the camera unticked, then the button twice: still the keys from before it.
            play_with_mouse(t);
            t.keys[kCtlY] = {"K"}, t.mouse_camera = false;
            play_with_mouse(t);
            CHECK(plays_with_mouse(t) && t.before_mouse && t.before_mouse->keys[kCtlA] == std::vector<std::string>{"P"});
            play_with_mouse(t);
            CHECK(settings_text(t) == before);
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
            // Two kinds of controller, both turned so: the fighting button is there until neither is.
            t = default_settings();
            turn_with_stick(t, t.pad);
            t.own_pads["045e:0b13"] = t.pad;
            turn_with_stick(t, t.pad);
            CHECK(t.pad == default_pad_map() && t.fight_button == kCtlRightTrigger);
            forget_own_pad(t, "045e:0b13");
            CHECK(t.own_pads.empty() && t.fight_button == kControlCount);
            // "Default keys and buttons" takes the mouse's play and the stick's camera with it, and leaves what isn't theirs.
            t.mouse_stick = true;
            const std::string plain = settings_text(t);
            play_with_mouse(t), turn_with_stick(t, t.pad);
            default_keys_and_buttons(t);
            CHECK(settings_text(t) == plain);
            t.fight_button = kCtlBlack, t.fight_ahead = true, t.keys[kCtlA] = {"P"}, t.pad[kCtlA] = kCtlB;
            default_keys_and_buttons(t);
            CHECK(std::ranges::equal(t.keys, default_settings().keys) && t.pad == default_pad_map() && t.fight_button == kCtlBlack && t.fight_ahead && t.mouse_stick);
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
        s.fullscreen = true, s.language = 4, s.graphics_card = "Another computer's", now.graphics_card = "Mine";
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
            CHECK(settings_text(again) == before);
            // The mouse brought back by "Undo this visit's changes", and left once more.
            Settings undone = parse_settings(settings_text(t), said);
            play_with_mouse(undone, folder);
            CHECK(settings_text(undone) == before);
            // The camera unticked or the fight key changed by hand: the button puts the mouse's play right, and then the own keys back.
            for (const bool restarted : {false, true}) {
                Settings by_hand = parse_settings(before, said);
                play_with_mouse(by_hand, folder);
                by_hand.mouse_camera = false;
                if (restarted) by_hand = parse_settings(settings_text(by_hand), said), by_hand.fight_keys = {"V"};
                play_with_mouse(by_hand, folder);
                CHECK(plays_with_mouse(by_hand));
                play_with_mouse(by_hand, folder);
                CHECK(settings_text(by_hand) == before);
            }
        }
        now.language_mask = (1u << 1) | (1u << 2);  // the Japanese disc: no French
        now.unread = true;
        const auto loaded = load_profile(folder, 2, now);
        CHECK(loaded && loaded->volume == 41 && !loaded->fullscreen && loaded->language == 1 && loaded->language_mask == now.language_mask && loaded->unread && loaded->graphics_card == "Mine");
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
    // The computer's language, for the first start: only one of the disc's.
    CHECK(console_language("de") == 3 && console_language("de_AT") == 3 && console_language("fr-CA") == 4 && console_language("en") == 1 && console_language("zh") == 8);
    CHECK(console_language("") == 0 && console_language("nl") == 0 && console_language("fil") == 0 && console_language("d") == 0);
    CHECK(!Settings{}.supports_language(console_language("ja")) && !Settings{}.supports_language(console_language("nl")) && Settings{}.supports_language(console_language("it")));
    if (failures) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("all settings tests passed\n");
    return 0;
}
