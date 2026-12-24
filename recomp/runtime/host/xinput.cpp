// XInput (the XPP library: the Xbox's controller ports), replaced natively
// over platform::Input (SDL3's gamepads, and the keyboard on port 1).
//
// The game asks about gamepads (XDEVICE_TYPE_GAMEPAD, the descriptor at
// 0x1FCDC8). Its input code
// (0x155540 at start-up, 0x1555B0 each frame) calls XGetDevices once, then
// each frame XGetDeviceChanges, opens and closes ports as they change, reads
// every open port with XInputGetState, and sends rumble with XInputSetState
// when its vibration option is on.
//
// Handles are per open, and each port's connection has a generation (as
// SimpsonsRoadRage--QilinRecomp's runtime has it): a pad unplugged, or
// another taking its port between two looks, is a removal (and an
// insertion), the old handle stays closeable and reads as not connected,
// and a game may open the new pad before closing the old handle.
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <iterator>
#include <string>
#include <unordered_map>
#include <utility>

#include "clock.hpp"
#include "host.hpp"
#include "input.hpp"
#include "sched.hpp"
#include "settings.hpp"
#include "strf.hpp"
#include "who_plays.hpp"

namespace qilin::host {
namespace {

uint32_t g_gamepad = 0;         // XDEVICE_TYPE_GAMEPAD: the library's descriptor (g_DeviceType_Gamepad, 0x1FCDC8)
uint32_t g_set_last_error = 0;  // XAPI's SetLastError, lifted (0x14B00C)
constexpr uint32_t kHandleBase = 0x58490000;  // the first handle; the game only passes them back
constexpr uint32_t kErrorSuccess = 0, kErrorSharingViolation = 32, kErrorIoPending = 997, kErrorDeviceNotConnected = 1167;
constexpr uint32_t kErrorInvalidHandle = 6, kErrorInvalidParameter = 87;

platform::Input* g_input = nullptr;

struct OpenController {
    uint32_t port;
    uint64_t connection;  // the port's connection generation it was opened on
    uint32_t packet = 0;  // XINPUT_STATE.dwPacketNumber: steps when the state changes
    platform::PadState last;
};
// What each port holds: the device (platform::Input's connection_id, or the
// input script's), a generation that steps whenever that changes, and the
// generation the game was last told about (XGetDevices, XGetDeviceChanges).
struct Connection {
    uint64_t source = 0;
    uint64_t generation = 0;
    uint64_t reported = 0;
};
std::array<Connection, platform::Input::kPorts> g_connections;
std::unordered_map<uint32_t, OpenController> g_open;
std::array<uint32_t, platform::Input::kPorts> g_last_handle{};  // each port's newest handle
uint32_t g_next_handle = kHandleBase;

rt::Mem mem(const rt::Context& c) { return rt::Mem{c.mem, c.mem_size}; }
void st(const rt::Context& c, uint32_t a, uint32_t v) { rt::st32(mem(c), a, v, 0); }

// What the game last found pressed on each port, for held_anywhere's glance at a
// frame's end: a press of a slow frame that only the game's look saw, gone since.
struct Found {
    platform::PadState state;
    clock::Clock::time_point at{};
};
std::array<Found, platform::Input::kPorts> g_found;

platform::PadState glance_at(uint32_t port) {
    platform::PadState s = with_script(port, g_input ? g_input->state(port, true) : platform::PadState{});
    const Found found = std::exchange(g_found[port], {});
    if (!s.connected || !found.state.connected || clock::now() - found.at < std::chrono::milliseconds(platform::kSlowLook)) return s;
    s.buttons |= found.state.buttons;
    for (size_t k = 0; k < std::size(s.analog); ++k) s.analog[k] = std::max(s.analog[k], found.state.analog[k]);
    return s;
}

// The port's connection generation now (0: empty), stepped when what's in
// it changed. A scripted port (--press) is a device of its own.
uint64_t connection_id(uint32_t port) {
    uint64_t source = scripted_connection_id(port);
    if (!source && g_input) source = g_input->connection_id(port);
    Connection& slot = g_connections[port];
    if (source != slot.source) {
        slot.source = source;
        ++slot.generation;
    }
    return source ? slot.generation : 0;
}

OpenController* controller_handle(uint32_t handle) {
    const auto it = g_open.find(handle);
    return it == g_open.end() ? nullptr : &it->second;
}

// VOID XInitDevices(DWORD dwPreallocTypeCount, PXDEVICE_PREALLOC_TYPE PreallocTypes):
// starts the USB stack and reserves handles for the device types listed.
void x_init_devices(rt::Context& c) {
    // Preallocation needs no USB resources when a device type is absent.
    ret(c, c.eax, 8);
}

// DWORD XGetDevices(PXPP_DEVICE_TYPE DeviceType): a bitmap of the ports with
// a device of that type. What it reports is where XGetDeviceChanges counts from.
void x_get_devices(rt::Context& c) {
    if (arg(c, 0) != g_gamepad) return ret(c, 0, 4);
    uint32_t present = 0;
    for (uint32_t port = 0; port < g_connections.size(); ++port) {
        const uint64_t now = connection_id(port);
        uint64_t& reported = g_connections[port].reported;
        // A pad replaced since the last look shows as removed first: a game
        // that only looks at this closes the old handle, and opens the new
        // pad at a later look.
        reported = reported && now != reported ? 0 : now;
        if (reported) present |= 1u << port;
    }
    ret(c, present, 4);
}

// BOOL XGetDeviceChanges(PXPP_DEVICE_TYPE DeviceType, PDWORD pdwInsertions,
//     PDWORD pdwRemovals): what was plugged in or removed since the last call.
void x_get_device_changes(rt::Context& c) {
    const uint32_t added = arg(c, 1), removed = arg(c, 2);
    if (!added || !removed) return ret(c, 0, 12);
    if (arg(c, 0) != g_gamepad) {
        st(c, added, 0);
        st(c, removed, 0);
        return ret(c, 0, 12);
    }
    uint32_t insertions = 0, removals = 0;
    for (uint32_t port = 0; port < g_connections.size(); ++port) {
        const uint64_t now = connection_id(port);
        uint64_t& reported = g_connections[port].reported;
        if (now == reported) continue;
        // Both bits when another pad took the port before the game looked again.
        if (now) insertions |= 1u << port;
        if (reported) removals |= 1u << port;
        reported = now;
    }
    st(c, added, insertions);
    st(c, removed, removals);
    ret(c, (insertions | removals) ? 1 : 0, 12);
}

// HANDLE XInputOpen(PXPP_DEVICE_TYPE DeviceType, DWORD dwPort, DWORD dwSlot,
//     PXINPUT_POLLING_PARAMETERS pPollingParameters): a handle to the
// controller in a port (dwSlot is for devices plugged into a controller,
// XDEVICE_NO_SLOT here), or NULL with ERROR_DEVICE_NOT_CONNECTED (or
// ERROR_SHARING_VIOLATION for a pad that's open already).
void x_input_open(rt::Context& c) {
    const uint32_t port = arg(c, 1), slot = arg(c, 2), polling = arg(c, 3);
    const auto fail = [&](uint32_t error) {
        call_guest(c, g_set_last_error, {error});
        ret(c, 0, 16);
    };
    if (arg(c, 0) != g_gamepad || slot != 0 || port >= g_connections.size()) {
        fail(kErrorDeviceNotConnected);
        return;
    }
    const uint64_t connection = connection_id(port);
    if (!connection) {
        fail(kErrorDeviceNotConnected);
        return;
    }
    const OpenController* previous = controller_handle(g_last_handle[port]);
    if (previous && previous->connection == connection) {
        fail(kErrorSharingViolation);
        return;
    }
    // XINPUT_POLLING_PARAMETERS { fAutoPoll:1, fInterruptOut:1, ...,
    // bInputInterval, bOutputInterval }: with fAutoPoll, the state read is the
    // host's live sample whatever the intervals. Without it the title reads
    // the controller through XInputPoll, which the runtime doesn't provide:
    // the console accepts that open, so refusing it would leave the port
    // silently dead; it stops the runtime, named, instead.
    if (polling && !(rt::ld8(mem(c), polling, 0) & 1u)) {
        static std::string why;
        why = strf("XInputOpen: polling parameters without fAutoPoll (port %u; XInputPoll) aren't modelled yet", port);
        rt::trap(0, why.c_str());
    }
    const uint32_t handle = g_next_handle++;
    g_open.emplace(handle, OpenController{port, connection, 0, {}});
    g_last_handle[port] = handle;
    ret(c, handle, 16);
}

// VOID XInputClose(HANDLE hDevice). Rumble stops with it, as the device's
// state is cleared on the console (if the pad is still the one opened).
void x_input_close(rt::Context& c) {
    const uint32_t handle = arg(c, 0);
    if (const OpenController* pad = controller_handle(handle)) {
        if (g_input && pad->connection == connection_id(pad->port)) g_input->rumble(pad->port, 0, 0);
        if (g_last_handle[pad->port] == handle) g_last_handle[pad->port] = 0;
        g_open.erase(handle);
    }
    ret(c, c.eax, 4);
}

// What the mouse is for while the game stands as it does ([controls]
// mouse_camera, mouse_menus). In photo mode it looks round as the right stick does.
platform::Input::MouseUse mouse_for(const rt::Mem& m) {
    using Use = platform::Input::MouseUse;
    const platform::Settings* const set = d3d_config().settings;
    if (!set || japan_layout() || photo_mode_on()) return Use::Play;
    if (mouse_works_menus(*set) && game_menu_up(m)) return Use::Menus;
    return mouse_turns_camera(*set) ? Use::Camera : Use::Play;
}

// The controls the game waits for (Input::asks_for). With X as the button that
// fights, a scary scene that asked for X couldn't be done; with A, no message
// be closed. In play A is asked for too: it stops the health roulette (1: it spins).
// Photo mode waits for all but the left stick, which may be the right one's for one hand.
void ask_for_controls(const rt::Mem& m, platform::Input& input) {
    using Moment = platform::Input::Moment;
    constexpr uint32_t kRoulette = 0x433BE8;  // (comfort.cpp)
    constexpr uint32_t kAll = (1u << platform::kControlCount) - 1;
    constexpr uint32_t kLeftStick = 0xFu << platform::kCtlLeftStickUp;  // (up, down, left, right)
    if (japan_layout()) return input.asks_for(0);
    if (photo_mode_on()) return input.asks_for(kAll & ~kLeftStick, Moment::Photo);
    if (!walks_about(m, true)) return input.asks_for(kAll, game_menu_up(m) ? Moment::Menus : Moment::InTime);
    input.asks_for(rt::ld32(m, kRoulette, 0) == 1 ? 1u << platform::kCtlA : 0, Moment::Play);
}

// Cooper's health, 0 to 1, for the controller's light (light_bar), or -1
// outside a level: the player's node, his body and its two counts as fight_nearest.cpp has them.
float health(const rt::Mem& m) {
    const platform::Settings* const set = d3d_config().settings;
    if (!set || !set->light_bar || japan_layout() || !rt::ld32(m, 0x5493E0, 0)) return -1;
    const uint32_t node = rt::ld32(m, 0x511B40, 0), body = node ? rt::ld32(m, node - 0x93C + 0x95C, 0) : 0;
    const uint32_t most = body ? rt::ld16(m, body + 0x96, 0) : 0;
    return most ? float(rt::ld16(m, body + 0x94, 0)) / float(most) : -1;
}

// The game follows the port that pressed in its menus, to the end of the
// session. With a setting changed since that leaves port 1 alone, it went on
// listening to one with nothing there: neither controller nor keyboard played.
void listen_to_first(const rt::Mem& m) {
    constexpr uint32_t kChosenPort = 0x50E0F8;  // the first player's, as its bit (written by 0x109780)
    if (!g_input || !g_input->first_alone() || japan_layout()) return;
    const uint32_t chosen = rt::ld32(m, kChosenPort, 0);
    if (chosen <= 1) return;
    uint32_t there = 0;
    for (uint32_t port = 0; port < platform::Input::kPorts; ++port)
        if (connection_id(port)) there |= 1u << port;
    if (const uint32_t now = platform::listens_to(chosen, true, there); now != chosen) rt::st32(m, kChosenPort, now, 0);
}

// DWORD XInputGetState(HANDLE hDevice, PXINPUT_STATE pState): the
// controller's state as XINPUT_STATE { dwPacketNumber; XINPUT_GAMEPAD
// { wButtons; bAnalogButtons[8]; sThumbLX, sThumbLY, sThumbRX, sThumbRY } },
// or ERROR_DEVICE_NOT_CONNECTED once it's been removed.
void x_input_get_state(rt::Context& c) {
    OpenController* pad = controller_handle(arg(c, 0));
    if (!pad) return ret(c, kErrorInvalidHandle, 8);
    const uint32_t out = arg(c, 1);
    if (!out) return ret(c, kErrorInvalidParameter, 8);
    if (pad->connection != connection_id(pad->port)) return ret(c, kErrorDeviceNotConnected, 8);
    if (g_input && !pad->port) g_input->mouse_use(mouse_for(mem(c))), ask_for_controls(mem(c), *g_input), g_input->show_health(health(mem(c))), listen_to_first(mem(c));
    platform::PadState s = with_script(pad->port, g_input ? g_input->state(pad->port) : platform::PadState{});
    if (!s.connected) return ret(c, kErrorDeviceNotConnected, 8);
    g_found[pad->port] = {s, clock::now()};
    // Photo mode's presses are its own: a moment let pass there must not have Cooper act on them.
    if (photo_mode_on()) s = {}, s.connected = true;
    fight_nearest(mem(c), s, pad->port);
    hold_for_fast(mem(c), pad->port, s);
    hold_back_start(mem(c), pad->port, s);
    if (s != pad->last) {
        ++pad->packet;
        pad->last = s;
    }
    const rt::Mem m = mem(c);
    rt::st32(m, out, pad->packet, 0);
    rt::st16(m, out + 4, s.buttons, 0);
    for (uint32_t i = 0; i < 8; ++i) rt::st8(m, out + 6 + i, s.analog[i], 0);
    for (uint32_t i = 0; i < 4; ++i) rt::st16(m, out + 14 + 2 * i, uint16_t(s.thumbs[i]), 0);
    device_script_given(m, pad->port, s);
    ret(c, kErrorSuccess, 8);
}

// DWORD XInputSetState(HANDLE hDevice, PXINPUT_FEEDBACK pFeedback): rumble,
// sent to the controller asynchronously. XINPUT_FEEDBACK is a header {
// dwStatus, hEvent, Reserved[58] } and XINPUT_RUMBLE { wLeftMotorSpeed,
// wRightMotorSpeed } at +0x42. The original returns ERROR_IO_PENDING and
// later sets dwStatus and signals hEvent; here the rumble is sent at once,
// so the request is complete as it returns. A handle whose pad has gone:
// ERROR_DEVICE_NOT_CONNECTED, in dwStatus too.
void x_input_set_state(rt::Context& c) {
    const uint32_t fb = arg(c, 1);
    if (!fb) return ret(c, kErrorInvalidParameter, 8);
    const OpenController* pad = controller_handle(arg(c, 0));
    if (!pad) {
        st(c, fb, kErrorInvalidHandle);
        return ret(c, kErrorInvalidHandle, 8);
    }
    if (pad->connection != connection_id(pad->port)) {
        st(c, fb, kErrorDeviceNotConnected);
        return ret(c, kErrorDeviceNotConnected, 8);
    }
    const uint32_t event = rt::ld32(mem(c), fb + 4, 0);
    if (g_input) g_input->rumble(pad->port, rt::ld16(mem(c), fb + 0x42, 0), rt::ld16(mem(c), fb + 0x44, 0));
    st(c, fb, kErrorSuccess);
    if (event) sched::signal_event_handle(event);
    ret(c, kErrorIoPending, 8);
}

// What hold_back_start knows of each port.
struct StartPress {
    bool held = false;       // the player holds Start, at the last look
    bool cutscene = false;   // a cutscene ran then,
    bool swallowed = false;  // ... this press is kept from the game until it's let go
    clock::Clock::time_point pressed{}, until{};
};
std::array<StartPress, platform::Input::kPorts> g_start_press;

}  // namespace

// The game skips a cutscene as Start goes down (0x127B10) and opens the pause
// menu as it goes down in play (0x11E9F0): who pressed twice to be sure of the
// skip got the menu over the scene's first moment. For half a second after a
// cutscene that ended within a second of a press, Start isn't given to the game.
void hold_back_start(const rt::Mem& m, uint32_t port, platform::PadState& s) {
    constexpr uint32_t kLevelOn = 0x5493E0, kCutscene = 0x4E1C34;  // as in comfort.cpp
    if (port >= g_start_press.size() || japan_layout()) return;
    StartPress& p = g_start_press[port];
    if (const platform::Settings* set = d3d_config().settings; !set || set->frame_rate == platform::Settings::FrameRate::Original) {
        p = {};
        return;
    }
    const auto now = clock::now();
    const bool cutscene = rt::ld32(m, kLevelOn, 0) && rt::ld32(m, kCutscene, 0) != ~0u;
    if (p.cutscene && !cutscene && now - p.pressed < std::chrono::seconds(1)) p.until = now + std::chrono::milliseconds(500);
    p.cutscene = cutscene;
    const bool held = s.buttons & platform::kPadStart, down = held && !p.held;
    p.held = held;
    if (cutscene && down) p.pressed = now;
    if (!held || cutscene) p.swallowed = false;
    else if (down && now < p.until) p.swallowed = true;
    if (p.swallowed) s.buttons = uint16_t(s.buttons & ~platform::kPadStart);
}

float take_mouse_turn() { return scripted_turn() + (g_input ? g_input->take_mouse_turn() : 0.0f); }

platform::PadState held_anywhere() {
    platform::PadState all;
    for (uint32_t port = 0; port < platform::Input::kPorts; ++port) {
        const platform::PadState s = glance_at(port);
        if (!s.connected) continue;
        all.connected = true, all.buttons |= s.buttons;
        for (size_t k = 0; k < std::size(all.analog); ++k) all.analog[k] = std::max(all.analog[k], s.analog[k]);
        for (size_t k = 0; k < std::size(all.thumbs); ++k)
            if (std::abs(int(s.thumbs[k])) > std::abs(int(all.thumbs[k]))) all.thumbs[k] = s.thumbs[k];
    }
    return all;
}

bool a_held_anywhere() {
    // A set to repeat goes up and down ten times a second under one finger: a
    // third of a second on a story page was the three presses and the one more
    // that skip the whole story (story_skip.cpp). It is one press here, for a
    // tenth of a second and, where a frame takes as long, one look without it.
    static clock::Clock::time_point last{};
    static uint32_t without = 0;
    const platform::Settings* const set = d3d_config().settings;
    const auto now = clock::now();
    bool held = false;
    for (uint32_t port = 0; port < platform::Input::kPorts; ++port) {
        const platform::PadState s = glance_at(port);
        held = held || (s.connected && s.analog[platform::kPadA] > 0x40);
    }
    if (held) return last = now, without = 0, true;
    ++without;
    return set && set->hold[platform::kCtlA] == platform::Hold::Repeat && (now - last < std::chrono::milliseconds(100) || (without < 2 && now - last < std::chrono::milliseconds(platform::kAway)));
}

void register_xinput(platform::Input* input) {
    g_input = input;
    // By name (the build's XDK symbols, as the lift found them), with a clear stop for one that isn't there.
    auto symbol = [](const char* name) {
        const XdkSymbol* s = xdk_symbol(name);
        if (!s) {
            static std::string why;
            why = strf("the controller library's %s isn't among this build's XDK symbols", name);
            rt::trap(0, why.c_str());
        }
        return s->address;
    };
    g_gamepad = symbol("g_DeviceType_Gamepad");
    g_set_last_error = symbol("SetLastError");
    register_hle(build_address("XInitDevices jump"), "XInitDevices", x_init_devices);  // a jump to the function itself
    register_hle(symbol("XInitDevices"), "XInitDevices", x_init_devices);
    register_hle(symbol("XGetDevices"), "XGetDevices", x_get_devices);
    register_hle(symbol("XGetDeviceChanges"), "XGetDeviceChanges", x_get_device_changes);
    register_hle(symbol("XInputOpen"), "XInputOpen", x_input_open);
    register_hle(symbol("XInputClose"), "XInputClose", x_input_close);
    register_hle(symbol("XInputGetState"), "XInputGetState", x_input_get_state);
    register_hle(symbol("XInputSetState"), "XInputSetState", x_input_set_state);
}

}  // namespace qilin::host
