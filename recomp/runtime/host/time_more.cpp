// What the game counts by the frame without ever reading the time step, made
// to go by time at frame rates above the console's 30 a second: the curtains
// drawn open or shut, the fade-in of the menus' pictures, and how long two
// screens wait before the picture goes under what they show. The fixes run
// beside the lifted originals (rt::before_entry, rt::after_return), which
// qilin lift hooks from game.hpp's kTimeMoreHooks. At a step of 1/30 s or
// longer, and with frame_rate = original, nothing here changes anything
// (but the curtains, which slow with the rest under game_speed, comfort.cpp).
#include <bit>
#include <cmath>
#include <cstdint>
#include <utility>
#include <vector>

#include "clock.hpp"
#include "host.hpp"
#include "settings.hpp"

namespace qilin::host {
namespace {

constexpr uint32_t kTimeStep = 0x5096C0;  // the frame's time step in seconds (the frame clock's)
constexpr uint32_t kFrames = 0x4DEA58;    // frames so far: 0x33C80 adds one at each frame's start
constexpr uint32_t kGameSpeed = 0x4312C4;  // what the step is multiplied by: 1, or less by game_speed
constexpr float kConsoleStep = 1.0f / 30.0f;

bool by_time() {
    static const platform::Settings defaults;
    const auto* settings = host::d3d_config().settings;
    return !clock::is_virtual_console() && (settings ? *settings : defaults).frame_rate != platform::Settings::FrameRate::Original;
}

// Whether one of the console's frames starts in this one (a tick), as
// time_ui.cpp counts them: a frame as long as the console's always is one.
struct Ticks {
    uint32_t frame = 0;  // the frame last counted
    float time = 0;      // since the last tick was due
    bool due = true;
    bool started = false;
};
thread_local Ticks t_ticks, t_play_ticks;  // by the clock; at the speed the game goes

bool tick(const rt::Mem& m, Ticks& t = t_ticks, float speed = 1) {
    const uint32_t frame = rt::ld32(m, kFrames, 0);
    if (t.started && t.frame == frame) return t.due;
    // (Frames in which no hook ran count too, unless they can't be told.)
    uint32_t frames = frame - t.frame;
    if (!t.started || frames > 1000) frames = 1;
    t.started = true;
    t.frame = frame;
    const float step = std::bit_cast<float>(rt::ld32(m, kTimeStep, 0));
    if (!(step >= 0 && (speed < 1 || step < 0.033f))) {
        t.time = 0;
        return t.due = true;
    }
    t.time += step * speed * float(frames);
    // (Half a millisecond early at most: two steps of 1/60 s are a tick whatever they round to.)
    const float whole = std::floor((t.time + 0.0005f) / kConsoleStep);
    t.time -= whole * kConsoleStep;
    return t.due = whole > 0;
}

// ---- Curtains drawn open or shut

// 0x1137E0, after the cloths' step, draws the pairs of curtains (the list at
// 0x50E388, 0x2C bytes each) whose state at +0x28 is 1 or 2: each call moves
// the edge held at a third of their width by 0.008 of the curtain's, and
// counts +0x24 up to 100 or down to 0. That is 3.3 s on the console, 1.7 s
// at 60 frames a second and 0.7 s at 144. Between ticks the state is 0, for
// which it does nothing; the held edge stays where it is (the cloths' step
// leaves held points alone) and the rest of the cloth hangs on.
constexpr uint32_t kDrawCurtains = 0x1137E0, kCurtains = 0x50E388;
constexpr uint32_t kCurtainSize = 0x2C, kCurtainState = 0x28;
thread_local std::vector<std::pair<uint32_t, uint8_t>> t_curtains;

void curtains_begin(const rt::Mem& m) {
    t_curtains.clear();
    const float at = std::bit_cast<float>(rt::ld32(m, kGameSpeed, 0)), speed = at > 0 && at < 1 ? at : 1.0f;
    if ((speed == 1 && !by_time()) || clock::is_virtual_console() || tick(m, t_play_ticks, speed)) return;
    const uint32_t list = rt::ld32(m, kCurtains, 0);
    if (!list) return;
    const uint32_t end = rt::ld32(m, list + 8, 0);
    for (uint32_t pair = rt::ld32(m, list + 4, 0); pair < end; pair += kCurtainSize) {
        const uint8_t state = rt::ld8(m, pair + kCurtainState, 0);
        if (state != 1 && state != 2) continue;
        t_curtains.emplace_back(pair + kCurtainState, state);
        rt::st8(m, pair + kCurtainState, 0, 0);
    }
}

void curtains_end(const rt::Mem& m) {
    for (const auto& [at, state] : t_curtains) rt::st8(m, at, state, 0);
    t_curtains.clear();
}

// ---- The menus' pictures

// Three screens draw a small picture until the large one is loaded, then fade
// that in by the number of times they have drawn it: 255 / 20 more a frame,
// after 7 frames, 1 or 10. The fade of 0.67 s took 0.33 s at 60 frames a
// second and 0.14 s at 144. Between ticks the count goes back to what it was
// before the draw. Each takes its screen as its argument; two keep a picture
// for each entry, the current one's number in the screen.
struct Pictures {
    uint32_t draw, chosen, size, count;  // the function; the current entry's number (0: only one), an entry's size, the count
};
constexpr Pictures kPictures[] = {
    {0xD9640, 0x85C, 0x2C4, 0x2B0},
    {0xE62F0, 0x850, 0x2C0, 0x2B0},
    {0xDDF20, 0, 0, 0xB84},
};
struct PictureCount {
    uint32_t at = 0, was = 0;
};
thread_local PictureCount t_picture;

void picture_begin(const rt::Mem& m, uint32_t esp, const Pictures& p) {
    t_picture = {};
    if (tick(m)) return;
    const uint32_t screen = rt::ld32(m, esp + 4, 0);
    const uint32_t entry = p.chosen ? rt::ld32(m, screen + p.chosen, 0) * p.size : 0;
    t_picture.at = screen + entry + p.count;
    t_picture.was = rt::ld32(m, t_picture.at, 0);
}

void picture_end(const rt::Mem& m) {
    const PictureCount count = std::exchange(t_picture, {});
    if (count.at && rt::ld32(m, count.at, 0) == count.was + 1) rt::st32(m, count.at, count.was, 0);
}

// ---- Waits before the picture goes under the text

// Two screens set bit 0x2000 of the flags at 0x50EA9C some frames after they
// open, from which on their picture is drawn under the text and effects
// instead of over them. 0x12C340 updates the one between scenes: in its state
// 1 (0x54632C) it counts 0x546348 down from 15, half a second on the console
// and a tenth at 144 frames a second. 0x475B0 (eax the screen) does the same
// from 5 at +0xF4 in the state 1 at +0xCC. Between ticks each is given one
// more to count, so that it stays where it is.
struct Wait {
    uint32_t update, state, count;
};
constexpr Wait kBetweenScenes = {0x12C340, 0x54632C, 0x546348}, kScreen = {0x475B0, 0xCC, 0xF4};

void wait_begin(const rt::Mem& m, const Wait& w, uint32_t screen) {
    if (!by_time() || tick(m)) return;
    const uint32_t count = rt::ld32(m, screen + w.count, 0);
    if (count && rt::ld32(m, screen + w.state, 0) == 1) rt::st32(m, screen + w.count, count + 1, 0);
}

}  // namespace

// The hooks are in the USA's layout only (Europe's is the same), as
// game_fixes.cpp's are. They change no register and no flag.
bool time_more_begin(rt::Context& c, uint32_t fn) {
    const rt::Mem m{c.mem, c.mem_size};
    switch (fn) {
        case kDrawCurtains: curtains_begin(m); return true;
        case kBetweenScenes.update: wait_begin(m, kBetweenScenes, 0); return true;
        case kScreen.update: wait_begin(m, kScreen, c.eax); return true;
        default: break;
    }
    for (const Pictures& p : kPictures) {
        if (fn != p.draw) continue;
        if (by_time()) picture_begin(m, c.esp, p);
        return true;
    }
    return false;
}

bool time_more_end(rt::Context& c, uint32_t fn) {
    const rt::Mem m{c.mem, c.mem_size};
    switch (fn) {
        case kDrawCurtains: curtains_end(m); return true;
        case kBetweenScenes.update: case kScreen.update: return true;
        default: break;
    }
    for (const Pictures& p : kPictures) {
        if (fn != p.draw) continue;
        picture_end(m);
        return true;
    }
    return false;
}

}  // namespace qilin::host
