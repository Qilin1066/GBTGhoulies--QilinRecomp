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
#include <filesystem>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "settings.hpp"
#include "steady_hands.hpp"
#include "../ui/menu_shortcut.hpp"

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
    bool fight = false;          // not the console's: the right stick towards the nearest ghoul (host/fight_nearest.cpp)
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
using PadInputs = std::array<int32_t, kPadInputCount>;  // (kControlCount's, "none", stays 0)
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
    // Off for a run whose controllers are a script's (host/device_script.cpp): Windows' XInput is left alone too.
    static inline bool real_ones = true;

    void on_event(const SDL_Event& e);  // connections, removals and the window's focus; the window forwards relevant events

    // As of the last events handled. `glance`: not the game's own look at it
    // (host/xinput.cpp), so what waits to be seen by that still waits.
    PadState state(uint32_t port, bool glance = false) const;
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
    // The on-screen controls this program draws itself (ui/touch_controls.hpp,
    // iPhone and iPad): what they press now, beside controller 1's own.
    void touch(const PadInputs& pressed);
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
    // Every button and trigger held now reads as let go until it is (the
    // settings menu just closed by a press: Start, or A on Close, was the
    // game's too as it resumed, and paused it or chose in its menus). Each
    // on its own: one that never rests (a worn trigger) doesn't hold the
    // others back. The sticks are read as they are.
    void hold_until_released();
    // A controller read through Windows' XInput directly (no SDL gamepad
    // open, Windows only): its own inputs, for the settings menu, which
    // otherwise sees only SDL's controllers. False for a port without one.
    bool direct_pad(uint32_t port, PadInputs* out) const;
    static constexpr uint32_t direct_id(uint32_t port) { return 0xFFFFFFF0u + port; }  // one's id for chord(): apart from SDL's joystick ids (counted up from 1)
    // Back and Start as the settings menu's shortcut: the menu says what is
    // pressed, and what is on its way there is kept from the game.
    MenuShortcut& chord() {
        chord_used_.store(true, std::memory_order_relaxed);
        return chord_;
    }
    // What's in the port, by the controller's own name ("" with none, or
    // only the keyboard; one read through Windows' XInput has no name).
    std::string pad_name(uint32_t port) const;
    // The kind of controller in the port, by its maker's and its own number
    // ("054c:0ce6"), as Settings::own_pads names it; "" where not known.
    std::string pad_kind(uint32_t port) const;
    // The port whose controller the settings menu speaks of: controller 1's,
    // or the first with one. SDL's gamepad there, null with none.
    uint32_t first_port() const;
    ::SDL_Gamepad* first_pad() const { return ports_[first_port()].pad; }
    bool uses(uint32_t id) const;  // the SDL gamepad `id` has a port (a fifth has none)
    bool on_screen(uint32_t id) const { return touch_ && id == touch_id_; }  // `id` is Android's own controls on the screen
    bool has_on_screen() const { return touch_ != nullptr; }                 // those are there
    // The controllers' motors for a moment at the strength set, whatever
    // the game asks and even while they rest (the settings menu's Try it);
    // keep_rumbling ends it where the motors don't stop by themselves.
    void test_rumble();
    // A pulse of `ms` over what the game asks of controller 1's motors (each
    // the stronger of the two), at the strength set; keep_rumbling ends it.
    void pulse(uint16_t left, uint16_t right, uint32_t ms);
    // Mappings for controllers SDL doesn't know as gamepads, from a file in
    // the community's gamecontrollerdb.txt format; one already connected is
    // taken up at the next events. Returns how many are for this system, or
    // -1 with none read (a missing file is no error).
    int add_mappings(const std::filesystem::path& file);
#if defined(__linux__) && !defined(__ANDROID__)
    // Controllers the kernel has that this account may not open (no udev
    // rule gives it them): SDL passes them over without a word. Their names,
    // looked for again every few seconds.
    const std::vector<std::string>& refused_pads();
#endif
    // The keyboard's keys for each control (SDL's key names).
    void set_keys(const std::vector<std::string> (&names)[kControlCount]);
    // The controller's input each control reads (the settings' [controller]); configure gives the kinds' own.
    void set_pad(const PadMap& pad) { pad_ = pad; }
    // The rest of the settings' [controls]: the sticks' and triggers'
    // response, the mouse, the controls that stay on or repeat, and the walk
    // keys. The settings menu gives them, at its start and as they change.
    void configure(const Settings& s);
    // What the mouse's movement and buttons are for now (host/xinput.cpp says
    // so at each look of the game's): Play, the keys' settings and mouse_stick;
    // (which mouse_camera has too, where the camera isn't to be had);
    // Camera, the same but its movement is kept for take_mouse_turn; Menus, the
    // left button is A, the right one B, and the wheel or a stroke the D-pad.
    // What is held as Menus begins or ends waits until it's let go.
    enum class MouseUse : uint8_t { Play, Camera, Menus };
    void mouse_use(MouseUse use);
    // The controls the game waits for now, a bit each (1 << Control): all of
    // them outside of play (its menus, messages, the scary scenes), 0 while the
    // player walks about. A button that has a job of its own (stick_shift,
    // stick_keep, fight_button) is, if it goes down then, the control it is by
    // the layout; and with the left stick among them neither a push that is kept
    // nor a stick that stays changed over is in its way. Those that stay on or
    // repeat (Settings::hold) are pressed as they are there; in the game's menus
    // they may repeat.
    // Photo: the controls are photo mode's (photo_camera.hpp): both sticks as
    // they are, but stick_shift, which a hand alone looks round with.
    enum class Moment : uint8_t { Play, Menus, InTime, Photo };
    void asks_for(uint32_t controls, Moment moment = Moment::InTime) {
        asked_for_.store(controls, std::memory_order_relaxed), moment_.store(controls ? moment : Moment::Play, std::memory_order_relaxed);
    }
    // How far to turn the camera to the right, in degrees, for what the mouse
    // moved since the last call; what it moved while nobody asked is dropped.
    float take_mouse_turn();
    // For the settings menu's picture of the controller: port's own inputs,
    // and the state the game would read from them now (nothing held back or
    // kept on, and nothing changed by looking). False without a controller.
    bool look(uint32_t port, PadInputs* own, PadState* read) const;
    // How charged the controller in the port is, in percent, or -1: not
    // known, on a cable, or no controller.
    int battery(uint32_t port) const;
    // The controller in `port` plays as controller 1, and that one as `port`.
    void make_first(uint32_t port);
    // The game sees controller 1 alone, whichever is in the player's hands (Settings::any_controller).
    bool one_plays() const { return one_plays_; }
    // Ports 2 to 4 are empty to the game: that, or all of them play as controller 1.
    bool first_alone() const { return one_plays_ || shared_; }
    // The controller `id`, gone now, was one the game was played with (the
    // others can fall asleep where they lie).
    bool was_playing(uint32_t id) const { return id && id == lost_id_; }
    // Cooper's health, 0 to 1, or less than 0 with none: for the light of
    // controller 1 (light_bar), which keep_rumbling sets.
    void show_health(float part);
    // `button` of `pad` is only a finger resting on a stick or a grip (Steam's
    // controllers feel it): no press.
    static bool only_touched(::SDL_Gamepad* pad, int button);
    // A mouse's event that is a finger's on the screen, or a phone's or
    // tablet's pen (SDL gives both as a mouse's too): it works the menu and the
    // drawn controls, and isn't the mouse. A desktop's pen is.
    static bool on_the_screen(uint32_t mouse);
    // The largest distance from the centre at which any controller's sticks
    // rest now, in percent of their travel (0 with no controller).
    uint32_t sticks_rest_at() const;

private:
    struct Port {
        uint32_t id = 0;  // SDL_JoystickID, 0 for none
        ::SDL_Gamepad* pad = nullptr;
        uint16_t left = 0, right = 0;  // rumble asked for
        uint16_t sent_left = 0, sent_right = 0;  // the motors as last set (SDL)
        uint64_t sent_at = 0;                    // when, in SDL's milliseconds (0: resting)
        std::string kind;                        // pad_kind
        uint16_t sent_triggers[2] = {};          // the triggers' own motors as last set
        uint32_t lit = 0;                        // its light as last set, 0xRRGGBB above 0x1000000 (0: SDL's own colour)
        uint8_t stiff = 0;                       // its triggers' resistance as last set (0: none)
        bool arcade = false;                     // an arcade stick: a direction pad and no sticks
        // Its gyroscope: how fast it turns right and up now (radians a
        // second, smoothed), and what it reads lying still.
        float turn[2] = {}, still[2] = {};
        uint64_t turned_at = 0;  // the last reading's time, in nanoseconds (0: none yet)
        ReadingTimes readings;
    };
    std::array<Port, kPorts> ports_{};
    // Android's on-screen controls (TouchPad.java), a gamepad of SDL's too:
    // they join port 1 beside the player's own controller, as the keyboard
    // does, and never take a port of their own.
    uint32_t touch_id_ = 0;
    ::SDL_Gamepad* touch_ = nullptr;
    ::SDL_Gamepad* motors(uint32_t port) const;  // the gamepad that rumbles for the port, or null
    mutable std::mutex touched_mutex_;
    PadInputs touched_{};      // touch()'s, once it has been used
    bool touch_used_ = false;  // (then there for good, at rest too: a push kept, or a button that stays on, is for when no finger is down)
    bool started_ = false;
    bool rumble_on_ = true;
    uint32_t rumble_paused_ = 0;  // pause_rumble(true)s not yet undone (the menu, and on iPadOS the app away, can overlap)
    mutable std::array<std::atomic<bool>, kPorts> pad_there_{};  // pad_state found a controller at its last look
    mutable std::array<std::atomic<uint16_t>, kPorts> pad_held_{};  // the controller's digital buttons last read (map_pad's held)
    // hold_until_released: what still waits to be let go, the buttons' bits
    // and above them (16 up) the analog buttons' and triggers'.
    mutable std::array<std::atomic<uint32_t>, kPorts> wait_release_{};
    mutable std::atomic<bool> alt_enter_{false};  // the Enter down now was pressed with Alt (full screen's, not Start's)
    uint64_t test_until_ = 0;  // test_rumble on Windows' XInput, whose motors run until told to stop (0: none)
    void apply_rumble(uint32_t port, bool again = false);  // the motors to what's asked (now resting or not)
    bool focused_ = true;  // the window has the keyboard focus (true with no window)
    uint32_t rumble_strength_ = 100, stick_deadzone_ = 0;
    std::array<std::vector<int>, kControlCount> keys_;  // SDL scancodes
    PadMap pad_ = default_pad_map();
    std::vector<uint32_t> unused_;  // controllers past the fourth, already said so in the log
    std::vector<uint32_t> unknown_;  // joysticks SDL has no gamepad mapping for, already said so
    void say_unknown(uint32_t id);
#if defined(__linux__) && !defined(__ANDROID__)
    std::vector<std::string> refused_;
    uint64_t refused_at_ = 0;  // when they were looked for (0: not yet)
#endif
    void attach(uint32_t id);
    void detach(uint32_t id);
    // The controller's inputs as the devices have them (without the triggers'
    // settings), or false. `game`: Back and Start as the game may see them,
    // without those on their way to the settings menu (chord).
    bool own_inputs(uint32_t port, PadInputs& in, bool game = false) const;
    mutable MenuShortcut chord_;
    std::atomic<bool> chord_used_{false};
    bool waits_for_chord(uint32_t port, Control button) const;  // it is Back's or Start's alone, so it can reach the game a moment late
    void through_chord(uint32_t port, uint32_t id, PadInputs& in) const;
    PadState respond(uint32_t port, PadInputs in, uint16_t held, bool shifts = true) const;  // those as the settings and its layout make them; `shifts`: stick_shift does
    PadMap layout(uint32_t port) const;                    // its kind's own, or everyone's; in photo mode with the right stick's ways its own
    PadState pad_state(uint32_t port, bool glance) const;  // the port's controller alone (not connected: none)
    void add_turning(uint32_t port, bool wanted, PadState& s) const;
    void listen_to_gyro(::SDL_Gamepad* pad) const;         // its readings on or off, as the setting is
    void forget_buttons(uint32_t port) const;              // what was held or kept on there, as another controller takes it
    PadState mouse_and_keys(bool glance) const;
    void keep_and_repeat(uint32_t port, PadState& s, bool glance) const;
    void quick_press(uint32_t id, const SDL_Event& e);
    void drop_quick();
    struct Response {
        uint32_t right_zone = 0, outer = 0, curve = 100, trigger_zone = 0, trigger_full = 100;
        bool own_right_zone = false, direct = false;
    } response_;
    std::atomic<uint32_t> asked_for_{0};
    std::atomic<Moment> moment_{Moment::Play};
    bool photo() const { return moment_.load(std::memory_order_relaxed) == Moment::Photo; }
    // Of the three buttons with a job (stick_shift, stick_keep, fight_button; a bit each): held at the last look, and what they are by the layout instead.
    struct Jobs {
        uint8_t down = 0, itself = 0;
    };
    mutable std::array<Jobs, kPorts> jobs_{};  // (under hands_mutex_)
    bool is_itself(uint32_t port, Control button, uint8_t job, const PadInputs& in) const;
    bool shared_ = false;
    bool one_plays_ = false, original_ = true, dpad_walks_ = false, light_bar_ = false;
    uint32_t trigger_rumble_ = 0, trigger_resistance_ = 0;
    std::atomic<int> health_{-1};  // in sixteenths
    uint32_t lost_id_ = 0;
    uint64_t first_used_ = 0;      // when controller 1 was last pressed or pushed (SDL's milliseconds)
    uint64_t first_pressed_ = 0;   // ... and its last press,
    int first_button_ = -1;        // of this button
    void who_plays(const SDL_Event& e);
    void light_and_triggers(uint32_t port, bool end = false);
    // Windows' XInput: the slot read as port 1 (and slot 0 as that slot's port).
    std::atomic<uint32_t> first_slot_{0};
    uint32_t slot_of(uint32_t port) const {
        const uint32_t first = first_slot_.load(std::memory_order_relaxed);
        return port == 0 ? first : port == first ? 0 : port;
    }
#ifdef _WIN32
    std::array<uint16_t, kPorts> slot_buttons_{};  // by slot, at the last look
    void which_slot_plays(uint64_t now);
#endif
    Control stick_shift_ = kControlCount, gyro_button_ = kControlCount, stick_keep_ = kControlCount, fight_button_ = kControlCount;
    bool shift_stays_ = false;
    uint32_t shortest_press_ = 0, ignore_repeats_ = 0, steady_sticks_ = 0;
    mutable std::mutex hands_mutex_;
    mutable std::array<SteadyHands, kPorts> hands_{};
    // Presses let go before the game looked: the controllers' (by PadInputs'
    // numbers; under hands_mutex_), and the keyboard's and the mouse's (mouse_mutex_).
    mutable std::array<QuickPresses<kPadInputCount>, kPorts> quick_pads_{};
    mutable QuickPresses<512> quick_keys_;  // (SDL_SCANCODE_COUNT)
    mutable QuickPresses<32> quick_mouse_;
    uint16_t pulse_left_ = 0, pulse_right_ = 0;
    uint64_t pulse_until_ = 0;  // SDL's milliseconds (0: none)
    Settings::Gyro gyro_ = Settings::Gyro::Off;
    uint32_t gyro_speed_ = 100;
    std::map<std::string, PadMap> own_pads_;
    std::vector<int> walk_keys_, fight_keys_;
    uint32_t toggled_ = 0, repeated_ = 0;  // controls set so, by held_bits' bits
    mutable std::array<std::atomic<uint32_t>, kPorts> kept_on_{}, toggle_down_{};  // toggled: on now; their buttons held at the last look
    // The mouse: its buttons down (bit n: SDL's button n), and the push its
    // movement gives the right stick, which falls back by itself.
    std::atomic<uint32_t> mouse_buttons_{0};
    bool mouse_stick_ = false;
    uint32_t mouse_speed_ = 100;
    mutable std::mutex mouse_mutex_;  // (the gyroscopes' readings are under it too)
    mutable float mouse_x_ = 0, mouse_y_ = 0;  // -1 to 1, y up
    mutable uint64_t mouse_at_ = 0;            // SDL's milliseconds
    void settle_mouse(uint64_t now) const;     // (with the mutex held)
    // How long one is down (shortest_press asks for more, and no hand can hold them).
    uint32_t tap_length() const { return shortest_press_ ? shortest_press_ + 100 : 50; }
    bool tapped(Taps& t, uint64_t now, bool glance) const { return glance ? t.glance(now, tap_length(), shortest_press_) : t.look(now, tap_length(), shortest_press_); }
    // (These with the mutex held too.)
    mutable Taps wheel_[2], strokes_[4];       // up, down; and left, right
    float wheel_rest_ = 0, stroke_x_ = 0, stroke_y_ = 0;
    uint64_t stroke_at_ = 0;
    std::array<uint64_t, 6> clicked_{};        // when each button went down (SDL's milliseconds), for one let go at once
    mutable uint32_t mouse_wait_ = 0;          // buttons that wait to be let go
    std::atomic<MouseUse> mouse_use_{MouseUse::Play};
    bool mouse_invert_ = false;
    float turned_ = 0;                         // the camera's, in the mouse's counts
    uint64_t turn_taken_ = 0;
    uint32_t mouse_down(uint64_t now, bool glance) const;  // the buttons down, and the wheel's steps as kWheelUp and kWheelDown
    void drop_mouse();                         // what it did, all but the buttons still held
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
// The same with the far end's own dead zone (`outer`, 0-30 percent: what is
// left of the travel beyond it reads as fully pushed) and the response's
// curve (50-200: the push to that power, in hundredths). 0 and 100 are
// stick_dead_zone's.
void stick_response(int16_t* x, int16_t* y, uint32_t percent, uint32_t outer, uint32_t curve);
// A push of one stick axis as it must be sent for the game to read it whole:
// the game takes each axis from 9800 to 32700 for 0 to 1 (0xFA4F0), so less
// than 30% did nothing, and a slanting push bent towards the nearer axis.
int16_t past_game_zone(int16_t v);
// A trigger's 0-32767 with nothing up to `zone` percent and all from `full` percent of it.
int32_t trigger_response(int32_t value, uint32_t zone, uint32_t full);

}  // namespace qilin::platform
