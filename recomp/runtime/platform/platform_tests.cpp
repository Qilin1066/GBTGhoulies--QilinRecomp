// Reliability checks without a game disc, window or physical controller.
#include "settings.hpp"
#include "file_store.hpp"
#include "input.hpp"
#include "audio_out.hpp"
#include "window_place.hpp"
#include <SDL3/SDL.h>
#include <algorithm>
#include <utility>
#include <array>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {
int failures = 0;
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "%d: %s\n", __LINE__, #x); ++failures; } } while (0)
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
    using namespace qilin::platform;
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() / fs::path(u8"ghoulies-settings-é-保存");
    fs::remove_all(root);
    fs::create_directories(root);
    {
        // One copy of the game at a time on a data folder (run.cpp): a second
        // lock on it is refused while it's held; let go, the lock file is gone
        // on Windows (none left behind after a run) and it can be taken again.
        const fs::path held = fs::temp_directory_path() / "qilin-ghoulies-lock-test";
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
        CHECK((fit_place({-600, 90, 1200, 700}, both) == PlaceRect{-600, 90, 1200, 700}));   // across two
        CHECK((fit_place({-1800, 90, 1200, 700}, one) == PlaceRect{360, 170, 1200, 700}));    // its screen gone: the main one's middle
        CHECK((fit_place({100, 1000, 800, 600}, one) == PlaceRect{100, 1000, 800, 600}));     // hanging off, its title bar in reach
        CHECK((fit_place({100, -300, 800, 600}, one) == PlaceRect{100, 32, 800, 600}));       // its title bar above the screen
        CHECK((fit_place({1900, 200, 800, 600}, one) == PlaceRect{1820, 200, 800, 600}));     // a sliver of it left
        const PlaceRect shrunk = fit_place({200, 200, 1600, 900}, small);                     // larger than the screen is now
        CHECK(shrunk.w <= 1280 && shrunk.h <= 648 && shrunk.x >= 0 && shrunk.y >= 32 && shrunk.x + shrunk.w <= 1280 && shrunk.y + shrunk.h <= 680);
        CHECK(std::abs(shrunk.w * 900 - shrunk.h * 1600) <= 1600);  // its shape kept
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
    // A pad ignored at the four-port limit is promoted when a port opens.
    {
        std::array<SDL_JoystickID, 4> extra{};
        for (auto& joystick : extra) joystick = SDL_AttachVirtualJoystick(&desc);
        Input input;
        CHECK(input.start() && input.connected_ports() == 15);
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
        const auto file = fs::temp_directory_path() / fs::path(u8"ghoulies-gamecontrollerdb-é.txt");
        CHECK(atomic_write(file, std::string("# a comment\n") + guid + ",Ghoulies odd pad,a:b1,start:b0,platform:" + SDL_GetPlatform() + ",\n"));
        input.add_mappings(file.parent_path() / "ghoulies-no-such-file.txt");  // none: nothing changes
        CHECK(!input.uses(uint32_t(odd_id)));
        input.add_mappings(file);
        SDL_Event e;
        while (SDL_PollEvent(&e)) input.on_event(e);
        CHECK(input.uses(uint32_t(odd_id)));
        std::error_code file_ec;
        fs::remove(file, file_ec);
        CHECK(SDL_DetachVirtualJoystick(odd_id));
        while (SDL_PollEvent(&e)) input.on_event(e);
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

    SDL_SetHint(SDL_HINT_AUDIO_DRIVER, "not-a-real-driver");
    {
        AudioOut output;
        CHECK(!output.start(0, 2));
        CHECK(!output.start(48000, 4));
        CHECK(!output.start(48000, 2)); // initial device outage
        SDL_SetHint(SDL_HINT_AUDIO_DRIVER, "dummy");
        SDL_Delay(1100);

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
        CHECK(output.queued_frames() >= 0 && output.queued_frames() <= 2880);
        output.prepare_catch_up(480);
        output.push(samples, 480);
        CHECK(output.pushed() - pushed == 3360);
        // Once the queue has played out, prime() puts the cushion back
        // (silence, not counted as pushed); a full queue is left alone.
        SDL_Delay(200);
        output.prime();
        CHECK(output.queued_frames() >= 1800 && output.queued_frames() <= 2880);
        output.prime();
        CHECK(output.queued_frames() <= 2880 && output.pushed() - pushed == 3360);
        // Another layout and device while it plays: open at once, taking
        // frames of the new layout; a device that isn't there plays on the default.
        output.select_channels(6);
        CHECK(output.channels() == 6 && output.queued_frames() >= 0);
        const std::vector<float> speakers(480 * 6, 0.0f);
        output.push(speakers.data(), 480);
        CHECK(output.pushed() - pushed == 3840);
        output.select_device("no such device");
        CHECK(output.channels() == 6 && output.queued_frames() >= 0);
        output.select_channels(2);
        CHECK(output.channels() == 2 && output.queued_frames() >= 0);
    }
    CHECK(!SDL_WasInit(SDL_INIT_AUDIO)); // balanced subsystem ownership
    return failures ? 1 : 0;
}
