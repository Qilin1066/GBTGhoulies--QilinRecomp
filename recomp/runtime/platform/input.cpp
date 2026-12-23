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
#include <string_view>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
#if defined(__linux__) && !defined(__ANDROID__)
#include <cerrno>
#include <unistd.h>

#include "linux_pads.hpp"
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
    XiVibration sent[4] = {};
    bool sent_any[4] = {};  // `sent` is what the slot's motors have (not after a new connection)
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
            sent_any[slot] = false;
            std::printf("qilin_run: controller %u removed\n", slot + 1);
        }
        return present[slot];
    }

    bool vibrate(uint32_t slot, uint16_t left, uint16_t right) {
        if (!set_state || slot >= 4) return false;
        XiState state{};
        if (!present[slot] && !read(slot, &state)) return false;
        // The game sets its motors every frame: only a change is a command to the controller.
        if (sent_any[slot] && sent[slot].left == left && sent[slot].right == right) return true;
        XiVibration vibration{left, right};
        const DWORD result = set_state(slot, &vibration);
        if (result == ERROR_DEVICE_NOT_CONNECTED) present[slot] = false;
        sent[slot] = vibration;
        sent_any[slot] = result == ERROR_SUCCESS;
        return result == ERROR_SUCCESS;
    }

    void stop_rumble() {
        if (!set_state) return;
        XiVibration zero{};
        for (uint32_t slot = 0; slot < 4; ++slot)
            if (present[slot]) set_state(slot, &zero), sent_any[slot] = false;
    }
};
XInputApi& xinput() {
    static XInputApi api;
    return api;
}
#endif

// Two inputs on one stick axis (controller and keyboard): the larger push wins.
int16_t stronger(int16_t a, int16_t b) { return std::abs(int(a)) >= std::abs(int(b)) ? a : b; }

// Another device's state added to `s`: a button on either, the larger push.
void merge(PadState& s, const PadState& other) {
    s.buttons |= other.buttons;
    for (int i = 0; i < 8; ++i) s.analog[i] = std::max(s.analog[i], other.analog[i]);
    for (int i = 0; i < 4; ++i) s.thumbs[i] = stronger(s.thumbs[i], other.thumbs[i]);
    s.fight = s.fight || other.fight;
    s.connected = s.connected || other.connected;
}

// Keys a test run holds (hold_key), by scancode.
std::array<bool, SDL_SCANCODE_COUNT> g_held{};

constexpr std::string_view kTouchName = "On-screen controls";  // TouchPad.java's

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
// `mouse`: the mouse's buttons down, which the keys can name too (key_code).
PadState keyboard(const std::array<std::vector<int>, kControlCount>& keys, const std::vector<int>& walk, const std::vector<int>& fight, uint32_t mouse,
                  bool focused, std::atomic<bool>& alt_enter) {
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
    auto any_down = [&](const std::vector<int>& list) {
        return std::ranges::any_of(list, [&](int s) {
            if (s > SDL_SCANCODE_COUNT && s < SDL_SCANCODE_COUNT + 32) return focused && (mouse >> (s - SDL_SCANCODE_COUNT) & 1) != 0;
            if (s <= SDL_SCANCODE_UNKNOWN || s >= SDL_SCANCODE_COUNT) return false;
            if (not_start && s == SDL_SCANCODE_RETURN && !g_held[static_cast<size_t>(s)]) return false;
            return (key && s < key_count && key[s]) || g_held[static_cast<size_t>(s)];
        });
    };
    auto down = [&](Control c) { return any_down(keys[c]); };
    auto axis = [&](Control neg, Control pos) { return int16_t((down(pos) ? 32767 : 0) - (down(neg) ? 32767 : 0)); };
    for (const auto& [c, bit] : kButtons)
        if (down(c)) k.buttons |= bit;
    for (const auto& [c, a] : kAnalog)
        if (down(c)) k.analog[a] = 255;
    k.thumbs[0] = axis(kCtlLeftStickLeft, kCtlLeftStickRight);
    k.thumbs[1] = axis(kCtlLeftStickDown, kCtlLeftStickUp);
    k.thumbs[2] = axis(kCtlRightStickLeft, kCtlRightStickRight);
    k.thumbs[3] = axis(kCtlRightStickDown, kCtlRightStickUp);
    if ((k.thumbs[0] || k.thumbs[1]) && any_down(walk)) k.thumbs[0] /= 2, k.thumbs[1] /= 2;
    k.fight = any_down(fight);
    return k;
}

// A key's name as a scancode, or past them (SDL_SCANCODE_COUNT + n) the
// mouse's button n; 0 for no key.
int key_code(const std::string& name) {
    if (const uint32_t button = mouse_button_from_name(name)) return SDL_SCANCODE_COUNT + int(button);
    return int(SDL_GetScancodeFromName(name.c_str()));
}

// What is pressed in `s`: the digital buttons' bits and above them (16 up)
// the analog ones', and the fighting button's (24). (Above 30 of 255: XInput's own trigger threshold, so a
// trigger resting a little pressed counts as let go.)
constexpr uint32_t kFightBit = 1u << 24;
uint32_t held_bits(const PadState& s) {
    uint32_t held = s.buttons;
    for (uint32_t i = 0; i < 8; ++i)
        if (s.analog[i] > 30) held |= 0x10000u << i;
    if (s.fight) held |= kFightBit;
    return held;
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
    auto value = [&](Control c) { return uint32_t(pad[c]) < kPadInputCount ? std::clamp(in[pad[c]], 0, 32768) : 0; };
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
#if defined(__linux__) && !defined(__ANDROID__)
    for (const std::string& name : refused_pads())
        std::printf("qilin_run: %s is connected, but this account may not read it, so it isn't used; the steam-devices package has the udev "
                    "rules that allow it\n", name.c_str());
#endif
    return true;
}

#if defined(__linux__) && !defined(__ANDROID__)
const std::vector<std::string>& Input::refused_pads() {
    if (const uint64_t now = SDL_GetTicks(); refused_at_ && now - refused_at_ < 3000) return refused_;
    refused_at_ = std::max<uint64_t>(SDL_GetTicks(), 1);
    refused_.clear();
    std::string list;
    if (std::FILE* const f = std::fopen("/proc/bus/input/devices", "r")) {  // (no size to read it by)
        char part[4096];
        for (size_t got; (got = std::fread(part, 1, sizeof part, f)) > 0;) list.append(part, got);
        std::fclose(f);
    }
    for (const ListedPad& pad : listed_pads(list))
        if (access(("/dev/input/" + pad.event).c_str(), R_OK) != 0 && errno == EACCES && std::ranges::find(refused_, pad.name) == refused_.end())
            refused_.push_back(pad.name);
    if (refused_.empty()) return refused_;
    // (One SDL reads another way, through its hidraw device, is there all the same.)
    int count = 0;
    SDL_JoystickID* const sticks = SDL_GetJoysticks(&count);
    if (count > 0) refused_.clear();
    SDL_free(sticks);
    return refused_;
}
#endif

Input::~Input() {
    stop_rumble();
    for (Port& p : ports_)
        if (p.pad) SDL_CloseGamepad(p.pad);
    if (touch_) SDL_CloseGamepad(touch_);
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
    if (const char* name = SDL_GetJoystickNameForID(SDL_JoystickID(id)); name && std::string_view(name) == kTouchName) {
        if (touch_) return;
        touch_ = SDL_OpenGamepad(SDL_JoystickID(id));
        if (!touch_) return;
        touch_id_ = id;
        ports_[0].sent_left = ports_[0].sent_right = 0;
        std::printf("qilin_run: on-screen controls, with controller 1\n");
        return;
    }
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
        if (n == 0 && touch_) SDL_RumbleGamepad(touch_, 0, 0, 0);  // the controller's motors now, not the phone's
        p.id = id;
        std::erase(unused_, id);
        p.left = p.right = 0;
        char kind[16];
        std::snprintf(kind, sizeof kind, "%04x:%04x", unsigned(SDL_GetGamepadVendor(p.pad)), unsigned(SDL_GetGamepadProduct(p.pad)));
        p.kind = SDL_GetGamepadVendor(p.pad) ? kind : "";
        if (gyro_ != Settings::Gyro::Off) listen_to_gyro(p.pad);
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
    if (touch_ && id == touch_id_) {
        SDL_CloseGamepad(touch_);
        touch_ = nullptr, touch_id_ = 0;
        return;
    }
    std::erase(unused_, id);
    for (uint32_t n = 0; n < kPorts; ++n) {
        Port& p = ports_[n];
        if (p.id != id) continue;
        SDL_RumbleGamepad(p.pad, 0, 0, 0);
        SDL_CloseGamepad(p.pad);
        p = Port{};
        // A control it had switched to stay on stayed on without it, and for
        // the next controller. (Port 1's may be the keyboard's: pressed again there.)
        forget_buttons(n);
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
        if (!focused_) {
            const std::lock_guard lock(mouse_mutex_);
            mouse_buttons_.store(0, std::memory_order_relaxed);
            drop_mouse();
        }
    }
    // The mouse's (a finger's on a touch screen, which SDL gives as the
    // mouse's too, isn't: it works the menu).
    if ((e.type == SDL_EVENT_MOUSE_BUTTON_DOWN || e.type == SDL_EVENT_MOUSE_BUTTON_UP) && e.button.which != SDL_TOUCH_MOUSEID && e.button.button < kWheelUp) {
        const uint32_t bit = 1u << e.button.button;
        const std::lock_guard lock(mouse_mutex_);
        if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
            mouse_buttons_.fetch_or(bit, std::memory_order_relaxed);
            if (e.button.button < clicked_.size()) clicked_[e.button.button] = SDL_GetTicks();
        } else {
            mouse_buttons_.fetch_and(~bit, std::memory_order_relaxed);
        }
    }
    if (e.type == SDL_EVENT_MOUSE_WHEEL && e.wheel.which != SDL_TOUCH_MOUSEID) {
        // (A touchpad's scrolling comes in small parts of a step.)
        const std::lock_guard lock(mouse_mutex_);
        wheel_rest_ += std::clamp(e.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -e.wheel.y : e.wheel.y, -10.0f, 10.0f);
        const float steps = std::trunc(wheel_rest_);
        wheel_rest_ -= steps;
        if (steps != 0) wheel_[steps < 0].add(SDL_GetTicks(), uint32_t(std::abs(steps)));
    }
    if (e.type == SDL_EVENT_MOUSE_MOTION && mouse_use_ != MouseUse::Play && e.motion.which != SDL_TOUCH_MOUSEID) {
        const std::lock_guard lock(mouse_mutex_);
        if (mouse_use_ == MouseUse::Camera) {
            turned_ += e.motion.xrel;
        } else {
            // A stroke of 80 counts one way is a press that way; one begun is
            // forgotten in a fifth of a second's rest.
            const uint64_t now = SDL_GetTicks();
            if (now > stroke_at_ + 200) stroke_x_ = stroke_y_ = 0;
            stroke_at_ = now;
            stroke_x_ += e.motion.xrel, stroke_y_ += e.motion.yrel;
            constexpr float kStroke = 80;
            if (const float x = std::abs(stroke_x_), y = std::abs(stroke_y_); std::max(x, y) >= kStroke) {
                strokes_[y >= x ? (stroke_y_ > 0 ? 1 : 0) : (stroke_x_ > 0 ? 3 : 2)].add(now, 1);
                stroke_x_ = stroke_y_ = 0;
            }
        }
    } else if (e.type == SDL_EVENT_MOUSE_MOTION && mouse_stick_ && e.motion.which != SDL_TOUCH_MOUSEID) {
        // 60 counts of quick movement are a full push at 100%.
        const float gain = float(mouse_speed_) / 100.0f / 60.0f;
        const std::lock_guard lock(mouse_mutex_);
        settle_mouse(SDL_GetTicks());
        mouse_x_ += e.motion.xrel * gain;
        mouse_y_ -= e.motion.yrel * gain;
        if (const float length = std::sqrt(mouse_x_ * mouse_x_ + mouse_y_ * mouse_y_); length > 1.0f) mouse_x_ /= length, mouse_y_ /= length;
    }
    if (!started_) return;
    if (e.type == SDL_EVENT_GAMEPAD_SENSOR_UPDATE && e.gsensor.sensor == SDL_SENSOR_GYRO) {
        const std::lock_guard lock(mouse_mutex_);
        for (Port& p : ports_) {
            if (!p.id || p.id != uint32_t(e.gsensor.which)) continue;
            // SDL's axes: x to the right, y up, z towards the player; turning
            // left and tilting up are positive.
            const float now[2] = {-e.gsensor.data[1], e.gsensor.data[0]};
            const uint64_t at = e.gsensor.timestamp;
            const float passed = p.turned_at && at > p.turned_at ? std::min(float(at - p.turned_at) * 1e-9f, 0.1f) : 0.0f;
            p.turned_at = std::max<uint64_t>(at, 1);
            // Lying nearly still, what it reads is its own error, learnt over some seconds.
            const bool still = std::abs(now[0] - p.still[0]) < 0.05f && std::abs(now[1] - p.still[1]) < 0.05f;
            for (int i = 0; i < 2; ++i) {
                if (still) p.still[i] = std::clamp(p.still[i] + (now[i] - p.still[i]) * std::min(passed / 3.0f, 1.0f), -0.2f, 0.2f);
                p.turn[i] += (now[i] - p.still[i] - p.turn[i]) * (1.0f - std::exp(-passed / 0.015f));
            }
        }
        return;
    }
    if (e.type == SDL_EVENT_GAMEPAD_ADDED) attach(uint32_t(e.gdevice.which));
    else if (e.type == SDL_EVENT_JOYSTICK_ADDED) SDL_IsGamepad(e.jdevice.which) ? attach(uint32_t(e.jdevice.which)) : say_unknown(uint32_t(e.jdevice.which));
    else if (e.type == SDL_EVENT_GAMEPAD_REMOVED) detach(uint32_t(e.gdevice.which));
    else if (e.type == SDL_EVENT_JOYSTICK_REMOVED) std::erase(unknown_, uint32_t(e.jdevice.which)), detach(uint32_t(e.jdevice.which));
}

// The mouse's push since the last look: held for a moment, then let go
// (kept, a mouse at rest would hold the stick where it last moved).
void Input::settle_mouse(uint64_t now) const {
    const float left = std::exp(-float(now - std::min(mouse_at_, now)) / 80.0f);
    mouse_at_ = now;
    mouse_x_ *= left, mouse_y_ *= left;
    if (std::abs(mouse_x_) < 0.02f && std::abs(mouse_y_) < 0.02f) mouse_x_ = mouse_y_ = 0;
}

void Input::Taps::add(uint64_t now, uint32_t more) {
    const uint64_t done = (now - std::min(from, now)) / 100;
    if (done >= count) from = now, count = std::min(more, 4u);
    else count = std::min(count + more, uint32_t(done) + 4);  // (a wheel spun fast stops with the hand)
}
bool Input::Taps::down(uint64_t now) const { return now >= from && (now - from) / 100 < count && (now - from) % 100 < 50; }

// A click let go before the game's next look (a touchpad's tap is both at
// once) was never seen: each button counts as down for at least 50 ms.
uint32_t Input::mouse_down(uint64_t now) const {
    uint32_t down = mouse_buttons_.load(std::memory_order_relaxed);
    for (uint32_t n = 0; n < clicked_.size(); ++n)
        if (clicked_[n] && now < clicked_[n] + 50) down |= 1u << n;
    mouse_wait_ &= down;
    down &= ~mouse_wait_;
    if (wheel_[0].down(now)) down |= 1u << kWheelUp;
    if (wheel_[1].down(now)) down |= 1u << kWheelDown;
    return down;
}

void Input::drop_mouse() {
    for (Taps& t : wheel_) t = {};
    for (Taps& t : strokes_) t = {};
    clicked_ = {};
    wheel_rest_ = stroke_x_ = stroke_y_ = turned_ = 0;
}

void Input::mouse_use(MouseUse use) {
    const std::lock_guard lock(mouse_mutex_);
    const MouseUse was = mouse_use_.exchange(use);
    if (was == use) return;
    mouse_x_ = mouse_y_ = 0;
    if (was != MouseUse::Menus && use != MouseUse::Menus) return;
    mouse_wait_ |= mouse_buttons_.load(std::memory_order_relaxed);
    drop_mouse();
}

float Input::take_mouse_turn() {
    const std::lock_guard lock(mouse_mutex_);
    const uint64_t now = SDL_GetTicks(), last = std::exchange(turn_taken_, now);
    const float counts = std::exchange(turned_, 0.0f);
    if (now > last + 250 || !focused_) return 0;
    // At 100%, 4500 counts all the way round.
    return counts * 0.08f * float(mouse_speed_) / 100.0f * (mouse_invert_ ? -1.0f : 1.0f);
}

void Input::configure(const Settings& s) {
    response_.own_right_zone = s.right_stick_deadzone.has_value();
    response_.right_zone = std::min(s.right_stick_deadzone.value_or(0), 50u);
    response_.outer = std::min(s.stick_outer, 30u);
    response_.curve = std::clamp(s.stick_curve, 50u, 200u);
    response_.trigger_zone = std::min(s.trigger_deadzone, 50u);
    response_.trigger_full = std::clamp(s.trigger_full, 10u, 100u);
    response_.direct = s.stick_direct;
    stick_shift_ = s.stick_shift, gyro_button_ = s.gyro_button, fight_button_ = s.fight_button;
    {
        const std::lock_guard lock(hands_mutex_);
        if (stick_keep_ != s.stick_keep || shift_stays_ != s.stick_shift_stays)  // (nothing stays on that no button ends)
            for (SteadyHands& h : hands_) h.push = {}, h.shift = {};
        stick_keep_ = s.stick_keep, shift_stays_ = s.stick_shift_stays;
        shortest_press_ = std::min(s.shortest_press, 500u), ignore_repeats_ = std::min(s.ignore_repeats, 1000u);
        steady_sticks_ = std::min(s.steady_sticks, 100u);
    }
    gyro_speed_ = std::clamp(s.gyro_speed, 10u, 400u);
    own_pads_ = s.own_pads;
    if (std::exchange(gyro_, s.gyro) != s.gyro)
        for (const Port& p : ports_)
            if (p.pad) listen_to_gyro(p.pad);
    if (std::exchange(shared_, s.shared_controllers) != s.shared_controllers)
        for (uint32_t n = 0; n < kPorts; ++n) forget_buttons(n), apply_rumble(n);
    mouse_speed_ = std::clamp(s.mouse_speed, 10u, 400u);
    mouse_invert_ = s.mouse_invert;
    if (const bool stick = s.mouse_stick || mouse_turns_camera(s); std::exchange(mouse_stick_, stick) != stick) {
        const std::lock_guard lock(mouse_mutex_);
        mouse_x_ = mouse_y_ = 0;
    }
    walk_keys_.clear();
    for (const std::string& name : s.walk_keys)
        if (const int code = key_code(name)) walk_keys_.push_back(code);
    fight_keys_.clear();
    for (const std::string& name : s.fight_keys)
        if (const int code = key_code(name)) fight_keys_.push_back(code);
    uint32_t toggled = 0, repeated = 0;
    const auto add = [&](Control c, uint32_t bit) {
        if (s.hold[c] == Hold::Toggle) toggled |= bit;
        if (s.hold[c] == Hold::Repeat) repeated |= bit;
    };
    for (const auto& [c, bit] : kButtons) add(c, bit);
    for (const auto& [c, a] : kAnalog) add(c, 0x10000u << a);
    // (A control no longer kept on is let go with the setting.)
    for (auto& on : kept_on_) on.fetch_and(toggled, std::memory_order_relaxed);
    toggled_ = toggled, repeated_ = repeated;
}

bool Input::any_sdl_pad() const {
    for (const Port& p : ports_)
        if (p.pad) return true;
    return false;
}

std::string Input::pad_name(uint32_t port) const {
    SDL_Gamepad* const pad = motors(port);
    if (!pad) return {};
    const char* name = SDL_GetGamepadName(pad);
    return name && *name ? name : "a controller";
}

std::string Input::pad_kind(uint32_t port) const { return port < kPorts ? ports_[port].kind : std::string(); }

uint32_t Input::first_port() const {
    for (uint32_t n = 0; n < kPorts; ++n)
        if (ports_[n].pad) return n;
    return 0;
}

const PadMap& Input::layout(uint32_t port) const {
    const auto own = own_pads_.find(ports_[port].kind);
    return own == own_pads_.end() ? pad_ : own->second;
}

void Input::forget_buttons(uint32_t port) const {
    pad_held_[port].store(0, std::memory_order_relaxed);
    kept_on_[port].store(0, std::memory_order_relaxed);
    toggle_down_[port].store(0, std::memory_order_relaxed);
    const std::lock_guard lock(hands_mutex_);
    hands_[port] = {};
}

void Input::listen_to_gyro(SDL_Gamepad* pad) const {
    if (SDL_GamepadHasSensor(pad, SDL_SENSOR_GYRO)) SDL_SetGamepadSensorEnabled(pad, SDL_SENSOR_GYRO, gyro_ != Settings::Gyro::Off);
}

SDL_Gamepad* Input::motors(uint32_t port) const {
    if (port >= kPorts) return nullptr;
    return ports_[port].pad || port ? ports_[port].pad : touch_;
}

bool Input::uses(uint32_t id) const {
    return (touch_ && id == touch_id_) || std::ranges::any_of(ports_, [&](const Port& p) { return p.pad && p.id == id; });
}

void Input::touch(const PadInputs& pressed) {
    const std::lock_guard lock(touched_mutex_);
    touched_ = pressed;
    touch_used_ = touch_used_ || std::ranges::any_of(pressed, [](int32_t v) { return v != 0; });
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
    if (shared_) return 0;                    // (they are all on port 1)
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

namespace {
// An SDL gamepad's own inputs, or false with none there.
bool gamepad_inputs(SDL_Gamepad* g, PadInputs& in) {
    if (g && SDL_GamepadConnected(g)) {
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
        in = PadInputs{};
        // The buttons an Xbox controller has none for, by ExtraInput.
        static constexpr std::pair<uint32_t, SDL_GamepadButton> kSdlExtras[] = {
            {kExtraPaddle1, SDL_GAMEPAD_BUTTON_RIGHT_PADDLE1}, {kExtraPaddle2, SDL_GAMEPAD_BUTTON_LEFT_PADDLE1},
            {kExtraPaddle3, SDL_GAMEPAD_BUTTON_RIGHT_PADDLE2}, {kExtraPaddle4, SDL_GAMEPAD_BUTTON_LEFT_PADDLE2},
            {kExtraTouchpad, SDL_GAMEPAD_BUTTON_TOUCHPAD}, {kExtraMisc, SDL_GAMEPAD_BUTTON_MISC1}};
        for (const auto& [c, b] : kSdlExtras) in[c] = SDL_GetGamepadButton(g, b) ? 32767 : 0;
        for (const auto& [c, b] : kSdlButtons) in[c] = SDL_GetGamepadButton(g, b) ? 32767 : 0;
        in[kCtlLeftTrigger] = axis(SDL_GAMEPAD_AXIS_LEFT_TRIGGER);
        in[kCtlRightTrigger] = axis(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER);
        // SDL's stick y runs positive down.
        halves(in, kCtlLeftStickLeft, kCtlLeftStickRight, axis(SDL_GAMEPAD_AXIS_LEFTX));
        halves(in, kCtlLeftStickUp, kCtlLeftStickDown, axis(SDL_GAMEPAD_AXIS_LEFTY));
        halves(in, kCtlRightStickLeft, kCtlRightStickRight, axis(SDL_GAMEPAD_AXIS_RIGHTX));
        halves(in, kCtlRightStickUp, kCtlRightStickDown, axis(SDL_GAMEPAD_AXIS_RIGHTY));
        return true;
    }
    return false;
}
}  // namespace

bool Input::own_inputs(uint32_t port, PadInputs& in) const {
    if (port >= kPorts) return false;
    const bool there = gamepad_inputs(ports_[port].pad, in);
    if (PadInputs touched{}; port == 0 && gamepad_inputs(touch_, touched)) {  // the on-screen controls beside it: the stronger of the two
        for (size_t i = 0; i < in.size(); ++i) in[i] = there ? std::max(in[i], touched[i]) : touched[i];
        return true;
    }
    if (port == 0) {
        const std::lock_guard lock(touched_mutex_);
        if (touch_used_) {
            for (size_t i = 0; i < in.size(); ++i) in[i] = there ? std::max(in[i], touched_[i]) : touched_[i];
            return true;
        }
    }
    if (there) return true;
#ifdef _WIN32
    // No controller through SDL: Windows' XInput slot of the same number.
    if (!any_sdl_pad() && xinput_inputs(port, in)) return true;
#endif
    return false;
}

PadState Input::respond(PadInputs in, uint16_t held, const PadMap& pad) const {
    for (const Control c : {kCtlLeftTrigger, kCtlRightTrigger}) in[c] = trigger_response(in[c], response_.trigger_zone, response_.trigger_full);
    // The controller's own sticks, before the layout: after it, with the
    // sticks swapped, a worn right stick's dead zone was the left one's.
    const auto stick = [&](Control up, uint32_t zone) {  // (each up, down, left, right)
        const auto side = [&](uint32_t neg, uint32_t pos) { return int16_t(std::clamp(in[pos] - in[neg], -32768, 32767)); };
        int16_t x = side(up + 2, up + 3), y = side(up + 1, up);
        stick_response(&x, &y, response_.direct ? std::max(zone, 8u) : zone, response_.outer, response_.curve);
        halves(in, Control(up + 2), Control(up + 3), x);
        halves(in, Control(up + 1), up, y);
    };
    stick(kCtlLeftStickUp, stick_deadzone_);
    stick(kCtlRightStickUp, response_.own_right_zone ? response_.right_zone : stick_deadzone_);
    // One-handed: with the button held the left stick is the right one, and
    // the button isn't also the control it would press.
    if (stick_shift_ != kControlCount) {
        const bool shifted = in[stick_shift_] >= 16384;
        in[stick_shift_] = 0;
        for (uint32_t way = 0; shifted && way < 4; ++way)
            in[kCtlRightStickUp + way] = std::max(in[kCtlRightStickUp + way], std::exchange(in[kCtlLeftStickUp + way], 0));
    }
    PadState s = map_pad(in, pad, held);
    if (response_.direct)
        for (int16_t& v : s.thumbs) v = past_game_zone(v);
    return s;
}

PadState Input::mouse_and_keys() const {
    const std::lock_guard lock(mouse_mutex_);
    const uint64_t now = SDL_GetTicks();
    const uint32_t down = mouse_down(now);
    const bool menus = mouse_use_ == MouseUse::Menus;
    PadState k = keyboard(keys_, walk_keys_, fight_keys_, menus ? 0 : down, focused_, alt_enter_);
    if (menus && focused_) {
        if (down & (1u << SDL_BUTTON_LEFT)) k.analog[kPadA] = 255;
        if (down & (1u << SDL_BUTTON_RIGHT)) k.analog[kPadB] = 255;
        constexpr uint16_t kWays[] = {kPadUp, kPadDown, kPadLeft, kPadRight};
        for (uint32_t n = 0; n < 4; ++n)
            if (strokes_[n].down(now) || (n < 2 && wheel_[n].down(now))) k.buttons |= kWays[n];
    }
    if (mouse_stick_ && mouse_use_ == MouseUse::Play && focused_) {
        settle_mouse(now);
        // From 30% on, as the game takes it, but the way the mouse went: its
        // dead zone on each axis bent a slanting move to the nearer one.
        int16_t x = int16_t(std::lround(mouse_x_ * 32767.0f)), y = int16_t(std::lround(mouse_y_ * 32767.0f));
        stick_dead_zone(&x, &y, 30);
        k.thumbs[2] = stronger(k.thumbs[2], past_game_zone(x));
        k.thumbs[3] = stronger(k.thumbs[3], past_game_zone(y));
    }
    return k;
}

bool Input::look(uint32_t port, PadInputs* own, PadState* read) const {
    PadInputs in{};
    if (!own_inputs(port, in)) return false;
    if (own) *own = in;
    if (read) *read = respond(in, 0, layout(port)), read->connected = true;
    return true;
}

int Input::battery(uint32_t port) const {
    if (port >= kPorts || !ports_[port].pad) return -1;
    int percent = -1;
    return SDL_GetGamepadPowerInfo(ports_[port].pad, &percent) == SDL_POWERSTATE_ON_BATTERY ? percent : -1;
}

void Input::make_first(uint32_t port) {
    if (port == 0 || port >= kPorts || !ports_[port].pad) return;
    std::swap(ports_[0], ports_[port]);
    for (const uint32_t n : {0u, port}) {
        forget_buttons(n);
        if (!ports_[n].pad) continue;
        SDL_SetGamepadPlayerIndex(ports_[n].pad, int(n));
        std::printf("qilin_run: controller %u: %s now\n", n + 1, pad_name(n).c_str());
    }
    // The rumble asked for belongs to the port, not to the controller that was on it.
    std::swap(ports_[0].left, ports_[port].left), std::swap(ports_[0].right, ports_[port].right);
    apply_rumble(0), apply_rumble(port);
}

uint32_t Input::sticks_rest_at() const {
    float most = 0;
    for (uint32_t port = 0; port < kPorts; ++port) {
        PadInputs in{};
        if (!own_inputs(port, in)) continue;
        for (const uint32_t first : {uint32_t(kCtlLeftStickUp), uint32_t(kCtlRightStickUp)}) {  // each up, down, left, right
            const float x = float(in[first + 3] - in[first + 2]), y = float(in[first] - in[first + 1]);
            most = std::max(most, std::sqrt(x * x + y * y));
        }
    }
    return uint32_t(std::ceil(std::min(most / 32767.0f, 1.0f) * 100.0f));
}

// The controls set to stay on or to repeat. Without the focus nothing is
// pressed and nothing changes: one that is on is on again with it.
void Input::keep_and_repeat(uint32_t port, PadState& s) const {
    if (!(toggled_ | repeated_) || !focused_) return;
    const uint32_t held = held_bits(s);
    uint32_t on = held;
    if (toggled_) {
        const uint32_t down = held & toggled_, pressed = down & ~toggle_down_[port].exchange(down, std::memory_order_relaxed);
        on = (on & ~toggled_) | (kept_on_[port].fetch_xor(pressed, std::memory_order_relaxed) ^ pressed);
    }
    // Ten presses a second: 50 ms are at least one of the game's frames, at 30 a second too.
    if (SDL_GetTicks() / 50 & 1) on &= ~repeated_;
    const uint32_t changed = held ^ on;
    s.buttons = uint16_t(s.buttons ^ (changed & 0xFFFF));
    for (uint32_t i = 0; i < 8; ++i)
        if (changed & (0x10000u << i)) s.analog[i] = (on & (0x10000u << i)) ? 255 : 0;
}

// The gyroscope's push on its stick, the larger of the two on each axis.
void Input::add_turning(uint32_t port, bool wanted, PadState& s) const {
    float x = 0, y = 0;
    {
        const std::lock_guard lock(mouse_mutex_);
        const Port& p = ports_[port];
        // (Readings that have stopped are no turning.)
        if (!wanted || !p.turned_at || SDL_GetTicksNS() > p.turned_at + 100'000'000) return;
        x = p.turn[0], y = p.turn[1];
    }
    if (std::sqrt(x * x + y * y) < 0.05f) return;  // (a hand's tremble)
    // Three radians a second are a full push at 100%.
    const float gain = float(gyro_speed_) / 100.0f / 3.0f;
    x *= gain, y *= gain;
    if (const float length = std::sqrt(x * x + y * y); length > 1.0f) x /= length, y /= length;
    const int first = gyro_ == Settings::Gyro::Right ? 2 : 0;
    s.thumbs[first] = stronger(s.thumbs[first], past_game_zone(int16_t(std::lround(x * 32767.0f))));
    s.thumbs[first + 1] = stronger(s.thumbs[first + 1], past_game_zone(int16_t(std::lround(y * 32767.0f))));
}

PadState Input::pad_state(uint32_t port) const {
    PadState s;
    if (PadInputs in{}; own_inputs(port, in)) {
        pad_there_[port].store(true, std::memory_order_relaxed);
        const std::lock_guard lock(hands_mutex_);
        SteadyHands& hands = hands_[port];
        if (steady_sticks_) {
            const uint64_t now = SDL_GetTicks();
            for (const auto& [up, stick] : {std::pair{kCtlLeftStickUp, &hands.left}, std::pair{kCtlRightStickUp, &hands.right}}) {
                float x = float(in[up + 3] - in[up + 2]) / 32767.0f, y = float(in[up] - in[up + 1]) / 32767.0f;
                stick->follow(&x, &y, now, steady_sticks_);
                const auto whole = [](float v) { return int16_t(std::lround(std::clamp(v, -1.0f, 1.0f) * 32767.0f)); };
                halves(in, Control(up + 2), Control(up + 3), whole(x));
                halves(in, Control(up + 1), up, whole(y));
            }
        }
        // (Read before either is taken out of the inputs: one button can be both, or the gyroscope's too.)
        const bool keep = stick_keep_ != kControlCount && in[stick_keep_] >= 16384;
        // (Without the focus a press is another program's: what stays on isn't changed by it.)
        if (shift_stays_ && stick_shift_ != kControlCount && focused_) in[stick_shift_] = hands.shift.apply(in[stick_shift_] >= 16384) ? 32767 : 0;
        const bool turning = gyro_button_ == kControlCount || in[gyro_button_] >= 16384;
        const bool fight = fight_button_ != kControlCount && in[fight_button_] >= 16384;
        if (fight_button_ != kControlCount && fight_button_ != stick_shift_) in[fight_button_] = 0;
        // (The button that keeps the push isn't also the control it would press; respond does the same for the other.)
        if (stick_keep_ != kControlCount && stick_keep_ != stick_shift_) in[stick_keep_] = 0;
        s = respond(in, pad_held_[port].load(std::memory_order_relaxed), layout(port));
        s.connected = true, s.fight = fight;
        pad_held_[port].store(s.buttons, std::memory_order_relaxed);
        if (stick_keep_ != kControlCount && focused_) hands.push.apply(keep, &s.thumbs[0], &s.thumbs[1]);
        if (gyro_ != Settings::Gyro::Off) add_turning(port, turning, s);
    } else {
        pad_held_[port].store(0, std::memory_order_relaxed);
        // (One read through Windows' XInput goes without an event of SDL's: detach never hears of it.)
        if (pad_there_[port].exchange(false, std::memory_order_relaxed)) forget_buttons(port);
    }
    return s;
}

PadState Input::state(uint32_t port) const {
    PadState s;
    if (port >= kPorts || (shared_ && port)) return s;
    s = pad_state(port);
    if (shared_)
        for (uint32_t n = 1; n < kPorts; ++n) merge(s, pad_state(n));
    if (!s.connected && port) kept_on_[port].store(0, std::memory_order_relaxed);  // (port 1's may be the keyboard's)
    if (!focused_) {  // connected, with nothing held (the keyboard's keys SDL has already let go)
        const bool connected = s.connected;
        s = PadState{};
        s.connected = connected;
    }
    if (port == 0) {
        merge(s, mouse_and_keys());
        s.connected = true;
    }
    if (uint32_t wait = wait_release_[port].load(std::memory_order_relaxed)) {
        wait &= held_bits(s);
        wait_release_[port].store(wait, std::memory_order_relaxed);
        s.buttons = uint16_t(s.buttons & ~wait);
        for (uint32_t i = 0; i < 8; ++i)
            if (wait & (0x10000u << i)) s.analog[i] = 0;
        if (wait & kFightBit) s.fight = false;
    }
    if (shortest_press_ || ignore_repeats_) {
        const std::lock_guard lock(hands_mutex_);
        const uint32_t refused = held_bits(s) & ~hands_[port].presses.taken(held_bits(s), SDL_GetTicks(), shortest_press_, ignore_repeats_);
        s.buttons = uint16_t(s.buttons & ~refused);
        for (uint32_t i = 0; i < 8; ++i)
            if (refused & (0x10000u << i)) s.analog[i] = 0;
        if (refused & kFightBit) s.fight = false;
    }
    keep_and_repeat(port, s);
    return s;
}

void Input::hold_until_released() {
    for (auto& wait : wait_release_) wait.store(0xFFFFFFu | kFightBit, std::memory_order_relaxed);
    const std::lock_guard lock(mouse_mutex_);
    drop_mouse();
}

void Input::set_keys(const std::vector<std::string> (&names)[kControlCount]) {
    for (uint32_t c = 0; c < kControlCount; ++c) {
        keys_[c].clear();
        for (const std::string& n : names[c]) {
            if (const int code = key_code(n)) {
                keys_[c].push_back(code);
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
        pulse_left_ = pulse_right_ = 0;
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
    if (pulse_until_ && now >= pulse_until_) {
        pulse_until_ = 0, pulse_left_ = pulse_right_ = 0;
        for (uint32_t n = 0; n < kPorts; ++n) apply_rumble(n);
    }
    for (uint32_t n = 0; n < kPorts; ++n)
        if (const Port& p = ports_[n]; motors(n) && p.sent_at && now - p.sent_at >= 30000) apply_rumble(n, true);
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
    for (uint32_t n = 0; n < kPorts; ++n) {
        Port& p = ports_[n];
        SDL_Gamepad* const pad = motors(n);
        if (!pad) continue;
        SDL_RumbleGamepad(pad, speed, speed, kFor);
        p.sent_left = p.sent_right = 0;  // (it ends by itself: as at rest after)
        p.sent_at = 0;
    }
}

void Input::pulse(uint16_t left, uint16_t right, uint32_t ms) {
    pulse_left_ = left, pulse_right_ = right;
    pulse_until_ = SDL_GetTicks() + ms;
    for (uint32_t n = 0; n < kPorts; ++n) apply_rumble(n);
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

void stick_response(int16_t* x, int16_t* y, uint32_t percent, uint32_t outer, uint32_t curve) {
    if (percent) stick_dead_zone(x, y, percent);
    if ((!outer && curve == 100) || (!*x && !*y)) return;
    // The outer zone is a part of the whole travel: of what is left past the inner one, more.
    const float zone = float(std::min(percent, 50u)) / 100.0f, end = (1.0f - float(std::min(outer, 30u)) / 100.0f - zone) / (1.0f - zone);
    const float fx = float(*x) / 32767.0f, fy = float(*y) / 32767.0f, length = std::sqrt(fx * fx + fy * fy);
    // (A corner reaches past 1 on controllers whose sticks move in a square: left as far out as it was.)
    float to = length / end;
    if (to < 1.0f) to = std::pow(to, float(std::clamp(curve, 50u, 200u)) / 100.0f);
    else to = std::max(1.0f, length);
    const auto axis = [&](float v) { return int16_t(std::lround(std::clamp(v * to / length * 32767.0f, -32768.0f, 32767.0f))); };
    *x = axis(fx), *y = axis(fy);
}

int16_t past_game_zone(int16_t v) {
    if (!v) return 0;
    const int32_t sent = 9800 + std::min(std::abs(int32_t(v)), 32767) * (32700 - 9800) / 32767;
    return int16_t(v < 0 ? -sent : sent);
}

int32_t trigger_response(int32_t value, uint32_t zone, uint32_t full) {
    if (!zone && full >= 100) return value;
    const int32_t from = int32_t(std::min(zone, 50u)) * 32767 / 100;
    const int32_t to = std::max(from + 32767 / 20, int32_t(std::clamp(full, 10u, 100u)) * 32767 / 100);  // (5% between them at least)
    return int32_t(int64_t(std::clamp(value, from, to) - from) * 32767 / (to - from));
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
    for (uint32_t n = 1; shared_ && !port && n < kPorts; ++n) apply_rumble(n);
}

void Input::apply_rumble(uint32_t port, bool again) {
    Port& slot = ports_[port];
    const bool rest = !rumble_on_ || !focused_ || rumble_paused_ != 0;
    const auto scale = [&](uint16_t speed) { return rest ? uint16_t(0) : uint16_t(uint32_t(speed) * rumble_strength_ / 100); };
    const Port& asked = shared_ ? ports_[0] : slot;  // (sharing, each feels what controller 1 does)
    const bool first = &asked == &ports_[0];  // (a pulse is controller 1's)
    const uint16_t left = scale(first ? std::max(asked.left, pulse_left_) : asked.left);
    const uint16_t right = scale(first ? std::max(asked.right, pulse_right_) : asked.right);
#ifdef _WIN32
    if (!any_sdl_pad()) {
        (void)again;  // (XInput's motors run until changed: nothing to ask again)
        (void)xinput().vibrate(port, left, right);  // (an empty slot is looked at once a second)
        return;
    }
#endif
    SDL_Gamepad* const pad = motors(port);
    if (!pad || (!again && left == slot.sent_left && right == slot.sent_right)) return;
    // XInputSetState's motors run until the game sets them again (as the
    // XInput path above has them), so the rumble is held as long as SDL
    // allows (its longest, about 65 s), and asked for again before that
    // ends (keep_rumbling), rather than ending after 250 ms: a game that
    // starts the motors and stops them later felt only a tap.
    constexpr uint32_t kUntilChanged = 0xFFFF;
    if (SDL_RumbleGamepad(pad, left, right, kUntilChanged)) {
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
