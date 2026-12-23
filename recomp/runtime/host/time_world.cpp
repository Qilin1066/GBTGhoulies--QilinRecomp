// Fixes beside lifted game functions (rt::before_entry, rt::after_return)
// for what goes by the frame instead of by time in the game's scenes and
// their characters, and so changes with the frame rate. qilin lift hooks
// the functions from game.hpp's kTimeWorldHooks. At the original frame rate
// nothing here acts but the camera_shake setting.
#include <algorithm>
#include <bit>
#include <cstdint>
#include <utility>

#include "clock.hpp"
#include "host.hpp"
#include "settings.hpp"

namespace qilin::host {
namespace {

constexpr uint32_t kTimeStep = 0x5096C0;  // the frame's time step in seconds (the frame clock's)
constexpr uint32_t kRandom = 0x54DD7C;    // the game's random numbers' state
constexpr float kConsoleStep = 1.0f / 30.0f;

float ldf(const rt::Mem& m, uint32_t a) { return std::bit_cast<float>(rt::ld32(m, a, 0)); }

bool by_time() {
    static const platform::Settings defaults;
    const auto* settings = host::d3d_config().settings;
    return !clock::is_virtual_console() && (settings ? *settings : defaults).frame_rate != platform::Settings::FrameRate::Original;
}

// The scene where buttons have to be pressed in time (its update is 0x84960)
// jolts the camera at every beat: for the quarter of a second counted down at
// +0xAC, 0x84E50 adds a random angle to the camera's angle of view, up to a
// degree either way and less as the time runs out. It draws a new one at every
// frame: 30 a second on the console, so the picture trembled twice as fast at
// 60 frames a second and was a blur at 144. A shorter step than the
// console's gets the same random number until a 30th of a second is over. The
// jolt still dies down at every frame, and the game's own random numbers
// go on as if none had been drawn.
constexpr uint32_t kBeatCamera = 0x84E50;  // eax the scene
constexpr uint32_t kJoltLeft = 0xAC;

struct Jolt {
    uint32_t scene = 0;   // none: no jolt under way
    float left = 0;       // of its time, after the last frame
    float since = 0;      // seconds since the last random number was drawn
    uint32_t random = 0;  // the state it was drawn from
    bool held = false;    // for this call the game has that state, and `game` is its own
    uint32_t game = 0;
};
thread_local Jolt t_jolt;

void beat_camera_begin(const rt::Mem& m, uint32_t scene) {
    Jolt& j = t_jolt;
    const float left = ldf(m, scene + kJoltLeft), step = ldf(m, kTimeStep);
    if (!(left > 0) || !by_time()) {
        j = {};
        return;
    }
    // A new beat sets the time back to its start, and draws at once.
    const bool same = j.scene == scene && left <= j.left;
    constexpr float due = kConsoleStep - 0.0005f;
    j.scene = scene;
    j.game = rt::ld32(m, kRandom, 0);
    j.held = same && step >= 0 && j.since + step < due;
    if (j.held) {
        j.since += step;
        rt::st32(m, kRandom, j.random, 0);
    } else {
        j.since = same ? std::max(j.since + step - kConsoleStep, 0.0f) : 0.0f;
        if (!(j.since < due)) j.since = 0;
        j.random = j.game;
    }
}

void beat_camera_end(const rt::Mem& m) {
    Jolt& j = t_jolt;
    if (!j.scene) return;
    if (std::exchange(j.held, false)) rt::st32(m, kRandom, j.game, 0);
    j.left = ldf(m, j.scene + kJoltLeft);
}

// The jolt made weaker (camera_shake). Its strength is four times what is left
// of its time once the frame's step is off it, so the call is given as much
// time as leaves that share of it, and the scene its own time back after.
constexpr uint32_t kTimeScale = 0x4312C4, kStopped = 0x4312DC;  // the game's speed; above 0: its time stands still
struct Softer {
    uint32_t scene = 0;
    float left = 0;  // what the original leaves
};
thread_local Softer t_softer;

void soften_begin(const rt::Mem& m, uint32_t scene) {
    t_softer = {};
    const auto* settings = host::d3d_config().settings;
    const float left = ldf(m, scene + kJoltLeft);
    if (!settings || settings->camera_shake >= 100 || !(left > 0)) return;
    const float step = ldf(m, kStopped) > 0 ? 0.0f : ldf(m, kTimeStep) * ldf(m, kTimeScale);
    t_softer = {scene, left - step};
    const float share = std::max(left - step, 0.0f) * float(settings->camera_shake) / 100;
    rt::st32(m, scene + kJoltLeft, std::bit_cast<uint32_t>(step + share), 0);
}

void soften_end(const rt::Mem& m) {
    const Softer was = std::exchange(t_softer, {});
    if (was.scene) rt::st32(m, was.scene + kJoltLeft, std::bit_cast<uint32_t>(was.left), 0);
}

}  // namespace

// The hooks are in the USA's layout only (Europe's is the same), as the
// shadows' are.
bool time_world_begin(rt::Context& c, uint32_t fn) {
    if (fn != kBeatCamera) return false;
    beat_camera_begin(rt::Mem{c.mem, c.mem_size}, c.eax);
    soften_begin(rt::Mem{c.mem, c.mem_size}, c.eax);
    return true;
}

bool time_world_end(rt::Context& c, uint32_t fn) {
    if (fn != kBeatCamera) return false;
    soften_end(rt::Mem{c.mem, c.mem_size});
    beat_camera_end(rt::Mem{c.mem, c.mem_size});
    return true;
}

}  // namespace qilin::host
