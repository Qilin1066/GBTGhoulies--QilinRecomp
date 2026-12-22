#include "input.hpp"

#include "file_store.hpp"

#include <cmath>
#include <SDL3/SDL.h>

#include <algorithm>
#include <utility>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include <set>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace qilin::platform {
namespace {

#ifdef _WIN32
// Windows' own XInput, read directly: the fallback for an Xbox-compatible
// controller that SDL doesn't list (seen in the field: Windows had the
// controller, SDL reported none for the whole run). Loaded at run time,
// so nothing links against it; its structures as xinput.h has them. Only
// used while SDL has no gamepad open, so a controller is never read twice.
struct XiGamepad {
    WORD buttons;
    BYTE left_trigger, right_trigger;
    SHORT lx, ly, rx, ry;
};
struct XiState {
    DWORD packet;
    XiGamepad pad;
};
struct XiVibration {
    WORD left, right;
};
struct XInputApi {
    DWORD(WINAPI* get_state)(DWORD, XiState*) = nullptr;
    DWORD(WINAPI* set_state)(DWORD, XiVibration*) = nullptr;
    bool present[4] = {};
    std::chrono::steady_clock::time_point checked[4] = {};
    bool said[4] = {};
    XInputApi() {
        for (const char* dll : {"XInput1_4.dll", "XInput1_3.dll", "XInput9_1_0.dll"}) {
            const HMODULE lib = LoadLibraryExA(dll, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
            if (!lib) continue;
            get_state = reinterpret_cast<DWORD(WINAPI*)(DWORD, XiState*)>(reinterpret_cast<void*>(GetProcAddress(lib, "XInputGetState")));
            set_state = reinterpret_cast<DWORD(WINAPI*)(DWORD, XiVibration*)>(reinterpret_cast<void*>(GetProcAddress(lib, "XInputSetState")));
            if (get_state) break;
            set_state = nullptr;
            FreeLibrary(lib);
        }
    }
    // The slot's state, or false with nothing there. An empty slot costs a
    // device scan to ask about, so it's asked once a second.
    bool read(uint32_t slot, XiState* out) {
        if (!get_state || slot >= 4) return false;
        const auto now = std::chrono::steady_clock::now();
        if (!present[slot] && now - checked[slot] < std::chrono::seconds(1)) return false;
        checked[slot] = now;
        const bool was = present[slot];
        present[slot] = get_state(slot, out) == ERROR_SUCCESS;
        if (present[slot] && !said[slot]) {
            said[slot] = true;
            std::printf("qilin_run: controller %u: Windows' XInput slot %u, read directly (SDL didn't list it)\n", slot + 1, slot + 1);
        } else if (was && !present[slot]) {
            said[slot] = false;
            std::printf("qilin_run: controller %u removed\n", slot + 1);
        }
        return present[slot];
    }

    bool vibrate(uint32_t slot, uint16_t left, uint16_t right) {
        if (!set_state || slot >= 4) return false;
        XiState state{};
        if (!present[slot] && !read(slot, &state)) return false;
        XiVibration vibration{left, right};
        const DWORD result = set_state(slot, &vibration);
        if (result == ERROR_DEVICE_NOT_CONNECTED) present[slot] = false;
        return result == ERROR_SUCCESS;
    }

    void stop_rumble() {
        if (!set_state) return;
        XiVibration zero{};
        for (uint32_t slot = 0; slot < 4; ++slot)
            if (present[slot]) set_state(slot, &zero);
    }
};
XInputApi& xinput() {
    static XInputApi api;
    return api;
}
#endif

// Two inputs on one stick axis (controller and keyboard): the larger push wins.
int16_t stronger(int16_t a, int16_t b) { return std::abs(int(a)) >= std::abs(int(b)) ? a : b; }

// Keys a test run holds (hold_key), by scancode.
std::array<bool, SDL_SCANCODE_COUNT> g_held{};

// The controls that are the Xbox controller's digital buttons, and its analog ones.
constexpr std::pair<Control, uint16_t> kButtons[] = {
    {kCtlUp, kPadUp}, {kCtlDown, kPadDown}, {kCtlLeft, kPadLeft}, {kCtlRight, kPadRight}, {kCtlStart, kPadStart},
    {kCtlBack, kPadBack}, {kCtlLeftThumb, kPadLeftThumb}, {kCtlRightThumb, kPadRightThumb}};
constexpr std::pair<Control, PadAnalog> kAnalog[] = {
    {kCtlA, kPadA}, {kCtlB, kPadB}, {kCtlX, kPadX}, {kCtlY, kPadY}, {kCtlWhite, kPadWhite}, {kCtlBlack, kPadBlack},
    {kCtlLeftTrigger, kPadLeftTrigger}, {kCtlRightTrigger, kPadRightTrigger}};

// A stick axis as its two directions' inputs.
void halves(PadInputs& in, Control negative, Control positive, int v) {
    in[negative] = std::max(0, -v);
    in[positive] = std::max(0, v);
}

// The keyboard, as a controller, by the settings' keys (docs/input.md has the defaults).
PadState keyboard(const std::array<std::vector<int>, kControlCount>& keys, bool focused, std::atomic<bool>& alt_enter) {
    PadState k;
    int key_count = 0;
    const bool* key = focused ? SDL_GetKeyboardState(&key_count) : nullptr;
    // Alt+Enter switches full screen (window.cpp): its Enter isn't also the
    // game's Start (Return is Start's key by default), which paused the game
    // or chose a menu entry as the window changed.
    // It stays that until Enter is let go: Alt let go first, with Enter still
    // down for a moment, was a press of Start all the same.
    const bool alt = key && key_count > SDL_SCANCODE_RALT && (key[SDL_SCANCODE_LALT] || key[SDL_SCANCODE_RALT]);
    const bool enter = key && key_count > SDL_SCANCODE_RETURN && key[SDL_SCANCODE_RETURN];
    if (!enter) alt_enter.store(false, std::memory_order_relaxed);
    else if (alt) alt_enter.store(true, std::memory_order_relaxed);
    const bool not_start = alt_enter.load(std::memory_order_relaxed);
    auto down = [&](Control c) {
        return std::ranges::any_of(keys[c], [&](int s) {
            if (s <= SDL_SCANCODE_UNKNOWN || s >= SDL_SCANCODE_COUNT) return false;
            if (not_start && s == SDL_SCANCODE_RETURN && !g_held[static_cast<size_t>(s)]) return false;
            return (key && s < key_count && key[s]) || g_held[static_cast<size_t>(s)];
        });
    };
    auto axis = [&](Control neg, Control pos) { return int16_t((down(pos) ? 32767 : 0) - (down(neg) ? 32767 : 0)); };
    for (const auto& [c, bit] : kButtons)
        if (down(c)) k.buttons |= bit;
    for (const auto& [c, a] : kAnalog)
        if (down(c)) k.analog[a] = 255;
    k.thumbs[0] = axis(kCtlLeftStickLeft, kCtlLeftStickRight);
    k.thumbs[1] = axis(kCtlLeftStickDown, kCtlLeftStickUp);
    k.thumbs[2] = axis(kCtlRightStickLeft, kCtlRightStickRight);
    k.thumbs[3] = axis(kCtlRightStickDown, kCtlRightStickUp);
    return k;
}

#ifdef _WIN32
// Windows' XInput slot `port`'s inputs, or false with nothing there. Its
// buttons' low byte and its sticks are the Xbox controller's own layout
// (y positive up); the shoulders are White and Black, as SDL's are read.
bool xinput_inputs(uint32_t port, PadInputs& in) {
    XiState xi{};
    if (!xinput().read(port, &xi)) return false;
    static constexpr std::pair<Control, uint32_t> kXiButtons[] = {
        {kCtlUp, 0x1}, {kCtlDown, 0x2}, {kCtlLeft, 0x4}, {kCtlRight, 0x8}, {kCtlStart, 0x10}, {kCtlBack, 0x20},
        {kCtlLeftThumb, 0x40}, {kCtlRightThumb, 0x80}, {kCtlWhite, 0x0100}, {kCtlBlack, 0x0200},
        {kCtlA, 0x1000}, {kCtlB, 0x2000}, {kCtlX, 0x4000}, {kCtlY, 0x8000}};
    in = PadInputs{};
    for (const auto& [c, bit] : kXiButtons) in[c] = (xi.pad.buttons & bit) ? 32767 : 0;
    // 0-255 up to SDL's range, rounded up so map_pad gives the same back.
    in[kCtlLeftTrigger] = (int(xi.pad.left_trigger) * 32767 + 254) / 255;
    in[kCtlRightTrigger] = (int(xi.pad.right_trigger) * 32767 + 254) / 255;
    halves(in, kCtlLeftStickLeft, kCtlLeftStickRight, xi.pad.lx);
    halves(in, kCtlLeftStickDown, kCtlLeftStickUp, xi.pad.ly);
    halves(in, kCtlRightStickLeft, kCtlRightStickRight, xi.pad.rx);
    halves(in, kCtlRightStickDown, kCtlRightStickUp, xi.pad.ry);
    return true;
}
#endif

}  // namespace

PadState map_pad(const PadInputs& in, const PadMap& pad, uint16_t held) {
    PadState s;
    auto value = [&](Control c) { return pad[c] < kControlCount ? std::clamp(in[pad[c]], 0, 32768) : 0; };
    // Pressed from halfway, let go below three eighths (a stick or trigger
    // given a button): at one line, one resting near it pressed and let go
    // from frame to frame and skipped a menu's cursor along.
    for (const auto& [c, bit] : kButtons)
        if (value(c) >= ((held & bit) ? 12288 : 16384)) s.buttons |= bit;
    // SDL's 0-32767 to the Xbox's 0-255, as a trigger reads.
    for (const auto& [c, a] : kAnalog) s.analog[a] = uint8_t(std::min(value(c), 32767) * 255 / 32767);
    auto axis = [&](Control neg, Control pos) { return int16_t(std::clamp(value(pos) - value(neg), -32768, 32767)); };
    s.thumbs[0] = axis(kCtlLeftStickLeft, kCtlLeftStickRight);
    s.thumbs[1] = axis(kCtlLeftStickDown, kCtlLeftStickUp);
    s.thumbs[2] = axis(kCtlRightStickLeft, kCtlRightStickRight);
    s.thumbs[3] = axis(kCtlRightStickDown, kCtlRightStickUp);
    return s;
}

bool Input::start() {
    if (started_) return true;
    // Controllers stay readable while the window is in the background, so a
    // second screen or a overlay doesn't stop the game seeing them.
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD)) {
        std::printf("qilin_run: no controllers (SDL: %s); the keyboard is controller 1\n", SDL_GetError());
        return false;
    }
    started_ = true;
    // What SDL sees now: every joystick, and whether it knows it as a gamepad
    // (one without a mapping can't be read as a controller). Gamepads are
    // opened here rather than left to their SDL_EVENT_GAMEPAD_ADDED events,
    // so one already connected is there from the first frame; the events
    // that follow for them change nothing (attach skips a known id).
    int count = 0;
    SDL_JoystickID* sticks = SDL_GetJoysticks(&count);
    if (count == 0) std::printf("qilin_run: no controllers connected (one plugged in later is picked up); the keyboard is controller 1\n");
#ifdef _WIN32
    if (count == 0) {
        // What Windows itself reports, so the log says where a controller went missing.
        uint32_t seen = 0;
        XiState st{};
        for (uint32_t slot = 0; slot < 4; ++slot) seen += xinput().read(slot, &st) ? 1 : 0;
        if (!xinput().get_state) std::printf("qilin_run: Windows' XInput couldn't be loaded either\n");
        else if (!seen) std::printf("qilin_run: Windows' XInput reports no controller in any of its four slots\n");
    }
#endif
    for (int k = 0; k < count; ++k) {
        if (SDL_IsGamepad(sticks[k])) attach(uint32_t(sticks[k]));
        else say_unknown(uint32_t(sticks[k]));
    }
    SDL_free(sticks);
    return true;
}

Input::~Input() {
    stop_rumble();
    for (Port& p : ports_)
        if (p.pad) SDL_CloseGamepad(p.pad);
    if (started_) SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
}

// Once a joystick: one plugged in while the game ran was passed over
// without a word, and each found at the start is announced again after it.
void Input::say_unknown(uint32_t id) {
    if (std::ranges::find(unknown_, id) != unknown_.end()) return;
    unknown_.push_back(id);
    const char* name = SDL_GetJoystickNameForID(SDL_JoystickID(id));
    std::printf("qilin_run: %s isn't known to SDL as a gamepad (no mapping), so it isn't used; a gamecontrollerdb.txt with its mapping, "
                "in the data folder, makes it one\n", name ? name : "a joystick");
}

int Input::add_mappings(const std::filesystem::path& file) {
    std::string text;
    if (!started_ || !read_file(file, text)) return -1;
    // (From memory: SDL's own reading of a file gives no reason either.)
    const int n = SDL_AddGamepadMappingsFromIO(SDL_IOFromConstMem(text.data(), text.size()), true);
    if (n < 0) std::printf("qilin_run: gamecontrollerdb.txt can't be read (SDL: %s)\n", SDL_GetError());
    else std::printf("qilin_run: gamecontrollerdb.txt: %d controller mappings for this system\n", n);
    return n;
}

void Input::attach(uint32_t id) {
    for (const Port& p : ports_)
        if (p.id == id) return;
    for (uint32_t n = 0; n < kPorts; ++n) {
        Port& p = ports_[n];
        if (p.id) continue;
#ifdef _WIN32
        const bool switching_from_fallback = !any_sdl_pad();
#endif
        p.pad = SDL_OpenGamepad(SDL_JoystickID(id));
        if (!p.pad) {
            std::printf("qilin_run: can't open a controller: %s\n", SDL_GetError());
            return;
        }
#ifdef _WIN32
        if (switching_from_fallback) xinput().stop_rumble();
#endif
        p.id = id;
        std::erase(unused_, id);
        p.left = p.right = 0;
        SDL_SetGamepadPlayerIndex(p.pad, int(n));  // the player light, where the controller has one
        const char* name = SDL_GetGamepadName(p.pad);
        std::printf("qilin_run: controller %u: %s\n", n + 1, name ? name : "(unnamed)");
        return;
    }
    // Said once a controller: SDL announces each twice (as a joystick and a
    // gamepad), and every removal looks again for one to take the vacancy.
    if (std::ranges::find(unused_, id) == unused_.end()) {
        unused_.push_back(id);
        std::printf("qilin_run: a fifth controller isn't used (the Xbox has four ports)\n");
    }
}

void Input::detach(uint32_t id) {
    std::erase(unused_, id);
    for (uint32_t n = 0; n < kPorts; ++n) {
        Port& p = ports_[n];
        if (p.id != id) continue;
        SDL_RumbleGamepad(p.pad, 0, 0, 0);
        SDL_CloseGamepad(p.pad);
        p = Port{};
        std::printf("qilin_run: controller %u removed\n", n + 1);
        // A pad ignored while all four ports were occupied can now take the
        // vacancy. Existing pads keep their ports; no replug is required.
        int count = 0;
        SDL_JoystickID* ids = SDL_GetGamepads(&count);
        for (int i = 0; ids && i < count; ++i) attach(uint32_t(ids[i]));
        SDL_free(ids);
        return;
    }
}

void Input::on_event(const SDL_Event& e) {
    // The keyboard still follows focus if gamepad initialization failed.
    // The motors rest without the focus, and take up the game's rumble again
    // with it (it was dropped: a rumble the game had set stayed off until it
    // set one again).
    if (e.type == SDL_EVENT_WINDOW_FOCUS_GAINED || e.type == SDL_EVENT_WINDOW_FOCUS_LOST) {
        focused_ = e.type == SDL_EVENT_WINDOW_FOCUS_GAINED;
        for (uint32_t n = 0; n < kPorts; ++n) apply_rumble(n);
    }
    if (!started_) return;
    if (e.type == SDL_EVENT_GAMEPAD_ADDED) attach(uint32_t(e.gdevice.which));
    else if (e.type == SDL_EVENT_JOYSTICK_ADDED) SDL_IsGamepad(e.jdevice.which) ? attach(uint32_t(e.jdevice.which)) : say_unknown(uint32_t(e.jdevice.which));
    else if (e.type == SDL_EVENT_GAMEPAD_REMOVED) detach(uint32_t(e.gdevice.which));
    else if (e.type == SDL_EVENT_JOYSTICK_REMOVED) std::erase(unknown_, uint32_t(e.jdevice.which)), detach(uint32_t(e.jdevice.which));
}

bool Input::any_sdl_pad() const {
    for (const Port& p : ports_)
        if (p.pad) return true;
    return false;
}

std::string Input::pad_name(uint32_t port) const {
    if (port >= kPorts || !ports_[port].pad) return {};
    const char* name = SDL_GetGamepadName(ports_[port].pad);
    return name && *name ? name : "a controller";
}

bool Input::uses(uint32_t id) const {
    return std::ranges::any_of(ports_, [&](const Port& p) { return p.pad && p.id == id; });
}

uint32_t Input::connected_ports() const {
    uint32_t mask = 0;
    for (uint32_t n = 0; n < kPorts; ++n)
        if (connection_id(n)) mask |= 1u << n;
    return mask;
}

uint64_t Input::connection_id(uint32_t port) const {
    if (port >= kPorts) return 0;
    if (port == 0) return uint64_t(1) << 32;  // the keyboard is always on port 1, with whatever pad joins it
    const Port& slot = ports_[port];
    if (slot.pad && SDL_GamepadConnected(slot.pad)) return slot.id;
#ifdef _WIN32
    if (!any_sdl_pad()) {
        XiState st{};
        if (xinput().read(port, &st)) return (uint64_t(1) << 32) + port;
    }
#endif
    return 0;
}

PadState Input::state(uint32_t port) const {
    PadState s;
    if (port >= kPorts) return s;
    if (SDL_Gamepad* g = ports_[port].pad; g && SDL_GamepadConnected(g)) {
        auto axis = [&](SDL_GamepadAxis a) { return int(SDL_GetGamepadAxis(g, a)); };
        // Face buttons by position (SDL's south, east, west, north), so the
        // layout is the Xbox's on every controller; on Xbox pads they're A B X Y.
        // The original controller's face buttons are pressure-sensitive; SDL's
        // aren't, so a press is fully pressed.
        static constexpr std::pair<Control, SDL_GamepadButton> kSdlButtons[] = {
            {kCtlA, SDL_GAMEPAD_BUTTON_SOUTH}, {kCtlB, SDL_GAMEPAD_BUTTON_EAST}, {kCtlX, SDL_GAMEPAD_BUTTON_WEST},
            {kCtlY, SDL_GAMEPAD_BUTTON_NORTH}, {kCtlBlack, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER},
            {kCtlWhite, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER}, {kCtlStart, SDL_GAMEPAD_BUTTON_START},
            {kCtlBack, SDL_GAMEPAD_BUTTON_BACK}, {kCtlUp, SDL_GAMEPAD_BUTTON_DPAD_UP}, {kCtlDown, SDL_GAMEPAD_BUTTON_DPAD_DOWN},
            {kCtlLeft, SDL_GAMEPAD_BUTTON_DPAD_LEFT}, {kCtlRight, SDL_GAMEPAD_BUTTON_DPAD_RIGHT},
            {kCtlLeftThumb, SDL_GAMEPAD_BUTTON_LEFT_STICK}, {kCtlRightThumb, SDL_GAMEPAD_BUTTON_RIGHT_STICK}};
        PadInputs in{};
        for (const auto& [c, b] : kSdlButtons) in[c] = SDL_GetGamepadButton(g, b) ? 32767 : 0;
        in[kCtlLeftTrigger] = axis(SDL_GAMEPAD_AXIS_LEFT_TRIGGER);
        in[kCtlRightTrigger] = axis(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER);
        // SDL's stick y runs positive down.
        halves(in, kCtlLeftStickLeft, kCtlLeftStickRight, axis(SDL_GAMEPAD_AXIS_LEFTX));
        halves(in, kCtlLeftStickUp, kCtlLeftStickDown, axis(SDL_GAMEPAD_AXIS_LEFTY));
        halves(in, kCtlRightStickLeft, kCtlRightStickRight, axis(SDL_GAMEPAD_AXIS_RIGHTX));
        halves(in, kCtlRightStickUp, kCtlRightStickDown, axis(SDL_GAMEPAD_AXIS_RIGHTY));
        s = map_pad(in, pad_, pad_held_[port].load(std::memory_order_relaxed));
        s.connected = true;
    }
#ifdef _WIN32
    // No controller through SDL: Windows' XInput slot of the same number.
    if (PadInputs in{}; !any_sdl_pad() && xinput_inputs(port, in)) {
        s = map_pad(in, pad_, pad_held_[port].load(std::memory_order_relaxed));
        s.connected = true;
    }
#endif
    pad_held_[port].store(s.buttons, std::memory_order_relaxed);
    if (stick_deadzone_) {  // the controller's sticks (not the keyboard's, added below)
        stick_dead_zone(&s.thumbs[0], &s.thumbs[1], stick_deadzone_);
        stick_dead_zone(&s.thumbs[2], &s.thumbs[3], stick_deadzone_);
    }
    if (!focused_) {  // connected, with nothing held (the keyboard's keys SDL has already let go)
        const bool connected = s.connected;
        s = PadState{};
        s.connected = connected;
    }
    if (port == 0) {
        const PadState k = keyboard(keys_, focused_, alt_enter_);
        s.connected = true;
        s.buttons |= k.buttons;
        for (int i = 0; i < 8; ++i) s.analog[i] = std::max(s.analog[i], k.analog[i]);
        for (int i = 0; i < 4; ++i) s.thumbs[i] = stronger(s.thumbs[i], k.thumbs[i]);
    }
    if (uint32_t wait = wait_release_[port].load(std::memory_order_relaxed)) {
        // (Above 30 of 255: XInput's own trigger threshold, so a trigger
        // resting a little pressed counts as let go.)
        uint32_t held = s.buttons;
        for (uint32_t i = 0; i < 8; ++i)
            if (s.analog[i] > 30) held |= 0x10000u << i;
        wait &= held;
        wait_release_[port].store(wait, std::memory_order_relaxed);
        s.buttons = uint16_t(s.buttons & ~wait);
        for (uint32_t i = 0; i < 8; ++i)
            if (wait & (0x10000u << i)) s.analog[i] = 0;
    }
    return s;
}

void Input::hold_until_released() {
    for (auto& wait : wait_release_) wait.store(0xFFFFFFu, std::memory_order_relaxed);
}

void Input::set_keys(const std::vector<std::string> (&names)[kControlCount]) {
    for (uint32_t c = 0; c < kControlCount; ++c) {
        keys_[c].clear();
        for (const std::string& n : names[c]) {
            const SDL_Scancode s = SDL_GetScancodeFromName(n.c_str());
            if (s != SDL_SCANCODE_UNKNOWN) {
                keys_[c].push_back(int(s));
                continue;
            }
            // Said once a name and control: the keys are set again with every
            // change in the settings menu (each step of a slider dragged), which
            // repeated this line in the log dozens of times.
            static std::set<std::pair<std::string, uint32_t>> said;
            if (said.emplace(n, c).second)
                std::printf("qilin_run: no key is called \"%s\" (for %s): it does nothing\n", n.c_str(), control_label(Control(c)));
        }
    }
}

void Input::stop_rumble() {
    for (uint32_t n = 0; n < kPorts; ++n) {
        ports_[n].left = ports_[n].right = 0;
        apply_rumble(n, true);
    }
#ifdef _WIN32
    xinput().stop_rumble();
#endif
}

void Input::pause_rumble(bool paused) {
    const bool was = rumble_paused_ != 0;
    if (paused) ++rumble_paused_;
    else if (rumble_paused_) --rumble_paused_;
    if (was != (rumble_paused_ != 0))
        for (uint32_t n = 0; n < kPorts; ++n) apply_rumble(n);
}

void Input::keep_rumbling() {
    // Asked again well inside SDL's longest (0xFFFF ms): the same speeds
    // only move the end on, without a new command to the controller.
    const uint64_t now = SDL_GetTicks();
    if (test_until_ && now >= test_until_) {  // test_rumble's end on XInput: back to what's asked
        test_until_ = 0;
        for (uint32_t n = 0; n < kPorts; ++n) apply_rumble(n);
    }
    for (uint32_t n = 0; n < kPorts; ++n)
        if (const Port& p = ports_[n]; p.pad && p.sent_at && now - p.sent_at >= 30000) apply_rumble(n, true);
}

void Input::test_rumble() {
    if (!rumble_on_) return;
    constexpr uint32_t kFor = 400;  // ms
    const uint16_t speed = uint16_t(0xC000u * rumble_strength_ / 100);
#ifdef _WIN32
    if (!any_sdl_pad()) {
        for (uint32_t n = 0; n < kPorts; ++n) (void)xinput().vibrate(n, speed, speed);
        test_until_ = SDL_GetTicks() + kFor;
        return;
    }
#endif
    for (Port& p : ports_) {
        if (!p.pad) continue;
        SDL_RumbleGamepad(p.pad, speed, speed, kFor);
        p.sent_left = p.sent_right = 0;  // (it ends by itself: as at rest after)
        p.sent_at = 0;
    }
}

bool Input::direct_pad(uint32_t port, PadInputs* out) const {
#ifdef _WIN32
    return port < kPorts && !any_sdl_pad() && xinput_inputs(port, *out);
#else
    (void)port, (void)out;
    return false;
#endif
}

void Input::set_rumble_strength(uint32_t percent) {
    const uint32_t strength = std::min(percent, 100u);
    if (rumble_strength_ == strength) return;
    rumble_strength_ = strength;
    for (uint32_t n = 0; n < kPorts; ++n) apply_rumble(n);
}
void Input::set_stick_deadzone(uint32_t percent) { stick_deadzone_ = std::min(percent, 50u); }

void stick_dead_zone(int16_t* x, int16_t* y, uint32_t percent) {
    const float zone = float(std::min(percent, 50u)) / 100.0f;
    const float fx = float(*x) / 32767.0f, fy = float(*y) / 32767.0f, length = std::sqrt(fx * fx + fy * fy);
    if (length <= zone) {
        *x = *y = 0;
        return;
    }
    const float scale = (length - zone) / (1.0f - zone) / length;
    const auto axis = [&](float v) { return int16_t(std::lround(std::clamp(v * scale * 32767.0f, -32768.0f, 32767.0f))); };
    *x = axis(fx), *y = axis(fy);
}

void Input::set_rumble(bool on) {
    if (rumble_on_ == on) return;
    rumble_on_ = on;
    for (uint32_t n = 0; n < kPorts; ++n) apply_rumble(n);
}

void Input::rumble(uint32_t port, uint16_t left, uint16_t right) {
    if (port >= kPorts) return;
    ports_[port].left = left;
    ports_[port].right = right;
    apply_rumble(port);
}

void Input::apply_rumble(uint32_t port, bool again) {
    Port& slot = ports_[port];
    const bool rest = !rumble_on_ || !focused_ || rumble_paused_ != 0;
    const auto scale = [&](uint16_t speed) { return rest ? uint16_t(0) : uint16_t(uint32_t(speed) * rumble_strength_ / 100); };
    const uint16_t left = scale(slot.left), right = scale(slot.right);
#ifdef _WIN32
    if (!any_sdl_pad()) {
        (void)again;  // (XInput's motors run until changed: nothing to ask again)
        (void)xinput().vibrate(port, left, right);  // (an empty slot is looked at once a second)
        return;
    }
#endif
    if (!slot.pad || (!again && left == slot.sent_left && right == slot.sent_right)) return;
    // XInputSetState's motors run until the game sets them again (as the
    // XInput path above has them), so the rumble is held as long as SDL
    // allows (its longest, about 65 s), and asked for again before that
    // ends (keep_rumbling), rather than ending after 250 ms: a game that
    // starts the motors and stops them later felt only a tap.
    constexpr uint32_t kUntilChanged = 0xFFFF;
    if (SDL_RumbleGamepad(slot.pad, left, right, kUntilChanged)) {
        slot.sent_left = left;
        slot.sent_right = right;
        slot.sent_at = left || right ? std::max<uint64_t>(SDL_GetTicks(), 1) : 0;
    } else {  // a controller without motors: tried again when the game asks again
        slot.sent_left = slot.sent_right = 0;
        slot.sent_at = 0;
    }
}

bool hold_key(const std::string& name, bool down) {
    const SDL_Scancode code = SDL_GetScancodeFromName(name.c_str());
    if (code <= SDL_SCANCODE_UNKNOWN || code >= SDL_SCANCODE_COUNT) return false;
    g_held[size_t(code)] = down;
    return true;
}

}  // namespace qilin::platform
