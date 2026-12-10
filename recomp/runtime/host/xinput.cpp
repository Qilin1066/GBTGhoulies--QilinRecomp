// XInput (the XPP library: the Xbox's controller ports), replaced natively
// over platform::Input (SDL3's gamepads, and the keyboard on port 1).
//
// The game asks about one device type, gamepads (XDEVICE_TYPE_GAMEPAD, the
// descriptor at 0x1FCDC8); any other type stops the runtime. Its input code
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
#include <array>
#include <string>
#include <unordered_map>

#include "host.hpp"
#include "input.hpp"
#include "strf.hpp"

namespace qilin::host {
namespace {

uint32_t g_gamepad = 0;         // XDEVICE_TYPE_GAMEPAD: the library's descriptor (g_DeviceType_Gamepad, 0x1FCDC8)
uint32_t g_set_last_error = 0;  // XAPI's SetLastError, lifted (0x14B00C)
constexpr uint32_t kHandleBase = 0x58490000;  // the first handle; the game only passes them back
constexpr uint32_t kErrorSuccess = 0, kErrorSharingViolation = 32, kErrorIoPending = 997, kErrorDeviceNotConnected = 1167;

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

[[noreturn]] void unmodelled(const char* fn, const std::string& what) {
    static std::string why;
    why = strf("%s: %s isn't modelled yet", fn, what.c_str());
    rt::trap(0, why.c_str());
}

void gamepads_only(const char* fn, uint32_t type) {
    if (type != g_gamepad) unmodelled(fn, strf("device type %08X (only gamepads, %08X, are)", type, g_gamepad));
}

// The port's connection generation now (0: empty), stepped when what's in
// it changed. A scripted port (--press) is a device of its own.
uint64_t connection_id(uint32_t port) {
    uint64_t source = 0;
    if (scripted_ports() & (1u << port)) source = uint64_t(2) << 32;
    else if (g_input) source = g_input->connection_id(port);
    Connection& slot = g_connections[port];
    if (source != slot.source) {
        slot.source = source;
        ++slot.generation;
    }
    return source ? slot.generation : 0;
}

OpenController& controller_handle(rt::Context& c, const char* fn) {
    const uint32_t handle = arg(c, 0);
    const auto it = g_open.find(handle);
    if (it == g_open.end()) unmodelled(fn, strf("handle %08X, which isn't open", handle));
    return it->second;
}

// VOID XInitDevices(DWORD dwPreallocTypeCount, PXDEVICE_PREALLOC_TYPE PreallocTypes):
// starts the USB stack and reserves handles for the device types listed.
void x_init_devices(rt::Context& c) {
    const uint32_t count = arg(c, 0), types = arg(c, 1);
    for (uint32_t i = 0; i < count; ++i) gamepads_only("XInitDevices", rt::ld32(mem(c), types + 8 * i, 0));
    ret(c, c.eax, 8);
}

// DWORD XGetDevices(PXPP_DEVICE_TYPE DeviceType): a bitmap of the ports with
// a device of that type. What it reports is where XGetDeviceChanges counts from.
void x_get_devices(rt::Context& c) {
    gamepads_only("XGetDevices", arg(c, 0));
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
    gamepads_only("XGetDeviceChanges", arg(c, 0));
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
    st(c, arg(c, 1), insertions);
    st(c, arg(c, 2), removals);
    ret(c, (insertions | removals) ? 1 : 0, 12);
}

// HANDLE XInputOpen(PXPP_DEVICE_TYPE DeviceType, DWORD dwPort, DWORD dwSlot,
//     PXINPUT_POLLING_PARAMETERS pPollingParameters): a handle to the
// controller in a port (dwSlot is for devices plugged into a controller,
// XDEVICE_NO_SLOT here), or NULL with ERROR_DEVICE_NOT_CONNECTED (or
// ERROR_SHARING_VIOLATION for a pad that's open already).
void x_input_open(rt::Context& c) {
    gamepads_only("XInputOpen", arg(c, 0));
    const uint32_t port = arg(c, 1), slot = arg(c, 2), polling = arg(c, 3);
    if (slot != 0) unmodelled("XInputOpen", strf("slot %u", slot));
    if (polling) unmodelled("XInputOpen", "polling parameters (the game's own polling rate)");
    const uint64_t connection = port < g_connections.size() ? connection_id(port) : 0;
    if (!connection) {
        call_guest(c, g_set_last_error, {kErrorDeviceNotConnected});
        return ret(c, 0, 16);
    }
    const auto previous = g_open.find(g_last_handle[port]);
    if (previous != g_open.end() && previous->second.connection == connection) {
        call_guest(c, g_set_last_error, {kErrorSharingViolation});
        return ret(c, 0, 16);
    }
    // A handle of its own: the port's previous one stays closeable after
    // its pad is removed, so the new pad may be opened before it's closed.
    const uint32_t handle = g_next_handle++;
    g_open.emplace(handle, OpenController{port, connection, 0, {}});
    g_last_handle[port] = handle;
    ret(c, handle, 16);
}

// VOID XInputClose(HANDLE hDevice). Rumble stops with it, as the device's
// state is cleared on the console (if the pad is still the one opened).
void x_input_close(rt::Context& c) {
    const OpenController& pad = controller_handle(c, "XInputClose");
    if (g_input && pad.connection == connection_id(pad.port)) g_input->rumble(pad.port, 0, 0);
    g_open.erase(arg(c, 0));
    ret(c, c.eax, 4);
}

// DWORD XInputGetState(HANDLE hDevice, PXINPUT_STATE pState): the
// controller's state as XINPUT_STATE { dwPacketNumber; XINPUT_GAMEPAD
// { wButtons; bAnalogButtons[8]; sThumbLX, sThumbLY, sThumbRX, sThumbRY } },
// or ERROR_DEVICE_NOT_CONNECTED once it's been removed.
void x_input_get_state(rt::Context& c) {
    OpenController& p = controller_handle(c, "XInputGetState");
    if (p.connection != connection_id(p.port)) return ret(c, kErrorDeviceNotConnected, 8);
    const platform::PadState s = with_script(p.port, g_input ? g_input->state(p.port) : platform::PadState{});
    if (!s.connected) return ret(c, kErrorDeviceNotConnected, 8);
    if (s != p.last) {
        ++p.packet;
        p.last = s;
    }
    const rt::Mem m = mem(c);
    const uint32_t out = arg(c, 1);
    rt::st32(m, out, p.packet, 0);
    rt::st16(m, out + 4, s.buttons, 0);
    for (uint32_t i = 0; i < 8; ++i) rt::st8(m, out + 6 + i, s.analog[i], 0);
    for (uint32_t i = 0; i < 4; ++i) rt::st16(m, out + 14 + 2 * i, uint16_t(s.thumbs[i]), 0);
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
    const OpenController& pad = controller_handle(c, "XInputSetState");
    const uint32_t fb = arg(c, 1);
    if (rt::ld32(mem(c), fb + 4, 0)) unmodelled("XInputSetState", "a completion event (hEvent)");
    if (pad.connection != connection_id(pad.port)) {
        st(c, fb, kErrorDeviceNotConnected);
        return ret(c, kErrorDeviceNotConnected, 8);
    }
    if (g_input) g_input->rumble(pad.port, rt::ld16(mem(c), fb + 0x42, 0), rt::ld16(mem(c), fb + 0x44, 0));
    st(c, fb, kErrorSuccess);
    ret(c, kErrorIoPending, 8);
}

}  // namespace

bool a_held_anywhere() {
    for (uint32_t port = 0; port < platform::Input::kPorts; ++port) {
        const platform::PadState s = with_script(port, g_input ? g_input->state(port) : platform::PadState{});
        if (s.connected && s.analog[platform::kPadA] > 0x40) return true;
    }
    return false;
}

void register_xinput(platform::Input* input) {
    g_input = input;
    // By name (xdk_symbols.inc), with a clear stop for one that isn't there.
    auto symbol = [](const char* name) {
        const XdkSymbol* s = xdk_symbol(name);
        if (!s) {
            static std::string why;
            why = strf("the controller library's %s isn't in xdk_symbols.inc", name);
            rt::trap(0, why.c_str());
        }
        return s->address;
    };
    g_gamepad = symbol("g_DeviceType_Gamepad");
    g_set_last_error = symbol("SetLastError");
    register_hle(0x1FDD30, "XInitDevices", x_init_devices);  // a jump to the function itself
    register_hle(symbol("XInitDevices"), "XInitDevices", x_init_devices);
    register_hle(symbol("XGetDevices"), "XGetDevices", x_get_devices);
    register_hle(symbol("XGetDeviceChanges"), "XGetDeviceChanges", x_get_device_changes);
    register_hle(symbol("XInputOpen"), "XInputOpen", x_input_open);
    register_hle(symbol("XInputClose"), "XInputClose", x_input_close);
    register_hle(symbol("XInputGetState"), "XInputGetState", x_input_get_state);
    register_hle(symbol("XInputSetState"), "XInputSetState", x_input_set_state);
}

}  // namespace qilin::host
