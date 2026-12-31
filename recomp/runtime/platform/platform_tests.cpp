// Reliability checks without a game disc, window or physical controller.
#include "../../tests/temp_folder.hpp"
#include "settings.hpp"
#include "file_store.hpp"
#include "input.hpp"
#include "who_plays.hpp"
#include "audio_out.hpp"
#include "phone.hpp"
#include "window.hpp"
#include "window_place.hpp"
#include "window_sight.hpp"
#include "../gfx/show_watch.hpp"
#include "linux_pads.hpp"
#include <SDL3/SDL.h>
#include <algorithm>
#include <utility>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <numbers>
#include <string>
#include <system_error>
#include <vector>

namespace {
int failures = 0;
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #x); ++failures; } } while (0)
struct Motors { Uint16 left = 0, right = 0; };
bool SDLCALL rumble(void* user, Uint16 left, Uint16 right) {
    *static_cast<Motors*>(user) = {left, right}; return true;
}
// No temporary left behind in `folder` (file_store's ".tmp." siblings).
bool no_temporaries(const std::filesystem::path& folder) {
    for (const auto& entry : std::filesystem::directory_iterator(folder))
        if (entry.path().filename().u8string().find(u8".tmp.") != std::u8string::npos) return false;
    return true;
}
}
int main() {
    // Linux's list of input devices: a gamepad, and a keyboard that says it is a joystick too.
    {
        const auto pads = qilin::platform::listed_pads(
            "I: Bus=0003 Vendor=045e Product=028e Version=0114\nN: Name=\"Microsoft X-Box 360 pad\"\nH: Handlers=event7 js0 \n"
            "B: EV=20000b\nB: KEY=7cdb000000000000 0 0 0 0\n\n"
            "I: Bus=0003 Vendor=1b1c Product=1b13 Version=0111\nN: Name=\"A \"gaming\" keyboard\"\nH: Handlers=sysrq kbd event3 js1 \n"
            "B: KEY=1000000000007 ff9f207ac14057ff febeffdfffefffff fffffffffffffffe\n\n"
            "I: Bus=0003 Vendor=046d Product=c52b Version=0111\nN: Name=\"A mouse\"\nH: Handlers=mouse0 event5 \nB: KEY=ffff0000 0 0 0 0\n");
        CHECK(pads.size() == 1 && pads[0].name == "Microsoft X-Box 360 pad" && pads[0].event == "event7");
        CHECK(qilin::platform::listed_pads("").empty());
    }
    using namespace qilin::platform;
    namespace fs = std::filesystem;
    const auto root = qilin::test::temp_place(fs::path(u8"ghoulies-settings-é-保存"));
    fs::remove_all(root);
    fs::create_directories(root);
    {
        // One copy of the game at a time on a data folder (run.cpp): a second
        // lock on it is refused while it's held; let go, the lock file is gone
        // on Windows (none left behind after a run) and it can be taken again.
        const fs::path held = qilin::test::temp_place("qilin-ghoulies-lock-test");
        fs::create_directories(held);
        std::string why;
        CHECK(lock_folder(held, "test.lock", 0, &why) && why.empty());
        CHECK(!lock_folder(held, "test.lock", 0, &why));
        CHECK(lock_folder(held / "missing" / "deeper", "test.lock", 0, &why) && !why.empty());  // can't be made: the game goes on
        CHECK(fs::exists(held / "test.lock"));
        unlock_folder();
#ifdef _WIN32
        CHECK(!fs::exists(held / "test.lock"));  // deleted on close
#endif
        CHECK(lock_folder(held, "test.lock", 0, &why) && why.empty());
        unlock_folder();
        std::error_code held_ec;
        fs::remove_all(held, held_ec);
    }
    auto s = default_settings();
    s.volume = 37; s.sound_device = "USB interface";
    CHECK(save_settings(root, s));
    s.volume = 62;
    CHECK(save_settings(root, s)); // replacement, including Windows
    CHECK(load_settings(root).volume == 62);
    CHECK(load_settings(root).sound_device == "USB interface");
    std::vector<std::string> warnings;
    CHECK(parse_settings("\xef\xbb\xbf[sound]\r\nvolume = 27\r\n", warnings).volume == 27 && warnings.empty());
    CHECK(no_temporaries(root));
    // A settings file that is there but can't be read (here a folder) gives
    // the defaults and is left as it is, never replaced with them.
    {
        const auto locked = root / "locked";
        fs::create_directories(settings_file(locked));
        CHECK(load_settings(locked).volume == default_settings().volume);
        CHECK(fs::is_directory(settings_file(locked)));
    }
    // A hand edit with a line that can't be read: the file as it was is kept
    // as ghoulies.ini.bak, since the menu's next save replaces that line.
    {
        const fs::path edited = root / "edited";
        fs::create_directories(edited);
        std::ofstream(settings_file(edited), std::ios::binary) << "[sound]\nvolume = 33\n[display]\nvsync = of\n";
        CHECK(load_settings(edited).volume == 33);
        fs::path backup = settings_file(edited);
        backup += ".bak";
        std::string kept;
        CHECK(read_file(backup, kept) && kept.contains("vsync = of"));
        CHECK(no_temporaries(edited));
    }
    // Keys the program keeps (the menu, captures, full screen) can't be bound to a control.
    CHECK(key_reserved("Escape") && key_reserved("F1") && key_reserved("F3") && key_reserved("F9") && key_reserved("F11") && !key_reserved("Space"));
    {
        // Texture packs: on and not dumping by default, both kept by the file.
        auto t = default_settings();
        CHECK(t.texture_packs && !t.dump_textures);
        t.texture_packs = false, t.dump_textures = true;
        const auto back = parse_settings(settings_text(t), warnings);
        CHECK(!back.texture_packs && back.dump_textures && warnings.empty());
    }
    {
        // The HUD's placement: kept by the file; a value out of range is named and left at its default.
        auto t = default_settings();
        CHECK(t.hud_placement == Settings::HudPlacement::Original && t.hud_inset_x == 0 && t.hud_inset_y == 0);
        t.hud_placement = Settings::HudPlacement::Custom, t.hud_inset_x = 5, t.hud_inset_y = 25;
        const auto back = parse_settings(settings_text(t), warnings);
        CHECK(back.hud_placement == Settings::HudPlacement::Custom && back.hud_inset_x == 5 && back.hud_inset_y == 25 && warnings.empty());
        const auto bad = parse_settings("[display]\nhud_placement = unknown\nhud_inset_x = 26\nhud_inset_y = -1\n", warnings);
        CHECK(warnings.size() == 3 && bad.hud_placement == Settings::HudPlacement::Original && bad.hud_inset_x == 0 && bad.hud_inset_y == 0);
        warnings.clear();
    }
    // The window's place between runs: read back as written, anything else in
    // the file refused; restored as it was on the screens it was on, and in
    // reach on others.
    {
        const WindowPlace kept{{-1800, 90, 1200, 700}, true};
        CHECK(parse_place(place_text(kept)) == kept);
        for (const char* bad : {"", "1 2 3", "0 0 0 0 normal", "10 10 800 600 sideways", "9999999 10 800 600 normal", "10 10 99999 600 normal"})
            CHECK(!parse_place(bad));
        const PlaceRect main{0, 0, 1920, 1040}, left{-1920, 0, 1920, 1080};
        const std::array<PlaceRect, 2> both{main, left};
        const std::array<PlaceRect, 1> one{main};
        const std::array<PlaceRect, 1> small{PlaceRect{0, 0, 1280, 680}};
        CHECK((fit_place({-1800, 90, 1200, 700}, both) == PlaceRect{-1800, 90, 1200, 700}));
        for (const double hz : {60.0, 59.94, 120.0, 119.88, 240.0, 359.99}) CHECK(even_refresh(hz));
        for (const double hz : {0.0, 50.0, 75.0, 100.0, 144.0, 165.0}) CHECK(!even_refresh(hz));
        CHECK((fit_place({-600, 90, 1200, 700}, both) == PlaceRect{-600, 90, 1200, 700}));   // across two
        CHECK((fit_place({-1800, 90, 1200, 700}, one) == PlaceRect{360, 170, 1200, 700}));    // its screen gone: the main one's middle
        CHECK((fit_place({100, 1000, 800, 600}, one) == PlaceRect{100, 1000, 800, 600}));     // hanging off, its title bar in reach
        CHECK((fit_place({100, -300, 800, 600}, one) == PlaceRect{100, 32, 800, 600}));       // its title bar above the screen
        CHECK((fit_place({1900, 200, 800, 600}, one) == PlaceRect{1820, 200, 800, 600}));     // a sliver of it left
        const PlaceRect shrunk = fit_place({200, 200, 1600, 900}, small);                     // larger than the screen is now
        CHECK(shrunk.w <= 1280 && shrunk.h <= 648 && shrunk.x >= 0 && shrunk.y >= 32 && shrunk.x + shrunk.w <= 1280 && shrunk.y + shrunk.h <= 680);
        CHECK(std::abs(shrunk.w * 900 - shrunk.h * 1600) <= 1600);  // its shape kept
        const PlaceRect moved = centred_below({0, 0, 1600, 1200}, small[0], 31);  // to a screen it is higher than
        CHECK(moved.y == 31 && moved.y + moved.h == 680 && std::abs(moved.w * 3 - moved.h * 4) <= 4);
        CHECK((centred_below({0, 0, 800, 600}, main, 0) == centred({0, 0, 800, 600}, main)));
    }
    // Full screen, its monitor gone and back (with another id): back to it, but
    // not when the player moved the window, then or before.
    {
        using Screens = std::vector<HomeScreen::Screen>;
        const Screens two{{1, "Desk"}, {2, "Headset"}}, one{{2, "Headset"}}, again{{2, "Headset"}, {3, "Desk"}}, three{{2, "Headset"}, {4, "Wall"}};
        HomeScreen h;
        CHECK(h.look(two, 1, true) == -1 && !h.away());
        CHECK(h.look(one, 2, true) == -1 && h.away() && h.name() == "Desk");
        CHECK(h.look(one, 9, true) == -1 && h.away());  // on none, between two states
        CHECK(h.look(again, 2, true) == 1);
        CHECK(h.look(again, 3, true) == -1 && !h.away());
        CHECK(h.look(again, 2, true) == -1 && !h.away() && h.name() == "Headset");  // moved from a screen still there
        HomeScreen moved;  // to a third screen while its own was gone
        (void)moved.look(two, 1, true), (void)moved.look(three, 2, true);
        CHECK(moved.away() && moved.look(three, 4, true) == -1 && !moved.away() && moved.name() == "Wall");
        // Two of the same model: the one beside it isn't its own come back.
        const Screens same{{1, "Desk"}, {2, "Desk"}}, left{{2, "Desk"}}, both{{2, "Desk"}, {3, "Desk"}};
        HomeScreen twin;
        CHECK(twin.look(same, 1, true) == -1 && twin.look(left, 2, true) == -1 && twin.away());
        CHECK(twin.look(both, 2, true) == 1 && twin.look(both, 3, true) == -1 && !twin.away());
        HomeScreen window;  // not in full screen: left to the system
        (void)window.look(two, 1, false);
        CHECK(window.look(one, 2, false) == -1 && !window.away());
    }
    // Is the picture on the screen (window_sight.hpp): judged over the lit
    // places, so a mostly black picture isn't taken for a black screen.
    {
        std::vector<uint32_t> picture(1000, 0), black(1000, 0x00050505), other(1000, 0x00FFFFFF);
        for (size_t i = 0; i < 100; ++i) picture[i * 10] = 0x00406080;
        std::vector<uint32_t> near = picture;
        for (uint32_t& p : near) p += 0x00080808;
        CHECK(judge_sight(picture, near, black, false) == Sight::Seen);  // (one of the two looks at the screen is enough)
        CHECK(judge_sight(picture, black, black, false) == Sight::Missing && judge_sight(picture, black, black, true) == Sight::Exclusive);
        CHECK(judge_sight(picture, other, other, false) == Sight::Other);
        CHECK(judge_sight(black, other, other, false) == Sight::Dark && judge_sight({}, black, black, false) == Sight::Unknown);
        // Missing twice running asks for new images, once a run; seen ends the looking.
        SightWatch w;
        w.start(0);
        CHECK(!w.due(2999) && w.due(3000) && w.saw(Sight::Missing, 3000) && !w.take_remake());
        CHECK(!w.due(3001) && w.due(6000) && !w.saw(Sight::Missing, 6000) && w.take_remake() && !w.take_remake());
        CHECK(w.saw(Sight::Seen, 9000) && !w.watching());
        w.start(10000);
        CHECK(w.saw(Sight::Missing, 13000) && !w.saw(Sight::Missing, 16000) && !w.take_remake());
    }
    // Frames that don't reach the window: said after three seconds, and when they do again.
    {
        using qilin::gfx::ShowWatch;
        const auto at = [](int ms) { return ShowWatch::Time{} + std::chrono::hours(1) + std::chrono::milliseconds(ms); };
        ShowWatch w;
        CHECK(w.shown(at(0)).empty() && w.missed(at(10), "x").empty() && w.shown(at(20)).empty());
        CHECK(w.missed(at(100), "x").empty() && !w.remake(at(2000)) && w.remake(at(2100)) && !w.remake(at(2200)));
        CHECK(!w.missed(at(3200), "x").empty() && w.missed(at(3300), "x").empty() && !w.remake(at(6000)) && w.remake(at(6100)));
        CHECK(w.shown(at(7100)) == "frames reach the window again, after 7.0 s");
        (void)w.missed(at(8000), "x"), w.idle();
        CHECK(w.missed(at(20000), "x").empty());  // minimised meanwhile: counted from here
        int said = 0;
        for (int i = 0; i < 60; ++i) said += !w.made_again(at(30000 + i * 16), "out of date").empty();
        for (int i = 0; i < 60; ++i) said += !w.made_again(at(60000 + i * 1000), "ok").empty();
        CHECK(said == 1);
    }
    // The sticks' dead zone: within it the centre, beyond it the rest of the
    // travel stretched to the full range; none at 0.
    {
        auto zoned = [](int16_t x, int16_t y, uint32_t percent) {
            stick_dead_zone(&x, &y, percent);
            return std::array<int16_t, 2>{x, y};
        };
        CHECK((zoned(3000, -3000, 20) == std::array<int16_t, 2>{0, 0}));
        CHECK((zoned(32767, 0, 20) == std::array<int16_t, 2>{32767, 0}));
        CHECK((zoned(0, -32767, 20) == std::array<int16_t, 2>{0, -32767}));
        CHECK((zoned(16384, 0, 20) == std::array<int16_t, 2>{12288, 0}));
        CHECK((zoned(1234, -4321, 0) == std::array<int16_t, 2>{1234, -4321}));
    }
    // The sticks' response: untouched at its defaults; the far end's own zone
    // reaching full early; the curve leaving both ends where they are.
    {
        auto answered = [](int16_t x, int16_t y, uint32_t zone, uint32_t outer, uint32_t curve) {
            stick_response(&x, &y, zone, outer, curve);
            return std::array<int16_t, 2>{x, y};
        };
        CHECK((answered(1234, -4321, 0, 0, 100) == std::array<int16_t, 2>{1234, -4321}));
        CHECK((answered(16384, 0, 20, 0, 100) == std::array<int16_t, 2>{12288, 0}));
        CHECK((answered(29491, 0, 0, 10, 100) == std::array<int16_t, 2>{32767, 0}));
        CHECK((answered(26214, 0, 20, 20, 100) == std::array<int16_t, 2>{32767, 0}));
        CHECK((answered(16384, 0, 0, 0, 200) == std::array<int16_t, 2>{8192, 0}) && answered(16384, 0, 0, 0, 50)[0] > 23000);
        CHECK((answered(-32768, 0, 0, 0, 200) == std::array<int16_t, 2>{-32768, 0}) || answered(-32768, 0, 0, 0, 200)[0] == -32767);
        CHECK((answered(0, 0, 10, 10, 150) == std::array<int16_t, 2>{0, 0}));
        CHECK(trigger_response(1234, 0, 100) == 1234 && trigger_response(3000, 10, 100) == 0 && trigger_response(32767, 10, 100) == 32767);
        CHECK(trigger_response(16384, 0, 50) == 32767 && trigger_response(20000, 50, 10) == 32767);  // (full below the zone: just past it)
    }
    // Sound and controls: muting without the focus, the rumble's strength and
    // the sticks' dead zone, kept by the file; out of range named and left at the default.
    {
        Settings t = default_settings();
        CHECK(!t.mute_unfocused && t.rumble_strength == 100 && t.stick_deadzone == 0);
        t.mute_unfocused = true, t.rumble_strength = 35, t.stick_deadzone = 12;
        std::vector<std::string> notes;
        const Settings back = parse_settings(settings_text(t), notes);
        CHECK(notes.empty() && back.mute_unfocused && back.rumble_strength == 35 && back.stick_deadzone == 12);
        const Settings bad = parse_settings("[controls]\nrumble_strength = 101\nstick_deadzone = 51\n[sound]\nmute_unfocused = maybe\n", notes);
        CHECK(notes.size() == 3 && !bad.mute_unfocused && bad.rumble_strength == 100 && bad.stick_deadzone == 0);
    }
    const auto blocked = root / "blocked";
    fs::create_directory(blocked);
    CHECK(!atomic_write(blocked, "must fail"));
    CHECK(fs::is_directory(blocked));
    std::string unchanged = "untouched";
    CHECK(!read_file(blocked, unchanged) && unchanged == "untouched");
    CHECK(!read_file(root / "missing", unchanged) && unchanged == "untouched");
    CHECK(no_temporaries(root));
    // Temporaries a crash left mid-write are removed at the next start; other
    // files, and temporaries in subfolders, are left alone.
    {
        const fs::path crashed = root / "crashed";
        fs::create_directories(crashed / "partition1");
        std::ofstream(crashed / ".qilin.tmp.write.123.0", std::ios::binary) << "half";
        std::ofstream(crashed / ".qilin.tmp.write.123.1", std::ios::binary) << "half";
        std::ofstream(crashed / "keep.bin", std::ios::binary) << "keep";
        std::ofstream(crashed / "partition1" / ".qilin.tmp.write.9.0", std::ios::binary) << "x";
        CHECK(remove_stale_temporaries(crashed) == 2);
        CHECK(fs::exists(crashed / "keep.bin") && fs::exists(crashed / "partition1" / ".qilin.tmp.write.9.0"));
        CHECK(!fs::exists(crashed / ".qilin.tmp.write.123.0") && remove_stale_temporaries(crashed) == 0);
        CHECK(remove_stale_temporaries(root / "no-such-folder") == 0);
        fs::remove_all(crashed);
    }
    // Save-history copies stream beyond a chunk, preserve bytes and replace
    // existing destinations. Failures leave the previous destination intact.
    const auto source = root / fs::path(u8"source-é.bin"), destination = root / "snapshot.bin";
    std::string contents(200003, '\0');
    for (size_t i = 0; i < contents.size(); ++i) contents[i] = char((i * 37 + i / 251) & 255);
    CHECK(atomic_write(source, contents));
    CHECK(atomic_copy(source, destination));
    std::string copied;
    CHECK(read_file(destination, copied) && copied == contents);
    CHECK(atomic_write(source, "new version") && atomic_copy(source, destination));
    CHECK(read_file(destination, copied) && copied == "new version");
    CHECK(!atomic_copy(root / "missing", destination));
    CHECK(read_file(destination, copied) && copied == "new version");
    CHECK(!atomic_copy(blocked, destination) && !atomic_copy(source, blocked));
    CHECK(read_file(destination, copied) && copied == "new version");
    CHECK(atomic_copy(destination, destination));  // onto itself: nothing changes
    CHECK(read_file(destination, copied) && copied == "new version");
    CHECK(atomic_write(source, "") && atomic_copy(source, destination));
    CHECK(fs::file_size(destination) == 0);
    CHECK(no_temporaries(root));
    fs::remove_all(root);

    // A controller's inputs to the Xbox controller's state: the default
    // layout reads each as itself, to the extremes; a remapped control reads
    // its new input, a stick direction or trigger as a button from halfway.
    {
        PadInputs in{};
        in[kCtlA] = 32767;
        in[kCtlLeftTrigger] = 128;                       // SDL's trigger axis, barely pressed
        in[kCtlLeftStickLeft] = 32768;                   // fully left
        in[kCtlLeftStickUp] = 32768;                     // fully up (SDL's -32768)
        in[kCtlRightStickDown] = 32767;
        PadState pad = map_pad(in, default_pad_map());
        CHECK(pad.analog[kPadA] == 255 && pad.analog[kPadB] == 0 && pad.analog[kPadLeftTrigger] == 0 && !pad.buttons);
        CHECK(pad.thumbs[0] == -32768 && pad.thumbs[1] == 32767 && pad.thumbs[2] == 0 && pad.thumbs[3] == -32767);
        in[kCtlLeftTrigger] = 32767;
        CHECK(map_pad(in, default_pad_map()).analog[kPadLeftTrigger] == 255);
        PadMap m = default_pad_map();
        m[kCtlStart] = kCtlLeftTrigger;     // Start on the left trigger
        m[kCtlB] = kCtlRightStickDown;      // B on the right stick pushed down
        m[kCtlA] = kControlCount;           // A on nothing
        in[kCtlLeftTrigger] = 16000;
        pad = map_pad(in, m);
        CHECK(!(pad.buttons & kPadStart) && pad.analog[kPadA] == 0 && pad.analog[kPadB] == 255);
        in[kCtlLeftTrigger] = 20000;
        CHECK(map_pad(in, m).buttons & kPadStart);
        // Held, it's let go only below three eighths: a trigger resting near
        // halfway doesn't press and let go from frame to frame.
        in[kCtlLeftTrigger] = 14000;
        CHECK((map_pad(in, m, kPadStart).buttons & kPadStart) && !(map_pad(in, m).buttons & kPadStart));
        in[kCtlLeftTrigger] = 12000;
        CHECK(!(map_pad(in, m, kPadStart).buttons & kPadStart));
    }

    CHECK(SDL_Init(SDL_INIT_GAMEPAD | SDL_INIT_EVENTS));
    Motors motors;
    SDL_VirtualJoystickDesc desc;
    SDL_INIT_INTERFACE(&desc);
    desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
    desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
    desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
    desc.name = "Ghoulies test controller";
    desc.userdata = &motors; desc.Rumble = rumble;
    const auto id = SDL_AttachVirtualJoystick(&desc);
    CHECK(id && SDL_IsGamepad(id));
    {
        Input input;
        CHECK(input.start());
        const auto defaults = default_settings();
        input.set_keys(defaults.keys);
        CHECK(hold_key("Space", true));
        CHECK(input.state(0).analog[kPadA] == 255);
        CHECK(hold_key("Space", false));
        input.rumble(0, 12345, 23456);
        CHECK(motors.left == 12345 && motors.right == 23456);
        input.set_rumble_strength(50);
        CHECK(motors.left == 6172 && motors.right == 11728);
        input.set_rumble_strength(0);
        CHECK(!motors.left && !motors.right);
        input.set_rumble_strength(100);
        CHECK(motors.left == 12345 && motors.right == 23456);
        input.set_rumble(false);
        CHECK(!motors.left && !motors.right);
        input.set_rumble(true);
        input.rumble(0, 23456, 12345);
        input.stop_rumble(); // settings menu
        CHECK(!motors.left && !motors.right);
        input.rumble(0, 12345, 23456);
    }
    CHECK(!motors.left && !motors.right); // shutdown
    // Android's on-screen controls join port 1 beside the player's controller
    // and take no port of their own; the motors are the controller's while it
    // is there, and the phone's without it.
    {
        Motors phone;
        SDL_VirtualJoystickDesc screen = desc;
        screen.name = "On-screen controls";
        screen.userdata = &phone;
        const auto touch = SDL_AttachVirtualJoystick(&screen);
        CHECK(touch != 0);
        Input input;
        CHECK(input.start() && input.connected_ports() == 1 && input.uses(uint32_t(touch)) && input.uses(uint32_t(id)));
        SDL_Joystick* finger = SDL_OpenJoystick(touch);
        CHECK(finger != nullptr);
        if (finger) {
            CHECK(SDL_SetJoystickVirtualButton(finger, SDL_GAMEPAD_BUTTON_SOUTH, true));
            SDL_UpdateJoysticks();
            CHECK(input.state(0).analog[kPadA] == 255 && !input.state(1).connected);
        }
        input.rumble(0, 100, 200);
        CHECK(motors.left == 100 && !phone.left);
        if (finger) SDL_CloseJoystick(finger);
        CHECK(SDL_DetachVirtualJoystick(touch));
        for (SDL_Event e; SDL_PollEvent(&e);) input.on_event(e);
        CHECK(!input.uses(uint32_t(touch)) && input.uses(uint32_t(id)) && input.state(0).analog[kPadA] == 0);
    }
    // The controls drawn on an iPhone's screen (Input::touch): a push that is
    // kept goes on with no finger down, and the button's next press ends it.
    {
        Input input;  // (not started: no controller)
        Settings set = default_settings();
        set.stick_keep = kCtlWhite;
        input.configure(set);
        const auto press = [&](bool down) {
            PadInputs now{};
            if (down) now[kCtlWhite] = 32767;
            input.touch(now);
            return input.state(0).thumbs[1];
        };
        CHECK(!input.look(0, nullptr, nullptr));
        CHECK(press(true) == 32767 && press(false) == 32767);
        CHECK(press(true) == 0 && press(false) == 0);
        // What the game waits for (asks_for): in its menus the push that is kept isn't given, nor turned, and is there again after.
        constexpr uint32_t all = (1u << kControlCount) - 1;
        CHECK(press(true) == 32767 && press(false) == 32767);
        input.asks_for(all);
        CHECK(press(false) == 0 && press(true) == 0 && input.state(0).analog[kPadWhite] == 255);
        PadInputs right{};
        right[kCtlLeftStickRight] = 32767;
        input.touch(right);
        CHECK(input.state(0).thumbs[0] == 32767 && press(false) == 0);
        input.asks_for(0);
        CHECK(press(false) == 32767 && input.state(0).thumbs[0] == 0);
        // The button that fights is X again in a scary scene; held as that begins or ends it stays what it was.
        set = default_settings(), set.fight_button = kCtlX;
        input.configure(set);
        const auto x = [&](bool down) {
            PadInputs now{};
            if (down) now[kCtlX] = 32767;
            input.touch(now);
            const PadState got = input.state(0);
            return int(got.fight) + 2 * int(got.analog[kPadX] == 255);
        };
        CHECK(x(false) == 0 && x(true) == 1);
        input.asks_for(all);
        CHECK(x(true) == 1 && x(false) == 0 && x(true) == 2);
        input.asks_for(0);
        CHECK(x(true) == 2 && x(false) == 0 && x(true) == 1 && x(false) == 0);
        input.asks_for(1u << kCtlA);
        CHECK(x(true) == 1 && x(false) == 0);
        // A stick that stays changed over is itself in the menus, and its button too.
        input.asks_for(0);
        set = default_settings(), set.stick_shift = kCtlWhite, set.stick_shift_stays = true;
        input.configure(set);
        const auto pushed = [&](bool down) {
            PadInputs now{};
            now[kCtlLeftStickRight] = 32767;
            if (down) now[kCtlWhite] = 32767;
            input.touch(now);
            const PadState got = input.state(0);
            return std::array<int, 3>{got.thumbs[0], got.thumbs[2], got.analog[kPadWhite]};
        };
        CHECK((pushed(true) == std::array<int, 3>{0, 32767, 0} && pushed(false) == std::array<int, 3>{0, 32767, 0}));
        input.asks_for(all);
        CHECK((pushed(false) == std::array<int, 3>{32767, 0, 0} && pushed(true) == std::array<int, 3>{32767, 0, 255} && pushed(false)[0] == 32767));
        input.asks_for(0);
        CHECK((pushed(false) == std::array<int, 3>{0, 32767, 0}));
        // In photo mode one hand looks round with it all the same, and the button that fights is itself.
        using Moment = Input::Moment;
        constexpr uint32_t photo = all & ~(0xFu << kCtlLeftStickUp);
        input.asks_for(photo, Moment::Photo);
        CHECK((pushed(false) == std::array<int, 3>{0, 32767, 0}));
        input.asks_for(0), (void)pushed(true), (void)pushed(false);
        // The right stick turning the camera is photo mode's right stick, and the trigger that fights a trigger.
        set = default_settings();
        turn_with_stick(set, set.pad);
        input.set_pad(set.pad), input.configure(set);
        const auto photo_pad = [&] {
            PadInputs now{};
            now[kCtlRightStickRight] = now[kCtlRightTrigger] = 32767;
            input.touch(now);
            const PadState got = input.state(0);
            input.touch({}), (void)input.state(0);
            return std::array<int, 3>{got.thumbs[2], got.analog[kPadRightTrigger], got.fight};
        };
        CHECK((photo_pad() == std::array<int, 3>{0, 255, 1}));
        input.asks_for(photo, Moment::Photo);
        CHECK((photo_pad() == std::array<int, 3>{32767, 255, 0}));
        input.asks_for(0);
        // X that stays on: in a scary scene each press is one, and in play again it is on as before.
        set = default_settings(), set.hold[kCtlX] = Hold::Toggle, set.hold[kCtlY] = Hold::Repeat;
        input.set_pad(set.pad), input.configure(set);
        const auto held = [&](Control c, bool down) {
            PadInputs now{};
            if (down) now[c] = 32767;
            input.touch(now);
            return input.state(0).analog[c == kCtlX ? kPadX : kPadY] == 255;
        };
        CHECK(held(kCtlX, true) && held(kCtlX, false));
        input.asks_for(all, Moment::InTime);
        CHECK(!held(kCtlX, false) && held(kCtlX, true) && !held(kCtlX, false) && held(kCtlX, true) && !held(kCtlX, false));
        input.asks_for(0);
        CHECK(held(kCtlX, false) && !held(kCtlX, true) && !held(kCtlX, false));
        // Y that repeats: held once there, over and over in play and in the menus.
        const auto lets_go = [&] {
            bool gone = false;
            for (int k = 0; k < 13; ++k) gone = !held(kCtlY, true) || gone, SDL_Delay(10);
            return gone;
        };
        CHECK(lets_go());
        input.asks_for(all, Moment::InTime);
        CHECK(!lets_go());
        input.asks_for(all, Moment::Menus);
        CHECK(lets_go());
        input.asks_for(0);
    }
    // A pad ignored at the four-port limit is promoted when a port opens.
    {
        std::array<SDL_JoystickID, 4> extra{};
        for (auto& joystick : extra) joystick = SDL_AttachVirtualJoystick(&desc);
        Input input;
        CHECK(input.start() && input.connected_ports() == 15);
        // The one on port 3 made controller 1: it takes the player's light and
        // the place, and the other its; again, and all is as it was.
        const uint64_t was_third = input.connection_id(2);
        input.make_first(2);
        CHECK(input.connection_id(2) == uint64_t(id) && input.uses(uint32_t(was_third)));
        input.make_first(2);
        CHECK(input.connection_id(2) == was_third);
        input.make_first(0), input.make_first(4);  // nothing to do
        CHECK(input.sticks_rest_at() <= 1);
        // Each port's connection has an identity until its device leaves;
        // port 1's is the keyboard's, whatever pad is there too.
        const uint64_t second = input.connection_id(1);
        CHECK(input.connection_id(0) == uint64_t(1) << 32 && second != 0 && second != input.connection_id(2));
        CHECK(input.connection_id(4) == 0);
        auto pump = [&] { SDL_Event e; while (SDL_PollEvent(&e)) input.on_event(e); };
        pump();
        CHECK(SDL_DetachVirtualJoystick(id));
        pump();
        CHECK(input.connected_ports() == 15); // fifth pad took port 0
        CHECK(input.connection_id(0) == uint64_t(1) << 32 && input.connection_id(1) == second);
        SDL_Joystick* fifth = SDL_OpenJoystick(extra.back());
        CHECK(fifth != nullptr);
        if (fifth) {
            CHECK(SDL_SetJoystickVirtualButton(fifth, SDL_GAMEPAD_BUTTON_SOUTH, true));
            SDL_UpdateJoysticks(); pump();
            CHECK(input.state(0).analog[kPadA] == 255);
            CHECK(input.state(1).analog[kPadA] == 0);
            // Without the window's focus the pad reads idle (still connected)
            // and its motors rest; a scripted key still counts; with the
            // focus back both work again.
            SDL_Event focus{};
            focus.type = SDL_EVENT_WINDOW_FOCUS_LOST;
            input.rumble(0, 100, 200);
            CHECK(motors.left == 100 && motors.right == 200);
            input.on_event(focus);
            CHECK(!motors.left && !motors.right);
            CHECK(input.state(0).connected && input.state(0).analog[kPadA] == 0);
            input.rumble(0, 100, 200);
            CHECK(!motors.left && !motors.right);
            const auto defaults = default_settings();
            input.set_keys(defaults.keys);
            CHECK(hold_key("Space", true) && input.state(0).analog[kPadA] == 255 && hold_key("Space", false));
            CHECK(input.state(0).analog[kPadA] == 0);
            focus.type = SDL_EVENT_WINDOW_FOCUS_GAINED;
            input.on_event(focus);
            CHECK(input.state(0).analog[kPadA] == 255);
            // The game's rumble, kept while the motors rested, is taken up
            // again with the focus (it stayed off until the game set it
            // again); so too after the settings menu's pause, with what the
            // game asked for meanwhile.
            CHECK(motors.left == 100 && motors.right == 200);
            input.pause_rumble(true);
            CHECK(!motors.left && !motors.right);
            input.rumble(0, 300, 400);
            CHECK(!motors.left && !motors.right);
            input.pause_rumble(false);
            CHECK(motors.left == 300 && motors.right == 400);
            input.set_rumble(false);
            CHECK(!motors.left && !motors.right);
            input.set_rumble(true);
            CHECK(motors.left == 300 && motors.right == 400);
            input.rumble(0, 0, 0);
            CHECK(!motors.left && !motors.right);
            // With a controller open through SDL, Windows' XInput isn't read
            // directly (the menu's own controller path is SDL's then).
            PadInputs direct{};
            CHECK(!input.direct_pad(0, &direct) && !input.direct_pad(4, &direct));
            // The settings' controller layout: A and B swapped, the bottom
            // face button is B; back to the defaults, A again.
            PadMap swapped = default_pad_map();
            std::swap(swapped[kCtlA], swapped[kCtlB]);
            input.set_pad(swapped);
            CHECK(input.state(0).analog[kPadA] == 0 && input.state(0).analog[kPadB] == 255);
            input.set_pad(default_pad_map());
            CHECK(input.state(0).analog[kPadA] == 255 && input.state(0).analog[kPadB] == 0);
            // A paddle, which an Xbox controller has none of, given to X.
            PadMap paddles = default_pad_map();
            paddles[kCtlX] = Control(kExtraPaddle1);
            input.set_pad(paddles);
            CHECK(input.state(0).analog[kPadX] == 0);
            CHECK(SDL_SetJoystickVirtualButton(fifth, SDL_GAMEPAD_BUTTON_RIGHT_PADDLE1, true));
            SDL_UpdateJoysticks(); pump();
            CHECK(input.state(0).analog[kPadX] == 255);
            CHECK(SDL_SetJoystickVirtualButton(fifth, SDL_GAMEPAD_BUTTON_RIGHT_PADDLE1, false));
            input.set_pad(default_pad_map());
            // A set to stay on: on with the first press, still on let go,
            // off with the next; looked at without changing it.
            {
                const auto press = [&](bool down) {
                    CHECK(SDL_SetJoystickVirtualButton(fifth, SDL_GAMEPAD_BUTTON_SOUTH, down));
                    SDL_UpdateJoysticks(); pump();
                    return input.state(0).analog[kPadA];
                };
                CHECK(press(false) == 0);
                Settings held = default_settings();
                held.hold[kCtlA] = Hold::Toggle;
                input.configure(held);
                CHECK(press(true) == 255 && press(false) == 255 && input.state(0).analog[kPadA] == 255);
                PadState seen;
                CHECK(input.look(0, nullptr, &seen) && seen.analog[kPadA] == 0);
                CHECK(press(true) == 0 && press(false) == 0);
                CHECK(press(true) == 255 && press(false) == 255);
                input.configure(default_settings());  // the setting gone: let go
                CHECK(input.state(0).analog[kPadA] == 0);
                // Set to repeat: pressed and let go by turns while held.
                held.hold[kCtlA] = Hold::Repeat;
                input.configure(held);
                CHECK(SDL_SetJoystickVirtualButton(fifth, SDL_GAMEPAD_BUTTON_SOUTH, true));
                SDL_UpdateJoysticks(); pump();
                bool on = false, off = false;
                for (int k = 0; k < 15; ++k, SDL_Delay(10)) (input.state(0).analog[kPadA] ? on : off) = true;
                CHECK(on && off);
                input.configure(default_settings());
                CHECK(input.state(0).analog[kPadA] == 255);
            }
            // Pressed and let go between two of the game's looks, 30 ms apart or more: seen at the
            // next, once, by a glance before it too; not with the console's frame rate.
            // (A computer that stopped for longer than a slow frame says nothing here.)
            {
                CHECK(SDL_SetJoystickVirtualButton(fifth, SDL_GAMEPAD_BUTTON_SOUTH, false));
                SDL_UpdateJoysticks(); pump();
                Settings quick = default_settings();
                const auto tap = [&](Settings::FrameRate rate) {
                    quick.frame_rate = rate, input.configure(quick);
                    const uint64_t from = SDL_GetTicks();
                    (void)input.state(0);
                    SDL_Delay(30);
                    CHECK(SDL_SetJoystickVirtualButton(fifth, SDL_GAMEPAD_BUTTON_SOUTH, true));
                    SDL_UpdateJoysticks();
                    CHECK(SDL_SetJoystickVirtualButton(fifth, SDL_GAMEPAD_BUTTON_SOUTH, false));
                    SDL_UpdateJoysticks(); pump();
                    SDL_Event key{};
                    key.type = SDL_EVENT_KEY_DOWN, key.key.scancode = SDL_GetScancodeFromName(quick.keys[kCtlB].front().c_str());
                    input.on_event(key);
                    const PadState glance = input.state(0, true), look = input.state(0), after = input.state(0);
                    const bool seen = glance.analog[kPadA] == 255 && look.analog[kPadA] == 255 && look.analog[kPadB] == 255;
                    CHECK(!after.analog[kPadA] && !after.analog[kPadB]);
                    return SDL_GetTicks() - from > 600 ? rate != Settings::FrameRate::Original : seen;
                };
                CHECK(tap(Settings::FrameRate::Display) && !tap(Settings::FrameRate::Original));
                input.configure(default_settings());
                CHECK(SDL_SetJoystickVirtualButton(fifth, SDL_GAMEPAD_BUTTON_SOUTH, true));
                SDL_UpdateJoysticks(); pump();
            }
            // The settings menu closed with A still down (on its Close
            // button): the game doesn't see it until it's let go and
            // pressed again; the sticks read as they are meanwhile.
            CHECK(SDL_SetJoystickVirtualAxis(fifth, SDL_GAMEPAD_AXIS_LEFTX, 32767));
            SDL_UpdateJoysticks(); pump();
            input.hold_until_released();
            CHECK(input.state(0).connected && input.state(0).analog[kPadA] == 0 && input.state(0).thumbs[0] == 32767);
            CHECK(SDL_SetJoystickVirtualButton(fifth, SDL_GAMEPAD_BUTTON_SOUTH, false));
            CHECK(SDL_SetJoystickVirtualAxis(fifth, SDL_GAMEPAD_AXIS_LEFTX, 0));
            SDL_UpdateJoysticks(); pump();
            CHECK(input.state(0).analog[kPadA] == 0);
            CHECK(SDL_SetJoystickVirtualButton(fifth, SDL_GAMEPAD_BUTTON_SOUTH, true));
            SDL_UpdateJoysticks(); pump();
            CHECK(input.state(0).analog[kPadA] == 255);
            // One that never rests (a worn trigger) doesn't keep the others
            // held back: a button let go and pressed again counts.
            CHECK(SDL_SetJoystickVirtualAxis(fifth, SDL_GAMEPAD_AXIS_LEFT_TRIGGER, 0));  // half pressed (its rest is -32768)
            SDL_UpdateJoysticks(); pump();
            input.hold_until_released();
            CHECK(input.state(0).analog[kPadA] == 0 && input.state(0).analog[kPadLeftTrigger] == 0);
            CHECK(SDL_SetJoystickVirtualButton(fifth, SDL_GAMEPAD_BUTTON_SOUTH, false));
            SDL_UpdateJoysticks(); pump();
            CHECK(input.state(0).analog[kPadA] == 0);
            CHECK(SDL_SetJoystickVirtualButton(fifth, SDL_GAMEPAD_BUTTON_SOUTH, true));
            SDL_UpdateJoysticks(); pump();
            CHECK(input.state(0).analog[kPadA] == 255 && input.state(0).analog[kPadLeftTrigger] == 0);
            // The menu's Try it: felt though the motors rest under the menu,
            // at the strength set, and not at all with rumble off.
            input.pause_rumble(true);
            motors = {};
            input.set_rumble_strength(50);
            input.test_rumble();
            CHECK(motors.left == 0x6000 && motors.right == 0x6000);
            motors = {};
            input.set_rumble(false);
            motors = {};
            input.test_rumble();
            CHECK(!motors.left && !motors.right);
            input.set_rumble(true);
            input.set_rumble_strength(100);
            input.pause_rumble(false);
            // Named by port, for the menu's list.
            CHECK(input.pad_name(0) == "Ghoulies test controller" && input.pad_name(4).empty());
            CHECK(input.uses(uint32_t(extra.back())) && !input.uses(uint32_t(id)));
            SDL_CloseJoystick(fifth);
        }
        for (auto joystick : extra) CHECK(SDL_DetachVirtualJoystick(joystick));
        pump();
        CHECK(input.connected_ports() == 1); // only the keyboard remains
        CHECK(input.connection_id(1) == 0 && input.connection_id(0) == uint64_t(1) << 32);
    }
    // A joystick SDL has no mapping for plays once the player's
    // gamecontrollerdb.txt has one, without being plugged in again.
    {
        SDL_VirtualJoystickDesc odd;
        SDL_INIT_INTERFACE(&odd);
        odd.type = SDL_JOYSTICK_TYPE_UNKNOWN;
        odd.nbuttons = 2;
        odd.name = "Ghoulies odd pad";
        const auto odd_id = SDL_AttachVirtualJoystick(&odd);
        CHECK(odd_id && !SDL_IsGamepad(odd_id));
        Input input;
        CHECK(input.start() && !input.uses(uint32_t(odd_id)));
        char guid[33] = "";
        SDL_GUIDToString(SDL_GetJoystickGUIDForID(odd_id), guid, int(sizeof guid));
        const auto file = qilin::test::temp_place(fs::path(u8"ghoulies-gamecontrollerdb-é.txt"));
        CHECK(atomic_write(file, std::string("# a comment\n") + guid + ",Ghoulies odd pad,a:b1,start:b0,platform:" + SDL_GetPlatform() + ",\n"));
        input.add_mappings(file.parent_path() / "ghoulies-no-such-file.txt");  // none: nothing changes
        CHECK(!input.uses(uint32_t(odd_id)));
        // Saved by Notepad as "Unicode" (UTF-16), which SDL finds no layout in: read as the text it is.
        std::string wide = "\xFF\xFE";
        for (const char ch : std::string(guid) + ",Ghoulies odd pad,a:b1,start:b0,platform:" + SDL_GetPlatform() + ",\r\n") (wide += ch) += '\0';
        CHECK(atomic_write(file, wide) && input.add_mappings(file) == 1);
        SDL_Event e;
        while (SDL_PollEvent(&e)) input.on_event(e);
        CHECK(input.uses(uint32_t(odd_id)));
        std::error_code file_ec;
        fs::remove(file, file_ec);
        CHECK(SDL_DetachVirtualJoystick(odd_id));
        while (SDL_PollEvent(&e)) input.on_event(e);
    }
    {
        // Two controllers of different kinds: a layout of one's own, sharing
        // controller 1, one hand's stick, the sticks' own zones, the gyroscope.
        // As the game reads an axis (0xFA4F0): 9800 to 32700 for 0 to 1.
        const auto game = [](int16_t v) { return std::clamp((std::abs(float(v)) - 9800.0f) / 22900.0f, 0.0f, 1.0f); };
        CHECK(past_game_zone(0) == 0 && past_game_zone(-32768) == -32700 && game(past_game_zone(32767)) == 1.0f);
        CHECK(std::abs(game(past_game_zone(3277)) - 0.1f) < 0.01f && std::abs(game(past_game_zone(-16384)) - 0.5f) < 0.01f);
        const SDL_VirtualJoystickSensorDesc sensor{SDL_SENSOR_GYRO, 250.0f};
        SDL_VirtualJoystickDesc kinds[2] = {desc, desc};
        Motors felt[2];
        for (int k = 0; k < 2; ++k) kinds[k].vendor_id = 0x1209, kinds[k].product_id = Uint16(0x7701 + k), kinds[k].userdata = &felt[k];
        kinds[0].nsensors = 1, kinds[0].sensors = &sensor;
        const SDL_JoystickID ids[2] = {SDL_AttachVirtualJoystick(&kinds[0]), SDL_AttachVirtualJoystick(&kinds[1])};
        Input input;
        CHECK(input.start());
        SDL_Joystick* sticks[2] = {SDL_OpenJoystick(ids[0]), SDL_OpenJoystick(ids[1])};
        CHECK(sticks[0] && sticks[1]);
        // (The first test's controller may still be there, on another port.)
        uint32_t at[2] = {};
        for (uint32_t n = 0; n < Input::kPorts; ++n)
            for (int k = 0; k < 2; ++k)
                if (input.pad_kind(n) == (k ? "1209:7702" : "1209:7701")) at[k] = n;
        input.make_first(at[0]);
        for (uint32_t n = 1; n < Input::kPorts; ++n)
            if (input.pad_kind(n) == "1209:7702") at[1] = n;
        CHECK(input.pad_kind(0) == "1209:7701" && at[1] > 0 && input.first_port() == 0 && input.pad_kind(4).empty());
        const auto events = [&] {
            SDL_UpdateJoysticks();
            for (SDL_Event e; SDL_PollEvent(&e);) input.on_event(e);
        };
        const auto axis = [&](int k, SDL_GamepadAxis which, int v) { CHECK(SDL_SetJoystickVirtualAxis(sticks[k], which, Sint16(v))); events(); };
        const auto button = [&](int k, SDL_GamepadButton which, bool down) { CHECK(SDL_SetJoystickVirtualButton(sticks[k], which, down)); events(); };
        for (int k = 0; k < 2; ++k)  // (a virtual trigger rests half way otherwise)
            axis(k, SDL_GAMEPAD_AXIS_LEFT_TRIGGER, -32768), axis(k, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, -32768);
        Settings set = default_settings();
        set.any_controller = false;
        set.own_pads["1209:7702"] = default_pad_map();
        change_pad(set.own_pads["1209:7702"], PadChange::SwapFaces);
        input.configure(set);
        button(0, SDL_GAMEPAD_BUTTON_SOUTH, true), button(1, SDL_GAMEPAD_BUTTON_SOUTH, true);
        CHECK(input.state(0).analog[kPadA] == 255 && input.state(at[1]).analog[kPadA] == 0 && input.state(at[1]).analog[kPadB] == 255);
        // Shared: both on port 1, the other ports empty, and both feel its rumble.
        set.shared_controllers = true;
        input.configure(set);
        CHECK(input.state(0).analog[kPadA] == 255 && input.state(0).analog[kPadB] == 255 && !input.state(at[1]).connected);
        CHECK(input.connected_ports() == 1 && input.connection_id(at[1]) == 0);
        input.rumble(0, 500, 600);
        CHECK(felt[0].left == 500 && felt[1].left == 500 && felt[1].right == 600);
        input.rumble(0, 0, 0);
        set.shared_controllers = false;
        input.configure(set);
        CHECK(input.connection_id(at[1]) != 0 && !felt[1].left);
        button(0, SDL_GAMEPAD_BUTTON_SOUTH, false), button(1, SDL_GAMEPAD_BUTTON_SOUTH, false);
        // A stick's dead zone is that stick's, whatever the layout: with the
        // sticks swapped the right one's went to the left one.
        set = default_settings();
        set.right_stick_deadzone = 40;
        change_pad(set.pad, PadChange::SwapSticks);
        input.set_pad(set.pad), input.configure(set);
        axis(0, SDL_GAMEPAD_AXIS_RIGHTX, 10000);
        CHECK(input.state(0).thumbs[0] == 0);
        axis(0, SDL_GAMEPAD_AXIS_RIGHTX, 0), axis(0, SDL_GAMEPAD_AXIS_LEFTX, 10000);
        CHECK(input.state(0).thumbs[2] == 10000 && input.state(0).thumbs[0] == 0);
        // Held, White makes the left stick the right one, and isn't pressed.
        set = default_settings();
        set.stick_shift = kCtlWhite;
        input.set_pad(set.pad), input.configure(set);
        CHECK(input.state(0).thumbs[0] == 10000 && input.state(0).thumbs[2] == 0);
        button(0, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, true);
        CHECK(input.state(0).thumbs[0] == 0 && input.state(0).thumbs[2] == 10000 && input.state(0).analog[kPadWhite] == 0);
        button(0, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, false);
        // One button that keeps the push and is the gyroscope's does both; and
        // pressed for another window, it keeps nothing.
        set = default_settings();
        set.stick_keep = set.gyro_button = kCtlWhite, set.gyro = Settings::Gyro::Right;
        input.configure(set);
        const auto focus = [&](bool on) {
            SDL_Event e{};
            e.type = on ? SDL_EVENT_WINDOW_FOCUS_GAINED : SDL_EVENT_WINDOW_FOCUS_LOST;
            input.on_event(e);
        };
        axis(0, SDL_GAMEPAD_AXIS_LEFTX, 0);
        focus(false);
        button(0, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, true);
        (void)input.state(0);
        button(0, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, false);
        (void)input.state(0);
        focus(true);
        CHECK(input.state(0).thumbs[1] == 0);
        button(0, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, true);
        for (const Uint64 before : {Uint64(40'000'000), Uint64(0)}) {
            SDL_Event e{};
            e.type = SDL_EVENT_GAMEPAD_SENSOR_UPDATE;
            e.gsensor.which = ids[0], e.gsensor.sensor = SDL_SENSOR_GYRO;
            e.gsensor.timestamp = SDL_GetTicksNS() - before;
            e.gsensor.data[1] = -2.0f;
            input.on_event(e);
        }
        const PadState both = input.state(0);
        CHECK(both.thumbs[1] == 32767 && both.thumbs[2] > 9800 && both.analog[kPadWhite] == 0);
        button(0, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, false);
        // Without the game's own dead zone: a slanting push keeps its slant.
        set = default_settings();
        set.stick_direct = true;
        input.configure(set);
        axis(0, SDL_GAMEPAD_AXIS_LEFTX, 29000), axis(0, SDL_GAMEPAD_AXIS_LEFTY, 7250);
        const PadState slanting = input.state(0);
        CHECK(game(slanting.thumbs[0]) > 0.8f && std::abs(game(slanting.thumbs[1]) / game(slanting.thumbs[0]) - 0.25f) < 0.01f);
        axis(0, SDL_GAMEPAD_AXIS_LEFTX, 1500), axis(0, SDL_GAMEPAD_AXIS_LEFTY, 0);
        CHECK(input.state(0).thumbs[0] == 0);
        axis(0, SDL_GAMEPAD_AXIS_LEFTX, 0);
        // The gyroscope: nothing until it's set; then turning right pushes
        // right, only with its button held, and no longer than it's told of.
        set = default_settings();
        const auto turn = [&](float left) {
            SDL_Event e{};
            e.type = SDL_EVENT_GAMEPAD_SENSOR_UPDATE;
            e.gsensor.which = ids[0], e.gsensor.sensor = SDL_SENSOR_GYRO;
            for (const Uint64 before : {Uint64(40'000'000), Uint64(0)}) {
                e.gsensor.timestamp = SDL_GetTicksNS() - before;
                e.gsensor.data[1] = left;
                input.on_event(e);
            }
        };
        input.configure(set);
        turn(-2.0f);
        CHECK(input.state(0).thumbs[2] == 0);
        set.gyro = Settings::Gyro::Right, set.gyro_button = kCtlLeftThumb;
        input.configure(set);
        CHECK(input.state(0).thumbs[2] == 0);
        button(0, SDL_GAMEPAD_BUTTON_LEFT_STICK, true);
        turn(-2.0f);
        CHECK(game(input.state(0).thumbs[2]) > 0.4f && input.state(0).thumbs[2] > 0 && input.state(0).thumbs[3] == 0);
        SDL_Delay(130);
        CHECK(input.state(0).thumbs[2] == 0);
        button(0, SDL_GAMEPAD_BUTTON_LEFT_STICK, false);
        // The button that fights isn't also the control it would press.
        set = default_settings();
        set.fight_button = kCtlA;
        input.configure(set);
        CHECK(!input.state(0).fight);
        button(0, SDL_GAMEPAD_BUTTON_SOUTH, true);
        CHECK(input.state(0).analog[kPadA] == 0 && input.state(0).fight);
        button(0, SDL_GAMEPAD_BUTTON_SOUTH, false);
        CHECK(!input.state(0).fight);
        // A control switched to stay on is let go as its controller leaves.
        set = default_settings();
        set.hold[kCtlA] = Hold::Toggle;
        input.configure(set);
        (void)input.state(0);
        button(0, SDL_GAMEPAD_BUTTON_SOUTH, true);
        CHECK(input.state(0).analog[kPadA] == 255);
        SDL_CloseJoystick(sticks[0]);
        CHECK(SDL_DetachVirtualJoystick(ids[0]));
        events();
        CHECK(input.state(0).analog[kPadA] == 0);
        SDL_CloseJoystick(sticks[1]);
        CHECK(SDL_DetachVirtualJoystick(ids[1]));
        events();
    }
    {
        // Who plays, and the sums beside it, without a controller.
        CHECK(takes_over({}));  // (nobody there)
        CHECK(!takes_over({true, 5000, 4500, false, false}) && takes_over({true, 5000, 4500, true, false}) && takes_over({true, 5000, 4000, false, false}));
        CHECK(!takes_over({true, 5000, 100, true, true}) && takes_over({true, 5000, 0, false, false}));
        CHECK(listens_to(2, true, 1) == 1 && listens_to(8, true, 1) == 1 && listens_to(1, true, 1) == 1);
        CHECK(listens_to(2, false, 1) == 2 && listens_to(2, true, 3) == 2);  // (only unplugged; a script's)
        StickReach round, half;
        for (int k = 0; k < 360; ++k) {
            const float a = float(k) * 0.0174533f, far = k > 80 && k < 100 ? 0.85f : 0.93f;
            round.look(std::cos(a) * far, std::sin(a) * far);
            if (k < 180) half.look(std::cos(a), std::sin(a));
        }
        CHECK(half.least() == 0 && round.least() > 0.84f && round.least() < 0.94f);
        CHECK(outer_for(1.0f) == 0 && outer_for(1.2f) == 0 && outer_for(0.9f) == 11 && outer_for(0.4f) == 30);
        CHECK(health_colour(16) == 0x004000 && health_colour(8) == 0x404000 && health_colour(0) == 0x400000 && health_colour(99) == 0x004000);
    }
    {
        // The one in the player's hands is controller 1, and the game sees no
        // other; a DualSense's light and triggers. (Virtual ones: what they
        // are told, not what a hand feels.)
        struct Told : Motors {
            int lit = -1;
            Uint16 triggers[2] = {};
            std::vector<Uint8> effect;
        } told[2];
        SDL_VirtualJoystickDesc kinds[2] = {desc, desc};
        for (int k = 0; k < 2; ++k) {
            kinds[k].userdata = static_cast<Motors*>(&told[k]);
            kinds[k].vendor_id = k ? 0x054c : 0x1209, kinds[k].product_id = k ? 0x0ce6 : 0x7703;
            kinds[k].button_mask = 0, kinds[k].nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
        }
        kinds[1].SetLED = [](void* user, Uint8 r, Uint8 g, Uint8 b) {
            static_cast<Told*>(static_cast<Motors*>(user))->lit = r << 16 | g << 8 | b;
            return true;
        };
        kinds[1].RumbleTriggers = [](void* user, Uint16 left, Uint16 right) {
            Told& t = *static_cast<Told*>(static_cast<Motors*>(user));
            t.triggers[0] = left, t.triggers[1] = right;
            return true;
        };
        kinds[1].SendEffect = [](void* user, const void* data, int size) {
            const Uint8* const at = static_cast<const Uint8*>(data);
            static_cast<Told*>(static_cast<Motors*>(user))->effect.assign(at, at + size);
            return true;
        };
        // (Any still there from before would have the first port.)
        const SDL_JoystickID first = SDL_AttachVirtualJoystick(&kinds[0]);
        Input input;
        Settings set = default_settings();
        set.frame_rate = Settings::FrameRate::Display;
        CHECK(input.start());
        input.configure(set);
        const auto events = [&] {
            SDL_UpdateJoysticks();
            for (SDL_Event e; SDL_PollEvent(&e);) input.on_event(e);
        };
        const SDL_JoystickID second = SDL_AttachVirtualJoystick(&kinds[1]);
        events();
        SDL_Joystick* const sticks[2] = {SDL_OpenJoystick(first), SDL_OpenJoystick(second)};
        CHECK(sticks[0] && sticks[1]);
        const auto press = [&](int k, SDL_GamepadButton b, bool down) { CHECK(SDL_SetJoystickVirtualButton(sticks[k], b, down)); events(); };
        const auto push = [&](int k, SDL_GamepadAxis a, int v) { CHECK(SDL_SetJoystickVirtualAxis(sticks[k], a, Sint16(v))); events(); };
        for (int k = 0; k < 2; ++k) push(k, SDL_GAMEPAD_AXIS_LEFT_TRIGGER, -32768), push(k, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, -32768);
        const auto plays = [&] { return input.pad_kind(0); };
        press(0, SDL_GAMEPAD_BUTTON_EAST, true), press(0, SDL_GAMEPAD_BUTTON_EAST, false);
        CHECK(plays() == "1209:7703" && input.connected_ports() == 1);
        press(1, SDL_GAMEPAD_BUTTON_SOUTH, true);  // the first was used just now
        CHECK(plays() == "1209:7703" && input.state(0).analog[kPadA] == 0);
        press(1, SDL_GAMEPAD_BUTTON_SOUTH, false);
        press(1, SDL_GAMEPAD_BUTTON_START, true);
        CHECK(plays() == "054c:0ce6" && input.state(0).buttons == kPadStart && input.connected_ports() == 1 && !input.state(1).connected);
        press(1, SDL_GAMEPAD_BUTTON_START, false);
        // The same press on both, as when one is listed twice: no change.
        press(1, SDL_GAMEPAD_BUTTON_START, true), press(0, SDL_GAMEPAD_BUTTON_START, true);
        CHECK(plays() == "054c:0ce6");
        press(1, SDL_GAMEPAD_BUTTON_START, false), press(0, SDL_GAMEPAD_BUTTON_START, false);
        // The rumble goes with the place; the triggers' only once it's set.
        input.rumble(0, 400, 600);
        CHECK(told[1].left == 400 && told[1].right == 600 && !told[1].triggers[0] && told[0].left == 0);
        set.trigger_rumble = 50;
        input.configure(set);
        CHECK(told[1].triggers[0] == 200 && told[1].triggers[1] == 300);
        input.pause_rumble(true);
        CHECK(!told[1].triggers[0] && !told[1].triggers[1] && !told[1].left);
        input.pause_rumble(false);
        CHECK(told[1].triggers[1] == 300);
        input.rumble(0, 0, 0);
        CHECK(!told[1].triggers[0] && !told[1].triggers[1]);
        // The light and the resistance: nothing is sent until they are set.
        input.show_health(0.5f), input.keep_rumbling();
        const int own_light = told[1].lit;
        CHECK(own_light != 0x404000 && told[1].effect.empty());
        set.light_bar = true, set.trigger_resistance = 50;
        input.configure(set), input.keep_rumbling();
        CHECK(told[1].lit == 0x404000);
        CHECK(told[1].effect.size() == 47);
        if (told[1].effect.size() == 47) {
            const std::vector<Uint8>& e = told[1].effect;
            CHECK(e[0] == 0x0C && e[10] == 1 && e[11] == 0 && e[12] == 110 && e[21] == 1 && e[23] == 110);
            CHECK(std::count_if(e.begin(), e.end(), [](Uint8 b) { return b != 0; }) == 5);
        }
        input.show_health(-1), set.trigger_resistance = 0;
        input.configure(set), input.keep_rumbling();
        CHECK(told[1].lit == 0x000040 && told[1].effect.size() == 47 && told[1].effect[10] == 5 && told[1].effect[12] == 0);
        // The direction pad walks when it's set to, and is the direction pad still.
        press(1, SDL_GAMEPAD_BUTTON_DPAD_UP, true);
        CHECK(input.state(0).thumbs[1] == 0);
        set.dpad_walks = true, input.configure(set);
        CHECK(input.state(0).thumbs[1] == 32767 && input.state(0).thumbs[0] == 0 && input.state(0).buttons == kPadUp);
        press(1, SDL_GAMEPAD_BUTTON_DPAD_UP, false);
        // Its cable pulled in a fight: that one was playing, the other goes on
        // with a press, and falling asleep on the table is no loss.
        SDL_CloseJoystick(sticks[1]);
        CHECK(SDL_DetachVirtualJoystick(second));
        events();
        CHECK(input.was_playing(second) && !input.was_playing(first) && plays().empty());
        push(0, SDL_GAMEPAD_AXIS_LEFTX, 32767);  // (or a push: nobody else has the place)
        CHECK(plays() == "1209:7703" && input.state(0).thumbs[0] == 32767);
        push(0, SDL_GAMEPAD_AXIS_LEFTX, 0);
        press(0, SDL_GAMEPAD_BUTTON_SOUTH, true);
        CHECK(plays() == "1209:7703" && input.state(0).analog[kPadA] == 255);
        press(0, SDL_GAMEPAD_BUTTON_SOUTH, false);
        const SDL_JoystickID third = SDL_AttachVirtualJoystick(&kinds[1]);
        events();
        CHECK(plays() == "1209:7703" && SDL_DetachVirtualJoystick(third));
        events();
        CHECK(!input.was_playing(third));
        // With the console's frame rate: its four ports.
        set.frame_rate = Settings::FrameRate::Original;
        input.configure(set);
        CHECK(!input.one_plays());
        SDL_CloseJoystick(sticks[0]);
        CHECK(SDL_DetachVirtualJoystick(first));
        events();
        CHECK(input.was_playing(first));
    }
#if !defined(_WIN32)
    // The controller comes while the phone rumbles: the same rumble, asked for
    // again, is the controller's. (Windows, which has no such controls, reads its XInput here.)
    {
        Motors phone, late;
        SDL_VirtualJoystickDesc screen = desc, pad = desc;
        screen.name = "On-screen controls";
        screen.userdata = &phone, pad.userdata = &late;
        const auto touch = SDL_AttachVirtualJoystick(&screen);
        Input input;
        CHECK(input.start() && !input.first_pad() && input.has_on_screen());
        input.rumble(0, 100, 200);
        CHECK(phone.left == 100 && phone.right == 200);
        const auto added = SDL_AttachVirtualJoystick(&pad);
        for (SDL_Event e; SDL_PollEvent(&e);) input.on_event(e);
        CHECK(input.uses(uint32_t(added)) && !phone.left && !phone.right);
        input.rumble(0, 100, 200);
        CHECK(late.left == 100 && late.right == 200 && !phone.left);
        CHECK(SDL_DetachVirtualJoystick(touch) && SDL_DetachVirtualJoystick(added));
        for (SDL_Event e; SDL_PollEvent(&e);) input.on_event(e);
    }
#endif
    {
        // The mouse: its buttons as keys, its movement as the right stick's
        // push, which falls back; neither without the focus. The walk key.
        Input mouse;
        Settings with = default_settings();
        with.keys[kCtlB] = {"Mouse Left"};
        with.mouse_stick = true;
        with.walk_keys = {"C"};
        mouse.set_keys(with.keys);
        mouse.configure(with);
        SDL_Event e{};
        e.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
        e.button.button = SDL_BUTTON_LEFT;
        mouse.on_event(e);
        CHECK(mouse.state(0).analog[kPadB] == 255);
        e.type = SDL_EVENT_MOUSE_BUTTON_UP;
        mouse.on_event(e);
        CHECK(mouse.state(0).analog[kPadB] == 255);  // (a tap let go before the game looked still counts)
        SDL_Delay(70);
        CHECK(mouse.state(0).analog[kPadB] == 0);
        SDL_Event move{};
        move.type = SDL_EVENT_MOUSE_MOTION;
        move.motion.xrel = 200.0f;
        mouse.on_event(move);
        CHECK(mouse.state(0).thumbs[2] > 20000 && mouse.state(0).thumbs[3] == 0);
        move.motion.xrel = 0, move.motion.yrel = -200.0f;  // up
        mouse.on_event(move);
        CHECK(mouse.state(0).thumbs[3] > 16000);
        SDL_Delay(500);
        CHECK(mouse.state(0).thumbs[2] == 0 && mouse.state(0).thumbs[3] == 0);
        CHECK(hold_key("W", true) && mouse.state(0).thumbs[1] == 32767);
        CHECK(hold_key("C", true) && mouse.state(0).thumbs[1] == 16383);
        CHECK(hold_key("W", false) && hold_key("C", false));
        // A key that fights: nothing else is pressed by it, and one held as the menu closes waits to be let go.
        with.fight_keys = {"G"};
        mouse.configure(with);
        PadState fights;
        fights.connected = fights.fight = true;
        CHECK(!mouse.state(0).fight && hold_key("G", true) && mouse.state(0) == fights);
        mouse.hold_until_released();
        CHECK(!mouse.state(0).fight && hold_key("G", false) && !mouse.state(0).fight && hold_key("G", true) && mouse.state(0).fight && hold_key("G", false));
        e.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
        mouse.on_event(e);
        SDL_Event away{};
        away.type = SDL_EVENT_WINDOW_FOCUS_LOST;
        mouse.on_event(away);
        CHECK(mouse.state(0).analog[kPadB] == 0);
    }
    {
        // The mouse as the camera's, the wheel as keys, and the game's menus.
        using Use = Input::MouseUse;
        Input mouse;
        Settings with = default_settings();
        with.mouse_camera = true, with.mouse_speed = 200;
        with.keys[kCtlX] = {"Mouse Wheel Up"}, with.fight_keys = {"Mouse Left"};
        mouse.set_keys(with.keys);
        mouse.configure(with);
        SDL_Event move{}, wheel{}, click{};
        move.type = SDL_EVENT_MOUSE_MOTION, move.motion.xrel = 50;
        wheel.type = SDL_EVENT_MOUSE_WHEEL, wheel.wheel.y = 0.5f;
        click.button.button = SDL_BUTTON_LEFT;
        const auto left = [&](bool down) { click.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP, mouse.on_event(click); };
        mouse.mouse_use(Use::Camera);
        mouse.on_event(move);
        (void)mouse.take_mouse_turn();  // (nobody asked before: dropped)
        mouse.on_event(move), mouse.on_event(move);
        CHECK(mouse.state(0).thumbs[2] == 0 && std::abs(mouse.take_mouse_turn() - 16.0f) < 0.01f && mouse.take_mouse_turn() == 0);
        with.mouse_invert = true, mouse.configure(with);
        mouse.on_event(move);
        CHECK(std::abs(mouse.take_mouse_turn() + 8.0f) < 0.01f);
        mouse.on_event(move);
        SDL_Delay(300);
        CHECK(mouse.take_mouse_turn() == 0);
        mouse.on_event(wheel);
        CHECK(mouse.state(0).analog[kPadX] == 0);
        mouse.on_event(wheel);
        CHECK(mouse.state(0).analog[kPadX] == 255);
        SDL_Delay(120);
        CHECK(mouse.state(0).analog[kPadX] == 0);
        // A button held as a menu comes or goes is neither's; then it is A, and the wheel and a stroke the D-pad.
        left(true);
        CHECK(mouse.state(0).fight);
        mouse.mouse_use(Use::Menus);
        CHECK(!mouse.state(0).fight && !mouse.state(0).analog[kPadA]);
        left(false), (void)mouse.state(0), left(true);
        CHECK(mouse.state(0).analog[kPadA] == 255 && !mouse.state(0).fight);
        wheel.wheel.y = -1, mouse.on_event(wheel);
        CHECK(mouse.state(0).buttons == kPadDown);
        SDL_Delay(120);
        // With presses that count from 80 ms on, a step of the wheel still is one.
        with.shortest_press = 80, mouse.configure(with), mouse.on_event(wheel);
        CHECK(!mouse.state(0).buttons);
        // (Looked for, not slept for: on a busy computer a sleep of 95 ms outlasted it, and one seen late lasts a look more.)
        const auto soon = [&](uint16_t buttons) {
            bool there = false;
            for (int k = 0; k < 200 && !there; ++k) SDL_Delay(5), there = mouse.state(0).buttons == buttons;
            return there;
        };
        CHECK(soon(kPadDown));
        CHECK(soon(0));
        // So it is at 20 frames a second, where the first look at it comes late.
        SDL_Delay(120);
        const uint64_t stepped = SDL_GetTicks();
        mouse.on_event(wheel);
        SDL_Delay(45);
        CHECK(!mouse.state(0).buttons);
        SDL_Delay(50), (void)mouse.state(0), SDL_Delay(50);
        const bool late = mouse.state(0).buttons == kPadDown;
        CHECK(late || SDL_GetTicks() - stepped > 170);  // (a busy computer slept longer than asked: it says nothing then)
        CHECK(soon(0));
        with.shortest_press = 0, mouse.configure(with);
        mouse.on_event(move);
        CHECK(!mouse.state(0).buttons);
        mouse.on_event(move);
        CHECK(mouse.state(0).buttons == kPadRight);
        mouse.mouse_use(Use::Camera);
        CHECK(!mouse.state(0).fight && !mouse.state(0).buttons);
        left(false), (void)mouse.state(0), left(true);
        CHECK(mouse.state(0).fight);
    }
    {
        // Focus events still reach the keyboard when gamepad support did not start.
        Input keyboard_only;
        SDL_Event focus{};
        focus.type = SDL_EVENT_WINDOW_FOCUS_LOST;
        keyboard_only.on_event(focus);
        CHECK(!keyboard_only.focused());
        focus.type = SDL_EVENT_WINDOW_FOCUS_GAINED;
        keyboard_only.on_event(focus);
        CHECK(keyboard_only.focused());
    }
    SDL_Quit();

    {
        // Frames left out where the device's queue is full: the wave goes on
        // without a step (0.8 of full scale here), and is itself again 5 ms on.
        qilin::platform::Splice splice;
        std::vector<float> on(2 * 400, -0.4f);
        const std::vector<float> last = {0.4f, -0.4f};
        splice.apply(on.data(), 400, 2, last);
        CHECK(on[0] == -0.4f && !splice.working());
        splice.cut();
        splice.apply(on.data(), 100, 2, last);
        splice.apply(on.data() + 200, 300, 2, {on[198], on[199]});
        float most = std::abs(on[0] - last[0]);
        for (size_t i = 1; i < 400; ++i) most = std::max(most, std::abs(on[2 * i] - on[2 * i - 2]));
        CHECK(most < 0.004f && on[2 * 240] == -0.4f && on[2 * 20 + 1] == -0.4f && !splice.working());
    }

    // The cushion that grew comes down again after ten minutes of sound
    // without a gap, and more slowly where it had to grow again.
    {
        GrownCushion g;
        uint64_t now = 1000;
        const auto bad = [&] { return g.dry(now += 100, 60) || g.dry(now += 100, 60) || g.dry(now += 100, 60); };
        const auto minutes = [&](uint32_t n) {
            bool less = false;
            for (uint32_t k = 0; k < n * 60; ++k) less |= g.played(48000, 48000), now += 1000;
            return less;
        };
        CHECK(!minutes(30) && g.ms() == 0);
        CHECK(bad() && bad() && g.ms() == 40);
        CHECK(!minutes(9) && !g.dry(now, 60) && !minutes(9) && minutes(1) && g.ms() == 20);
        CHECK(bad() && g.ms() == 40 && !minutes(19) && minutes(1) && minutes(20) && g.ms() == 0 && !minutes(60));
        for (int k = 0; k < 8; ++k) bad();
        CHECK(g.ms() == 100);  // 160 ms in all at the most
        CHECK(!GrownCushion{}.dry(now, 200));
    }

    // (Never the computer's own sound device: the drivers named here go before
    // one named in the environment, which an ordinary hint doesn't.)
    const auto sound_driver = [](const char* name) { CHECK(SDL_SetHintWithPriority(SDL_HINT_AUDIO_DRIVER, name, SDL_HINT_OVERRIDE)); };
    sound_driver("not-a-real-driver");
    {
        AudioOut output;
        CHECK(!output.start(0, 2));
        CHECK(!output.start(48000, 4));
        CHECK(!output.start(48000, 2)); // initial device outage
        sound_driver("dummy");
        SDL_Delay(1100);
        // Opened again beside the caller, not under it: the mixer's next looks pick it up.
        for (int k = 0; k < 200 && output.queued_frames() < 0; ++k) output.look_after(), SDL_Delay(5);
        CHECK(output.queued_frames() >= 0 && !output.status().device.empty() && output.status().kept_ms == 60);

        float samples[960] = {};
        output.push(samples, 480);
        CHECK(output.channels() == 2 && output.pushed() == 480 && output.queued_frames() >= 0);
        // A one-second mixer catch-up keeps its newest 60 ms, not the
        // earliest frames that happen to fill the old output queue first.
        const uint64_t pushed = output.pushed(), dropped = output.dropped();
        output.prepare_catch_up(48000);
        const std::vector<float> catch_up(48000 * 2, 0.25f);
        for (uint32_t at = 0; at < 48000; at += 256)
            output.push(catch_up.data() + at * 2, std::min(256u, 48000 - at));
        CHECK(output.pushed() - pushed == 2880);
        CHECK(output.dropped() - dropped >= 45120);
        // (The device plays meanwhile. Where this thread is held up between the
        // pushes it runs dry again, and at the third time the cushion grows: the
        // queue is then as long as that, by design.)
        constexpr int kMostQueued = 48 * int(GrownCushion::kMostGrownMs);
        CHECK(output.ran_dry() >= 1);  // (the device had nothing for most of that second)
        CHECK(output.queued_frames() >= 0 && output.queued_frames() <= kMostQueued);
        output.prepare_catch_up(480);
        output.push(samples, 480);
        CHECK(output.pushed() - pushed == 3360);
        // Once the queue has played out, prime() puts the cushion back
        // (silence, not counted as pushed); a full queue is left alone.
        // (Looked at again where the device played on before the look.)
        const auto primed = [&](int least) {
            int queued = 0;
            for (int tries = 0; tries < 100 && queued < least; ++tries) {
                if (tries) SDL_Delay(20);
                output.prime();
                queued = output.queued_frames();
            }
            return queued >= least && queued <= kMostQueued;
        };
        SDL_Delay(200);
        CHECK(primed(1800));
        output.prime();
        CHECK(output.queued_frames() <= kMostQueued && output.pushed() - pushed == 3360);
        // Another layout and device while it plays: open at once, taking
        // frames of the new layout, which is the device's as far as it has
        // the speakers; a device that isn't there plays on the default.
        output.select_channels(6);
        CHECK(output.surround() && output.queued_frames() >= 0);
        const uint32_t layout = output.channels();
        CHECK(layout == 2 || layout == 4 || layout == 6 || layout == 8);
        const std::vector<float> speakers(size_t(480) * layout, 0.0f);
        output.push(speakers.data(), 480);
        CHECK(output.pushed() - pushed == 3840);
        output.select_device("no such device");
        CHECK(output.channels() == layout && output.queued_frames() >= 0);
        output.select_channels(2);
        CHECK(output.channels() == 2 && !output.surround() && output.queued_frames() >= 0);
        // The one before it plays what it still had, and is closed after that.
        CHECK(output.leaving());
        output.look_after();
        CHECK(output.leaving());
        SDL_Delay(500);
        output.look_after();
        CHECK(!output.leaving() && output.queued_frames() >= 0);
        // The sound stopping while it's loud leaves a short way down to
        // silence behind it, once, and the queue running out after that isn't a fault.
        const std::vector<float> loud(480 * 2, 0.5f);
        output.push(loud.data(), 480);
        const uint64_t before = output.pushed(), dry = output.ran_dry();
        output.settle();
        const int settled = output.queued_frames();
        output.settle();
        CHECK(output.queued_frames() <= settled && output.pushed() == before);
        SDL_Delay(200);
        output.push(loud.data(), 480);
        CHECK(output.ran_dry() == dry);
        // Running out in the middle of it is counted, and the third time
        // within ten seconds the cushion grows.
        int most = 0;
        for (uint64_t k = 1; k <= 3; ++k) {
            SDL_Delay(300);  // (longer than the longest cushion)
            output.push(loud.data(), 480);
            CHECK(output.ran_dry() == dry + k);
            most = std::max(most, output.queued_frames());
        }
        CHECK(most > 2400);  // back at the cushion at once, not by the trim
        SDL_Delay(100);
        output.select_cushion(120);
        CHECK(primed(2881));
    }
    // SDL opens a new default device with the old one held, for as long as that takes (a Bluetooth headset): the mixer, and
    // the game behind it, mustn't wait for it, nor take the device for stopped. (Here a second stream on the same device
    // whose mix takes 1.8 s: SDL holds the device meanwhile.)
    {
        AudioOut output;
        CHECK(output.start(48000, 2));
        const std::vector<float> silence(480 * 2);
        const auto play_for = [&](Uint64 ms) {  // the longest push
            Uint64 longest = 0;
            for (const Uint64 end = SDL_GetTicks() + ms; SDL_GetTicks() < end; SDL_DelayPrecise(10'000'000)) {
                const Uint64 from = SDL_GetTicks();
                output.push(silence.data(), 480);
                output.look_after();
                CHECK(output.queued_frames() >= 0);
                longest = std::max(longest, SDL_GetTicks() - from);
            }
            return longest;
        };
        play_for(400);
        static std::atomic<bool> held{false};
        SDL_AudioStream* other = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, nullptr, nullptr, nullptr);
        CHECK(other != nullptr);
        CHECK(SDL_SetAudioPostmixCallback(SDL_GetAudioStreamDevice(other), [](void*, const SDL_AudioSpec*, float*, int) {
            if (!held.exchange(true)) SDL_Delay(1800);
        }, nullptr));
        CHECK(SDL_ResumeAudioStreamDevice(other));
        const Uint64 longest = play_for(2100);
        const int left = output.queued_frames();
        std::printf("a device held for 1.8 s: the longest push %d ms, %d ms queued after it\n", static_cast<int>(longest), left / 48);
        CHECK(held.load() && longest <= 700);
        CHECK(left < 48 * 130);  // (what came meanwhile isn't played late: the cushion is 60 ms, a full queue four of them)
        SDL_DestroyAudioStream(other);
    }
    // A device of a low rate (a headset whose microphone is in use): what it would play mirrored
    // is taken out of the sound, the rest is as it was; any other device gets the samples as they are.
    using qilin::AudioBandLimit;
    {
        for (const int device : {16000, 24000, 32000, 40000, 44100, 48000, 96000, 192000}) {
            const auto level = [&](double hz) {
                AudioBandLimit limit;
                limit.set(48000, unsigned(device));
                CHECK(limit.idle() == (device >= 40000));
                std::vector<float> tone(2 * 24000);
                for (size_t i = 0; i < 24000; ++i) tone[2 * i] = float(0.5 * std::sin(2 * std::numbers::pi * hz * double(i) / 48000));
                std::vector<float> out = tone;
                for (size_t at = 0; at < 24000; at += 480) limit.process(out.data() + 2 * at, 480, 2);
                if (limit.idle()) CHECK(std::memcmp(out.data(), tone.data(), tone.size() * sizeof(float)) == 0);
                double sum = 0;
                for (size_t i = 12000; i < 24000; ++i) sum += double(out[2 * i]) * double(out[2 * i]);
                CHECK(out[2 * 23999 + 1] == 0.0f);
                return std::sqrt(sum / 12000) / (0.5 / std::sqrt(2.0));
            };
            CHECK(std::fabs(level(1000) - 1) < 0.01);
            CHECK(device >= 40000 || (level(device * 0.35) > 0.9 && level(device * 0.65) < 0.025));
        }
        AudioBandLimit limit;
        limit.set(48000, 16000);
        std::vector<int16_t> square(960);
        for (size_t i = 0; i < square.size(); ++i) square[i] = i / 48 % 2 ? int16_t(-32768) : int16_t(32767);
        limit.process(square.data(), square.size(), 1);  // (it swings past the range at each edge: kept within it)
        CHECK(*std::max_element(square.begin(), square.end()) == 32767 && *std::min_element(square.begin(), square.end()) == -32768);
        CHECK(square[460] > 20000 || square[460] < -20000);
    }
    // The same through the output itself, into a file (SDL's disk driver: no device needed).
    {
        const auto heard = [&](double hz, unsigned device_rate) {
            const std::filesystem::path file =
                std::filesystem::temp_directory_path() / ("qilin-sound-test-" + std::to_string(SDL_GetPerformanceCounter()) + ".raw");
            sound_driver("disk");
            SDL_SetHint(SDL_HINT_AUDIO_DISK_OUTPUT_FILE, file.string().c_str());
            AudioBandLimit::pretend_device_rate = device_rate;
            {
                AudioOut output;
                CHECK(output.start(48000, 2));
                std::vector<float> tone(960);
                size_t sent = 0;
                // (400 ms, and on a busy computer until a fifth of a second of it has been played.)
                const auto short_of_it = [&] {
                    std::error_code none;
                    const auto size = std::filesystem::file_size(file, none);
                    return none || size < 48000 / 5 * 2 * sizeof(float);
                };
                for (const Uint64 from = SDL_GetTicks(); SDL_GetTicks() - from < 400 || (short_of_it() && SDL_GetTicks() - from < 10000); SDL_Delay(5))
                    for (; sent < (SDL_GetTicks() - from) * 48 + 480; sent += 480) {
                        for (size_t i = 0; i < 480; ++i)
                            tone[2 * i] = tone[2 * i + 1] = float(0.5 * std::sin(2 * std::numbers::pi * hz * double(sent + i) / 48000));
                        output.push(tone.data(), 480);
                    }
            }
            AudioBandLimit::pretend_device_rate = 0;
            sound_driver("dummy");
            std::vector<float> played;
            {
                std::ifstream in(file, std::ios::binary);
                for (float x; in.read(reinterpret_cast<char*>(&x), sizeof x);) played.push_back(x);
            }
            std::error_code ec;
            std::filesystem::remove(file, ec);
            CHECK(played.size() > 9600);
            double sum = 0;
            for (const float x : played) sum += double(x) * double(x);
            return std::sqrt(sum / double(std::max<size_t>(played.size(), 1)));
        };
        CHECK(heard(12000, 0) > 0.15);      // (0.35, less the silence it starts with)
        CHECK(heard(1000, 16000) > 0.15);
        CHECK(heard(12000, 16000) < 0.02);
    }
    {   // The system is short of memory: SDL tells watchers alone, so nothing taken from its queue may be what says it.
        CHECK(SDL_Init(SDL_INIT_EVENTS));
        Window::watch_low_memory(true);
        (void)Window::take_low_memory();
        SDL_Event low{};
        low.type = SDL_EVENT_LOW_MEMORY;
        CHECK(SDL_PushEvent(&low));
        SDL_FlushEvent(SDL_EVENT_LOW_MEMORY);
        CHECK(Window::take_low_memory() && !Window::take_low_memory());
        Window::watch_low_memory(false);
        // A new surface is told to the thread that draws, once, and isn't an event either.
        push_phone_event(PhoneEvent::Surface);
        CHECK(take_new_surface() && !take_new_surface() && !SDL_HasEvent(phone_event_type()));
        SDL_QuitSubSystem(SDL_INIT_EVENTS);
    }
    CHECK(!SDL_WasInit(SDL_INIT_AUDIO)); // balanced subsystem ownership
    return failures ? 1 : 0;
}
