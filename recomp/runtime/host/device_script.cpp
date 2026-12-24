// Controllers, a keyboard and a mouse worked by a script (qilin_run --devices),
// for runs without a window. --press gives the game its presses and goes past
// platform::Input, so what the settings make of a controller was never seen in
// the running game; here SDL has virtual controllers of this program's own, and
// the keys and the mouse come to Input as from a window. No other program sees
// any of it, and nothing real is read.
//
// The log says what the game was given, and how it stood, at each change.
#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <SDL3/SDL.h>

#include "clock.hpp"
#include "host.hpp"
#include "input.hpp"
#include "path.hpp"
#include "settings.hpp"
#include "strf.hpp"

namespace qilin::host {
namespace {

constexpr uint32_t kPads = platform::Input::kPorts, kAxes = SDL_GAMEPAD_AXIS_COUNT, kButtonCount = SDL_GAMEPAD_BUTTON_COUNT;

struct Push {
    uint32_t scene = 0;  // of the scenes visited, from 1 (0: each)
    uint64_t from = 0, until = 0;
    std::array<uint32_t, kPads> buttons{};  // bit n: SDL's gamepad button n
    std::array<std::array<int, kAxes>, kPads> axes{};
    std::array<bool, kPads> gone{};         // unplugged
    std::array<int, kPads> asked{};         // 1: the button a scary scene waits for (they are thrown anew each time), 2: another of the four
    std::vector<std::string> keys;          // SDL's names
    uint32_t mouse = 0;                     // bit n: SDL's mouse button n
    int wheel = 0;                          // steps up as it begins
    float move_x = 0, move_y = 0;           // counts each frame shown
    std::string settings;                   // a folder in the data folder with a ghoulies.ini to play with from here on
    bool begun = false;
};
struct Pad {
    SDL_JoystickID id = 0;
    SDL_Joystick* stick = nullptr;
    uint32_t buttons = 0;
    std::array<int, kAxes> axes{};
};
struct Script {
    std::vector<Push> list;
    bool milliseconds = false, scene = false, started = false;
    std::optional<clock::Clock::time_point> epoch;
    std::array<bool, kPads> wanted{};
    std::array<Pad, kPads> pads{};
    std::set<std::string> keys;
    uint32_t mouse = 0;
    uint64_t moved_at = UINT64_MAX;  // the frame of the mouse's last move
    uint32_t next = 0;               // the button a scary scene waits for, A, B, X, Y
    bool by_keys = true;             // the keyboard or the mouse was used last
    std::string said;                // the last line's reading,
    uint64_t said_at = 0;            // ... and its frame
};
Script g;

// The four of them are of four kinds, for a layout of a kind's own.
struct Kind {
    const char* name;
    uint16_t vendor, product;
};
constexpr std::array<Kind, kPads> kKinds{{{"Xbox controller (script)", 0x045E, 0x0B12}, {"DualSense (script)", 0x054C, 0x0CE6},
                                          {"Switch Pro Controller (script)", 0x057E, 0x2009}, {"Plain controller (script)", 0x1209, 0x7701}}};

struct Name {
    std::string_view name;
    int button, axis = -1, way = 1;
};
constexpr Name kNames[] = {
    {"a", SDL_GAMEPAD_BUTTON_SOUTH}, {"b", SDL_GAMEPAD_BUTTON_EAST}, {"x", SDL_GAMEPAD_BUTTON_WEST}, {"y", SDL_GAMEPAD_BUTTON_NORTH},
    {"lb", SDL_GAMEPAD_BUTTON_LEFT_SHOULDER}, {"rb", SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER}, {"white", SDL_GAMEPAD_BUTTON_LEFT_SHOULDER},
    {"black", SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER}, {"up", SDL_GAMEPAD_BUTTON_DPAD_UP}, {"down", SDL_GAMEPAD_BUTTON_DPAD_DOWN},
    {"left", SDL_GAMEPAD_BUTTON_DPAD_LEFT}, {"right", SDL_GAMEPAD_BUTTON_DPAD_RIGHT}, {"start", SDL_GAMEPAD_BUTTON_START},
    {"back", SDL_GAMEPAD_BUTTON_BACK}, {"ls", SDL_GAMEPAD_BUTTON_LEFT_STICK}, {"rs", SDL_GAMEPAD_BUTTON_RIGHT_STICK},
    {"lt", -1, SDL_GAMEPAD_AXIS_LEFT_TRIGGER}, {"rt", -1, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER},
    {"ll", -1, SDL_GAMEPAD_AXIS_LEFTX, -1}, {"lr", -1, SDL_GAMEPAD_AXIS_LEFTX, 1}, {"lu", -1, SDL_GAMEPAD_AXIS_LEFTY, -1}, {"ld", -1, SDL_GAMEPAD_AXIS_LEFTY, 1},
    {"rl", -1, SDL_GAMEPAD_AXIS_RIGHTX, -1}, {"rr", -1, SDL_GAMEPAD_AXIS_RIGHTX, 1}, {"ru", -1, SDL_GAMEPAD_AXIS_RIGHTY, -1}, {"rd", -1, SDL_GAMEPAD_AXIS_RIGHTY, 1}};

template <typename T>
bool number(std::string_view t, T& v) {
    const auto r = std::from_chars(t.data(), t.data() + t.size(), v);
    return r.ec == std::errc() && r.ptr == t.data() + t.size() && !t.empty();
}

// The part of `t` before `mark`, which goes with it; all of it without one.
std::string_view cut(std::string_view& t, char mark) {
    const size_t at = t.find(mark);
    const std::string_view part = t.substr(0, at);
    t = at == std::string_view::npos ? std::string_view() : t.substr(at + 1);
    return part;
}

bool read_what(std::string_view what, Push& p) {
    const std::string_view whole = what;
    uint32_t pad = 0;
    if (what.size() > 2 && what[0] >= '1' && what[0] <= '4' && what[1] == '.') pad = uint32_t(what[0] - '1'), what.remove_prefix(2);
    const std::string_view name = cut(what, '.');
    if (name == "key") {
        const std::string key(what);
        if (SDL_GetScancodeFromName(key.c_str()) == SDL_SCANCODE_UNKNOWN) return false;
        p.keys.push_back(key);
        return true;
    }
    if (name == "mouse") {
        const int button = what == "left" ? SDL_BUTTON_LEFT : what == "middle" ? SDL_BUTTON_MIDDLE : what == "right" ? SDL_BUTTON_RIGHT : 0;
        p.mouse |= button ? 1u << button : 0u;
        return button != 0;
    }
    if (name == "wheel") {
        p.wheel += int(what == "up") - int(what == "down");
        return what == "up" || what == "down";
    }
    if (name == "move") {
        int x = 0, y = 0;
        if (!number(cut(what, '.'), x) || !number(what, y)) return false;
        p.move_x += float(x), p.move_y += float(y);
        return true;
    }
    if (name == "settings") {
        p.settings = what;
        return !what.empty();
    }
    g.wanted[pad] = true;
    if (whole.ends_with("gone") && name == "gone") return p.gone[pad] = true;
    if (whole.ends_with("asked") || whole.ends_with("other")) {
        p.asked[pad] = name == "asked" ? 1 : name == "other" ? 2 : 0;
        return p.asked[pad] != 0;
    }
    const auto it = std::ranges::find(kNames, name, &Name::name);
    if (it == std::end(kNames)) return false;
    int percent = 100;
    if (!what.empty() && (it->axis < 0 || !number(what, percent) || percent < 1 || percent > 100)) return false;
    if (it->axis < 0) p.buttons[pad] |= 1u << it->button;
    else p.axes[pad][size_t(it->axis)] += it->way * percent * 32767 / 100;
    return true;
}

// A virtual trigger rests at the end of its axis, a stick in the middle of its.
int at_device(size_t axis, int v) {
    v = std::clamp(v, -32767, 32767);
    return axis == SDL_GAMEPAD_AXIS_LEFT_TRIGGER || axis == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER ? std::clamp(v * 2 - 32768, -32768, 32767) : v;
}

void plug(uint32_t n) {
    Pad& pad = g.pads[n];
    SDL_VirtualJoystickDesc desc;
    SDL_INIT_INTERFACE(&desc);
    desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
    desc.naxes = Uint16(kAxes), desc.nbuttons = Uint16(kButtonCount);
    desc.name = kKinds[n].name, desc.vendor_id = kKinds[n].vendor, desc.product_id = kKinds[n].product;
    pad = {};
    pad.id = SDL_AttachVirtualJoystick(&desc);
    pad.stick = pad.id ? SDL_OpenJoystick(pad.id) : nullptr;
    if (!pad.stick) return void(std::printf("qilin_run: devices: no virtual controller (SDL: %s)\n", SDL_GetError()));
    for (size_t a = 0; a < kAxes; ++a) SDL_SetJoystickVirtualAxis(pad.stick, int(a), Sint16(at_device(a, 0)));
}
void unplug(uint32_t n) {
    Pad& pad = g.pads[n];
    if (pad.stick) SDL_CloseJoystick(pad.stick);
    if (pad.id) SDL_DetachVirtualJoystick(pad.id);
    pad = {};
}

// As the settings menu does when it takes up a profile, but the picture's stay.
void play_with(platform::Input& input, const std::string& name) {
    platform::Settings* const now = d3d_config().settings;
    if (!now) return;
    *now = platform::load_settings(native_path(d3d_config().settings_folder) / native_path(name));
    input.set_keys(now->keys), input.set_pad(now->pad);
    input.set_stick_deadzone(now->stick_deadzone);
    input.configure(*now);
    std::printf("qilin_run: devices: the settings of %s%s\n", name.c_str(), now->unread ? " can't be read" : "");
}

uint64_t script_time() {
    if (g.scene) return scene_tour_frame_number();
    if (!g.milliseconds) return frames_shown();
    const auto now = clock::now();
    if (!g.epoch) g.epoch = now;
    return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(now - *g.epoch).count());
}

float ldf(const rt::Mem& m, uint32_t a) { return std::bit_cast<float>(rt::ld32(m, a, 0)); }

}  // namespace

bool set_device_script(std::string_view script, std::string* why) {
    g = {};
    const auto fail = [&](std::string said) {
        g = {};
        *why = std::move(said);
        return false;
    };
    if ((g.milliseconds = script.starts_with("ms:"))) script.remove_prefix(3);
    if ((g.scene = script.starts_with("scene:"))) script.remove_prefix(6);
    if (script.empty() || script.ends_with(',')) return fail("the script ends with an empty item");
    while (!script.empty()) {
        std::string_view item = cut(script, ',');
        const std::string whole(item);
        const auto wrong = [&] { return fail("\"" + whole + "\" isn't FRAME:WHAT[/FRAMES]"); };
        Push p;
        std::string_view when = cut(item, ':');
        if (when.contains('@') && (!g.scene || !number(cut(when, '@'), p.scene) || !p.scene)) return wrong();
        std::string_view what = cut(item, '/');
        uint64_t hold = g.milliseconds ? 100 : 6;
        if (!number(when, p.from) || what.empty() || what.ends_with('+') || (whole.contains('/') && (!number(item, hold) || !hold))) return wrong();
        while (!what.empty())
            if (const std::string_view one = cut(what, '+'); !read_what(one, p)) return fail("nothing is called \"" + std::string(one) + "\"");
        p.until = p.from + hold;
        g.list.push_back(std::move(p));
    }
    why->clear();
    return true;
}

bool device_script_on() { return !g.list.empty(); }

void device_script_only() {
    for (const char* const hint : {SDL_HINT_JOYSTICK_HIDAPI, SDL_HINT_XINPUT_ENABLED, SDL_HINT_JOYSTICK_RAWINPUT, SDL_HINT_JOYSTICK_DIRECTINPUT,
                                   SDL_HINT_JOYSTICK_WGI, SDL_HINT_JOYSTICK_GAMEINPUT})
        SDL_SetHint(hint, "0");
    platform::Input::real_ones = false;
}

void device_script_frame(platform::Input& input) {
    if (g.list.empty()) return;
    const uint64_t now = script_time(), shown = frames_shown();
    std::array<uint32_t, kPads> buttons{};
    std::array<std::array<int, kAxes>, kPads> axes{};
    std::array<bool, kPads> gone{};
    std::set<std::string> keys;
    uint32_t mouse = 0;
    float x = 0, y = 0;
    SDL_Event e{};
    for (Push& p : g.list) {
        const bool on = now >= p.from && now < p.until && (!p.scene || p.scene == scene_tour_number());
        const bool begins = on && !std::exchange(p.begun, on);
        if (!on) continue;
        for (uint32_t n = 0; begins && n < kPads; ++n)
            if (p.asked[n]) p.buttons[n] = 1u << ((g.next + uint32_t(p.asked[n] - 1)) % 4);  // (SDL's first four are A, B, X, Y too)
        for (uint32_t n = 0; n < kPads; ++n) {
            buttons[n] |= p.buttons[n], gone[n] = gone[n] || p.gone[n];
            for (size_t a = 0; a < kAxes; ++a) axes[n][a] += p.axes[n][a];
        }
        keys.insert(p.keys.begin(), p.keys.end());
        mouse |= p.mouse, x += p.move_x, y += p.move_y;
        if (!begins) continue;
        if (!p.settings.empty()) play_with(input, p.settings);
        if (p.wheel) {
            e = {}, e.type = SDL_EVENT_MOUSE_WHEEL, e.wheel.y = float(p.wheel);
            input.on_event(e);
        }
    }
    for (uint32_t n = 0; n < kPads; ++n) {
        Pad& pad = g.pads[n];
        const bool there = g.wanted[n] && !gone[n];
        if (there != (pad.id != 0)) there ? plug(n) : unplug(n);
        if (!pad.stick) continue;
        if (const uint32_t changed = std::exchange(pad.buttons, buttons[n]) ^ buttons[n])
            for (uint32_t b = 0; b < kButtonCount; ++b)
                if (changed >> b & 1) SDL_SetJoystickVirtualButton(pad.stick, int(b), (buttons[n] >> b & 1) != 0);
        for (size_t a = 0; a < kAxes; ++a)
            if (std::exchange(pad.axes[a], axes[n][a]) != axes[n][a]) SDL_SetJoystickVirtualAxis(pad.stick, int(a), Sint16(at_device(a, axes[n][a])));
    }
    if (keys != g.keys) {
        for (const std::string& key : g.keys)
            if (!keys.contains(key)) platform::hold_key(key, false);
        for (const std::string& key : keys) platform::hold_key(key, true);
        if (!keys.empty()) g.by_keys = true;
        g.keys = std::move(keys);
    }
    if (const uint32_t changed = std::exchange(g.mouse, mouse) ^ mouse)
        for (uint8_t b = 1; b < 8; ++b) {
            if (!(changed >> b & 1)) continue;
            e = {}, e.type = mouse >> b & 1 ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP, e.button.button = b;
            input.on_event(e);
            if (mouse) g.by_keys = true;
        }
    if ((x != 0 || y != 0) && std::exchange(g.moved_at, shown) != shown) {
        e = {}, e.type = SDL_EVENT_MOUSE_MOTION, e.motion.xrel = x, e.motion.yrel = y;
        input.on_event(e);
    }
    while (SDL_PollEvent(&e)) {
        input.on_event(e);
        if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || (e.type == SDL_EVENT_GAMEPAD_AXIS_MOTION && std::abs(int(e.gaxis.value)) > 16000)) g.by_keys = false;
    }
}

bool device_script_by_keys() { return g.by_keys; }

void device_script_given(const rt::Mem& m, uint32_t port, const platform::PadState& s) {
    if (g.list.empty() || japan_layout() || (g.scene && scene_tour_frame_number() == UINT64_MAX)) return;
    static constexpr const char* kDigital[] = {"up", "down", "left", "right", "start", "back", "ls", "rs"};
    static constexpr const char* kPressed[] = {"A", "B", "X", "Y", "black", "white", "lt", "rt"};
    std::string given;
    for (uint32_t k = 0; k < 8; ++k)
        if (s.buttons >> k & 1) given += strf(" %s", kDigital[k]);
    for (uint32_t k = 0; k < 8; ++k)
        if (s.analog[k] > 30) given += s.analog[k] == 255 ? strf(" %s", kPressed[k]) : strf(" %s %u%%", kPressed[k], s.analog[k] * 100u / 255);
    if (s.fight) given += " fight";
    for (uint32_t k = 0; k < 4; k += 2)
        if (s.thumbs[k] || s.thumbs[k + 1]) given += strf(" %s stick %d %d", k ? "right" : "left", s.thumbs[k] * 100 / 32767, s.thumbs[k + 1] * 100 / 32767);
    if (rt::ld32(m, 0x510CE8, 0)) given += " | pause menu";
    if (const uint32_t message = rt::ld32(m, 0x4EE1EC, 0)) given += strf(" | message %u", message);
    if (rt::ld32(m, 0x4DE9AC, 0)) given += " | error dialog";
    if (rt::ld32(m, 0x4E1C34, 0) != ~0u) given += " | cutscene";
    given += walks_about(m, true) ? " | in play" : " | not in play";
    if (photo_mode_on()) given += " | photo mode";
    const uint64_t shown = frames_shown();
    if (port || (given == g.said && shown < g.said_at + 30)) return;
    g.said = given, g.said_at = shown;
    // Cooper's place and the way he and the camera look (degrees, the same way round), as comfort.cpp and fight_nearest.cpp have them.
    std::string where;
    const uint32_t node = rt::ld32(m, 0x511B40, 0), camera = rt::ld32(m, 0x5077A8, 0);
    if (rt::ld32(m, 0x5493E0, 0) && node && camera) {
        const uint32_t who = node - 0x93C, body = rt::ld32(m, who + 0x95C, 0);
        where = strf(" | at %.1f %.1f, faces %.0f, camera %.0f, health %u", double(ldf(m, who + 8)), double(ldf(m, who + 0x10)), double(ldf(m, who + 0x18) * 57.29578f),
                     double(std::atan2(ldf(m, camera + 0x68 + 8), -ldf(m, camera + 0x68)) * 57.29578f), body ? rt::ld16(m, body + 0x94, 0) : 0u);
    }
    std::printf("qilin_run: devices: %llu:%s%s\n", (unsigned long long)script_time(), given.c_str(), where.c_str());
}

void device_script_buttons(const rt::Mem& m, uint32_t scene) {
    if (g.list.empty()) return;
    // (comfort.cpp's and goals.cpp's places; the row of buttons is at +0x214.)
    static std::string last;
    const uint32_t done = rt::ld32(m, scene + 0x20C, 0);
    static constexpr const char* kFace[] = {"A", "B", "X", "Y"};
    const uint32_t next = done < 20 ? rt::ld32(m, scene + 0x214 + 4 * done, 0) : 4;
    std::string line = strf("state %u, %u of %u done, next %s, beats left %d%s", rt::ld32(m, scene + 0x34, 0), done, rt::ld32(m, scene + 0x210, 0), next < 4 ? kFace[next] : "-",
                            int32_t(rt::ld32(m, scene + 0x208, 0)), ldf(m, scene + 0xB0) > 0 ? ", locked" : "");
    g.next = next < 4 ? next : 0;
    if (line == last) return;
    std::printf("qilin_run: devices: %llu: scary scene: %s\n", (unsigned long long)script_time(), line.c_str());
    last = std::move(line);
}

}  // namespace qilin::host
