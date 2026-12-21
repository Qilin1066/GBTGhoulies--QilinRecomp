// Controllers, through SDL3's gamepad API, as the Xbox's four controller
// ports. Any controller SDL knows (Xbox, PlayStation, Switch, generic, over
// USB or Bluetooth) is read through its standard layout and mapped onto the
// Xbox controller's: the face buttons, Black and White on the shoulder
// buttons, the triggers, both sticks and the d-pad.
//
// On Windows, when SDL lists no gamepad, Windows' own XInput is read
// directly instead (its four slots as the four ports), so an Xbox-compatible
// controller works whatever SDL makes of it.
//
// Controllers take the lowest free port as they connect, and keep it until
// they're removed. The keyboard also drives port 1 (index 0): merged with
// the controller there, and on its own when no controller is connected, so
// the game can be played without one.
//
// While the game's window lacks the keyboard focus the controllers read as
// idle and their motors rest: a pad used in another program would otherwise
// play the game too (SDL reports controllers in the background, which
// hot-plugging needs). A run with no window never loses the focus.
#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

#include "settings.hpp"

union SDL_Event;
struct SDL_Gamepad;

namespace qilin::platform {

// One port's state, in the Xbox's terms (XINPUT_GAMEPAD).
struct PadState {
    bool connected = false;
    uint16_t buttons = 0;        // XINPUT_GAMEPAD_DPAD_UP 0x1, DOWN 0x2, LEFT 0x4, RIGHT 0x8, START 0x10, BACK 0x20,
                                 // LEFT_THUMB 0x40, RIGHT_THUMB 0x80
    uint8_t analog[8] = {};      // A, B, X, Y, BLACK, WHITE, LEFT_TRIGGER, RIGHT_TRIGGER: 0 (released) to 255
    int16_t thumbs[4] = {};      // left x, left y, right x, right y; y is positive up
    bool operator==(const PadState&) const = default;
};

enum PadButton : uint16_t {
    kPadUp = 0x1, kPadDown = 0x2, kPadLeft = 0x4, kPadRight = 0x8, kPadStart = 0x10, kPadBack = 0x20,
    kPadLeftThumb = 0x40, kPadRightThumb = 0x80,
};
enum PadAnalog : uint8_t { kPadA, kPadB, kPadX, kPadY, kPadBlack, kPadWhite, kPadLeftTrigger, kPadRightTrigger };

// A controller's own inputs, indexed as PadMap names them: how far each is
// pressed, 0 (released) to 32768 (a button down, a trigger or a stick fully
// that way). map_pad makes the Xbox controller's state from them, each
// control reading the input `pad` gives it (a stick or trigger counts as a
// button from halfway, and is let go below three eighths, so one resting
// near halfway doesn't chatter: `held` is the buttons pressed before);
// `connected` is left false.
using PadInputs = std::array<int32_t, kControlCount>;
PadState map_pad(const PadInputs& in, const PadMap& pad, uint16_t held = 0);

class Input {
public:
    static constexpr uint32_t kPorts = 4;

    // Starts SDL's gamepad support. False (with a message printed) if it
    // can't; the ports then have the keyboard only.
    Input() = default;
    Input(const Input&) = delete;
    Input& operator=(const Input&) = delete;
    bool start();
    ~Input();

    void on_event(const SDL_Event& e);  // connections, removals and the window's focus; the window forwards relevant events

    PadState state(uint32_t port) const;  // as of the last events handled
    uint32_t connected_ports() const;     // bit n: port n has a controller (or the keyboard)
    // A stable identity for what's in the port until it leaves (a pad
    // unplugged, another taking its place: a new one), zero when empty.
    // Port 1 is always the keyboard, with whatever pad joins it there.
    uint64_t connection_id(uint32_t port) const;

    // Rumble, the two motors' speeds from 0 to 65535 (the Xbox's left motor
    // is the low-frequency one). Lasts until changed: kept while the motors
    // rest (rumble off, the window without the focus, the game paused under
    // the settings menu) and taken up again after.
    void rumble(uint32_t port, uint16_t left, uint16_t right);
    void set_rumble(bool on);
    // The settings' rumble strength (0-100 percent of what the game asks
    // for) and stick dead zone (stick_dead_zone, 0-50 percent).
    void set_rumble_strength(uint32_t percent);
    void set_stick_deadzone(uint32_t percent);
    bool focused() const { return focused_; }  // the window has the keyboard focus (always, with no window)
    // The motors stopped and what the game asked for forgotten (the end):
    // they start again when the game sets them.
    void stop_rumble();
    // The motors rest while paused (the settings menu up, the app in the
    // background) and take up what the game last asked for after; each
    // pause_rumble(true) is undone by a pause_rumble(false).
    void pause_rumble(bool paused);
    // Called every frame or so: SDL ends a rumble after about 65 s whatever
    // it's asked, so one the game set once and left (as XInput's motors run
    // until changed) is asked for again before then.
    void keep_rumbling();
    // Every port's buttons and triggers read as let go until they are (the
    // settings menu just closed by a press: Start, or A on Close, was the
    // game's too as it resumed, and paused it or chose in its menus). The
    // sticks are read as they are.
    void hold_until_released();
    // A controller read through Windows' XInput directly (no SDL gamepad
    // open, Windows only): its own inputs, for the settings menu, which
    // otherwise sees only SDL's controllers. False for a port without one.
    bool direct_pad(uint32_t port, PadInputs* out) const;
    // The keyboard's keys for each control (SDL's key names).
    void set_keys(const std::vector<std::string> (&names)[kControlCount]);
    // The controller's input each control reads (the settings' [controller]).
    void set_pad(const PadMap& pad) { pad_ = pad; }

private:
    struct Port {
        uint32_t id = 0;  // SDL_JoystickID, 0 for none
        ::SDL_Gamepad* pad = nullptr;
        uint16_t left = 0, right = 0;  // rumble asked for
        uint16_t sent_left = 0, sent_right = 0;  // the motors as last set (SDL)
        uint64_t sent_at = 0;                    // when, in SDL's milliseconds (0: resting)
    };
    std::array<Port, kPorts> ports_{};
    bool started_ = false;
    bool rumble_on_ = true;
    uint32_t rumble_paused_ = 0;  // pause_rumble(true)s not yet undone (the menu, and on iPadOS the app away, can overlap)
    mutable std::array<std::atomic<uint16_t>, kPorts> pad_held_{};  // the controller's digital buttons last read (map_pad's held)
    mutable std::array<std::atomic<bool>, kPorts> wait_release_{};  // hold_until_released, until each port's are
    void apply_rumble(uint32_t port, bool again = false);  // the motors to what's asked (now resting or not)
    bool focused_ = true;  // the window has the keyboard focus (true with no window)
    uint32_t rumble_strength_ = 100, stick_deadzone_ = 0;
    std::array<std::vector<int>, kControlCount> keys_;  // SDL scancodes
    PadMap pad_ = default_pad_map();
    std::vector<uint32_t> unused_;  // controllers past the fourth, already said so in the log
    void attach(uint32_t id);
    void detach(uint32_t id);
    bool any_sdl_pad() const;  // a gamepad is open through SDL (Windows' XInput is read directly only when none is)
};

// A key held as if on the keyboard (a test run's script presses the game's
// keys this way): `name` is SDL's name for it ("Return", "Space", "W",
// "Keypad 4"). False if SDL knows no such key.
bool hold_key(const std::string& name, bool down);

// A stick's dead zone, round: within `percent` (0-50) of its travel from
// the centre it reads as the centre; beyond, the rest of its travel is
// stretched over the whole range, so a stick pushed fully still reads fully.
void stick_dead_zone(int16_t* x, int16_t* y, uint32_t percent);

}  // namespace qilin::platform
