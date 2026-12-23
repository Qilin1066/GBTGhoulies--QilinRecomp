// Scripted controller presses on the Xbox's four ports, for headless runs.
#include <algorithm>
#include <array>
#include <charconv>
#include <limits>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "clock.hpp"
#include "host.hpp"
#include "input.hpp"
#include "strf.hpp"

namespace qilin::host {

namespace {

struct Press {
    uint64_t from = 0, until = 0;
    uint16_t buttons = 0;
    uint8_t analog = 0;  // bit n: analog button n fully pressed
    bool fight = false;      // the fighting button (PadState::fight)
    int turn = 0;            // 1: the mouse turns the camera to the right, -1: left
    int16_t thumbs[4] = {};  // full deflections: left x, y, right x, y (y positive up)
};
struct Script {
    std::vector<Press> presses;
    bool milliseconds = false;
    bool scene = false;  // frames of each scene visited (--visit)
    std::optional<clock::Clock::time_point> epoch;
    uint64_t generation = 0;
};
std::array<Script, platform::Input::kPorts> g_scripts;
std::mutex g_scripts_mutex;

}  // namespace

platform::PadState with_script(uint32_t port, platform::PadState s) {
    const std::lock_guard lock(g_scripts_mutex);
    if (port >= g_scripts.size() || g_scripts[port].presses.empty()) return s;
    Script& script = g_scripts[port];
    s.connected = true;
    uint64_t now = script.scene ? scene_tour_frame_number() : frames_shown();
    if (script.milliseconds) {
        const auto tick = clock::now();
        auto& epoch = script.epoch;
        if (!epoch) epoch = tick;
        now = uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(tick - *epoch).count());
    }
    if (!port) s = scene_tour_presses(s);
    for (const Press& p : script.presses)
        if (now >= p.from && now < p.until) {
            s.buttons |= p.buttons, s.fight |= p.fight;
            for (uint32_t i = 0; i < 8; ++i)
                if (p.analog & (1u << i)) s.analog[i] = 255;
            for (uint32_t i = 0; i < 4; ++i)
                if (p.thumbs[i]) s.thumbs[i] = p.thumbs[i];
        }
    return s;
}

// Two degrees at each look, as a mouse moved steadily would.
float scripted_turn() {
    const std::lock_guard lock(g_scripts_mutex);
    const Script& script = g_scripts[0];
    if (script.presses.empty() || script.milliseconds) return 0;
    const uint64_t now = script.scene ? scene_tour_frame_number() : frames_shown();
    float degrees = 0;
    for (const Press& p : script.presses)
        if (now >= p.from && now < p.until) degrees += 2.0f * float(p.turn);
    return degrees;
}

uint64_t scripted_connection_id(uint32_t port) {
    const std::lock_guard lock(g_scripts_mutex);
    if (port >= g_scripts.size() || g_scripts[port].presses.empty()) return 0;
    return (uint64_t{1} << 63) | g_scripts[port].generation;
}

uint32_t scripted_ports() {
    const std::lock_guard lock(g_scripts_mutex);
    uint32_t active = 0;
    for (uint32_t port = 0; port < g_scripts.size(); ++port)
        if (!g_scripts[port].presses.empty()) active |= 1u << port;
    return active;
}

bool set_input_script(std::string_view script, std::string* why, uint32_t port) {
    const auto fail = [why](std::string message) {
        if (why) *why = std::move(message);
        return false;
    };
    if (port >= g_scripts.size()) return fail("controller port must be 1 through 4");
    if (script.ends_with(',')) return fail("controller script ends with an empty press");
    struct Name {
        std::string_view name;
        uint16_t button;
        int analog;
        int thumb = -1;     // the axis (left x, y, right x, y)
        int16_t value = 0;  // and its deflection
    };
    static constexpr Name kNames[] = {
        {"a", 0, 0}, {"b", 0, 1}, {"x", 0, 2}, {"y", 0, 3}, {"black", 0, 4}, {"white", 0, 5}, {"lt", 0, 6}, {"rt", 0, 7},
        {"up", 0x1, -1}, {"down", 0x2, -1}, {"left", 0x4, -1}, {"right", 0x8, -1}, {"start", 0x10, -1}, {"back", 0x20, -1},
        {"ls", 0x40, -1}, {"rs", 0x80, -1}, {"fight", 0, -1}, {"ml", 0, -1}, {"mr", 0, -1},
        {"ll", 0, -1, 0, -32768}, {"lr", 0, -1, 0, 32767}, {"ld", 0, -1, 1, -32768}, {"lu", 0, -1, 1, 32767},
        {"rl", 0, -1, 2, -32768}, {"rr", 0, -1, 2, 32767}, {"rd", 0, -1, 3, -32768}, {"ru", 0, -1, 3, 32767},
    };
    const auto number = [](std::string_view t, uint64_t& v) {
        const auto r = std::from_chars(t.data(), t.data() + t.size(), v);
        return r.ec == std::errc() && r.ptr == t.data() + t.size() && !t.empty();
    };
    const bool milliseconds = script.starts_with("ms:");
    if (milliseconds) {
        script.remove_prefix(3);
        if (script.empty()) return fail("the millisecond script contains no controller presses");
    }
    const bool scene = script.starts_with("scene:");
    if (scene) script.remove_prefix(6);
    std::vector<Press> out;
    while (!script.empty()) {
        const size_t comma = script.find(',');
        const std::string_view item = script.substr(0, comma);
        script = comma == std::string_view::npos ? std::string_view() : script.substr(comma + 1);
        const size_t colon = item.find(':'), slash = item.find('/');
        Press p;
        uint64_t hold = milliseconds ? 100 : 6;
        if (colon == std::string_view::npos || !number(item.substr(0, colon), p.from) ||
            (slash != std::string_view::npos && (slash < colon || !number(item.substr(slash + 1), hold) || !hold))) {
            return fail(strf("\"%.*s\" isn't %s", int(item.size()), item.data(),
                             milliseconds ? "MS:BUTTONS[/MS]" : "FRAME:BUTTONS[/FRAMES]"));
        }
        if (hold > std::numeric_limits<uint64_t>::max() - p.from) {
            return fail(milliseconds ? "the controller press extends past the last representable millisecond"
                                     : "the controller press extends past the last representable frame");
        }
        std::string_view names = item.substr(colon + 1, slash == std::string_view::npos ? std::string_view::npos : slash - colon - 1);
        if (names.ends_with('+')) return fail("controller press ends with an empty button");
        while (!names.empty()) {
            const size_t plus = names.find('+');
            const std::string_view n = names.substr(0, plus);
            names = plus == std::string_view::npos ? std::string_view() : names.substr(plus + 1);
            const auto it = std::ranges::find(kNames, n, &Name::name);
            if (it == std::end(kNames)) {
                return fail(strf("no button called \"%.*s\"", int(n.size()), n.data()));
            }
            if (it->analog >= 0) p.analog |= uint8_t(1u << it->analog);
            if (it->thumb >= 0) p.thumbs[it->thumb] = it->value;
            p.buttons |= it->button;
            p.fight |= n == "fight";
            p.turn += int(n == "mr") - int(n == "ml");
        }
        if (!p.buttons && !p.analog && !p.fight && !p.turn && !p.thumbs[0] && !p.thumbs[1] && !p.thumbs[2] && !p.thumbs[3]) {
            return fail(strf("\"%.*s\" presses nothing", int(item.size()), item.data()));
        }
        p.until = p.from + hold;
        out.push_back(p);
    }
    const std::lock_guard lock(g_scripts_mutex);
    const Script& previous = g_scripts[port];
    const uint64_t generation = previous.generation + uint64_t(previous.presses.empty() && !out.empty());
    g_scripts[port] = {std::move(out), milliseconds, scene, std::nullopt, generation};
    if (why) why->clear();
    return true;
}

}  // namespace qilin::host
