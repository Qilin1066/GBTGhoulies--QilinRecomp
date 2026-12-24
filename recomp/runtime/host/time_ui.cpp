// What the game's shaking free, flickering lights, impact sounds, shimmer and
// health roulette do by the frame, made to go by time at frame rates above
// the console's 30 a second. The fixes run beside the lifted originals
// (rt::before_entry, rt::after_return), which qilin lift hooks from
// game.hpp's kTimeUiHooks. At a step of 1/30 s or longer, and with
// frame_rate = original, nothing here changes anything but the settings
// hold_to_shake and steady_lights, which act at any rate.
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <utility>

#include "clock.hpp"
#include "host.hpp"
#include "settings.hpp"

namespace qilin::host {
namespace {

constexpr uint32_t kTimeStep = 0x5096C0;  // the frame's time step in seconds (the frame clock's)
constexpr uint32_t kFrames = 0x4DEA58;    // frames so far: 0x33C80 adds one at each frame's start
constexpr float kConsoleStep = 1.0f / 30.0f;

float ldf(const rt::Mem& m, uint32_t a) { return std::bit_cast<float>(rt::ld32(m, a, 0)); }
void stf(const rt::Mem& m, uint32_t a, float v) { rt::st32(m, a, std::bit_cast<uint32_t>(v), 0); }

bool by_time() {
    static const platform::Settings defaults;
    const auto* settings = host::d3d_config().settings;
    return !clock::is_virtual_console() && (settings ? *settings : defaults).frame_rate != platform::Settings::FrameRate::Original;
}

// The console's frames, counted by time: a frame in which one of them starts
// is a tick, and does what the original does once a frame; the others leave
// it be. A frame as long as the console's or longer is always one.
struct Ticks {
    uint32_t frame = 0;  // the frame last counted
    uint32_t count = 0;  // the console's frames so far
    float time = 0;      // since the last tick was due
    float since = 0;     // since the last frame that was one
    float length = kConsoleStep;  // from the tick before to the last one
    bool due = true;     // this frame is a tick
    bool started = false;
};
thread_local Ticks t_ticks;

const Ticks& ticks(const rt::Mem& m) {
    Ticks& t = t_ticks;
    const uint32_t frame = rt::ld32(m, kFrames, 0);
    if (t.started && t.frame == frame) return t;
    // (Frames in which no hook ran count too, unless they can't be told.)
    uint32_t frames = frame - t.frame;
    if (!t.started) t.count = frame - 1;
    if (!t.started || frames > 1000) frames = 1;
    t.started = true;
    t.frame = frame;
    if (t.due) t.since = 0;
    const float step = ldf(m, kTimeStep);
    if (!(step >= 0 && step < 0.033f)) {
        t.count += frames, t.time = 0, t.due = true, t.length = kConsoleStep;
        return t;
    }
    t.time += step * float(frames);
    t.since += step * float(frames);
    // (Half a millisecond early at most: two steps of 1/60 s are a tick whatever they round to.)
    const float whole = std::floor((t.time + 0.0005f) / kConsoleStep);
    t.due = whole > 0;
    if (t.due) t.length = t.since;
    t.count += uint32_t(whole);
    t.time -= whole * kConsoleStep;
    return t;
}

// ---- Shaking free

// 0x109810 (esi its state, eax the stick, edi what it goes by) tells whether
// a stick is being shaken: if it moved by more than 0.3 since the frame
// before, two levels (one to 1, one to 7 up to 30) go up by 0.5, else down by
// 0.1, and with the first at the top for 0.067 s the stick counts as shaken:
// what holds the player then runs out 2.5 times as fast (0x137840, 0x8CC40),
// or moves on to its next stage at a full second level (0x8B6C0). In half the time a
// stick moves half as far, so at 60 frames a second it had to be shaken twice
// as hard, and the levels rose and fell twice as fast. The state now moves on
// at the ticks alone, each a console step long; at rates that aren't a
// multiple of 30 ticks are uneven, and the stick's way is made a console
// step's share of the time it took.
constexpr uint32_t kShaking = 0x109810;
struct Shaking {
    uint32_t at = 0;
    std::array<uint32_t, 6> state{};  // the stick's last place, two levels, a timer, whether shaken
    uint32_t step = 0;
    bool stepped = false;
};
thread_local Shaking t_shaking;

void shaking_begin(const rt::Mem& m, uint32_t state, uint32_t stick) {
    t_shaking = {};
    const Ticks& t = ticks(m);
    if (t.due) {
        const uint32_t step = rt::ld32(m, kTimeStep, 0);
        if (!(std::bit_cast<float>(step) < 0.033f)) return;
        const float share = kConsoleStep / t.length;
        for (uint32_t a = 0; a < 8; a += 4) {
            const float now = ldf(m, stick + a);
            stf(m, state + a, now - (now - ldf(m, state + a)) * share);
        }
        t_shaking.step = step, t_shaking.stepped = true;
        return stf(m, kTimeStep, kConsoleStep);
    }
    t_shaking.at = state;
    for (uint32_t k = 0; k < 6; ++k) t_shaking.state[k] = rt::ld32(m, state + 4 * k, 0);
}

void shaking_end(const rt::Mem& m) {
    const Shaking was = std::exchange(t_shaking, {});
    if (was.stepped) rt::st32(m, kTimeStep, was.step, 0);
    if (!was.at) return;
    for (uint32_t k = 0; k < 6; ++k) rt::st32(m, was.at + 4 * k, was.state[k], 0);
}

// hold_to_shake: a stick held more than halfway counts as moved. The place
// it had is put opposite where it is, twice as far as the stick is out; the
// call leaves the stick's own there as ever, so letting go stops it.
void held_stick(const rt::Mem& m, uint32_t state, uint32_t stick) {
    const float x = ldf(m, stick), y = ldf(m, stick + 4);
    if (!(x * x + y * y > 0.25f)) return;
    stf(m, state, -x);
    stf(m, state + 4, -y);
}

// ---- Flickering light

// 0x1185E0, while a scene's script has the level's light flicker (0x50E944),
// counts 0x50E94C down each frame and at 0 throws a new brightness, 0.7 to 1:
// 15 a second on the console, 30 at 60 frames. Between ticks the count gets
// back what it is about to lose.
constexpr uint32_t kLevelLight = 0x1185E0, kFlickers = 0x50E944, kFlickerCount = 0x50E94C;

void level_light_begin(const rt::Mem& m) {
    if (ticks(m).due || !rt::ld32(m, kFlickers, 0)) return;
    const uint32_t left = rt::ld32(m, kFlickerCount, 0);
    if (int32_t(left) > 0) rt::st32(m, kFlickerCount, left + 1, 0);
}

// steady_lights: the flicker held in the middle of its range, its count never
// at 0, and a quarter of the light lightning throws on the level: with neither
// the flicker nor the slow pulse (0x50E950) on, that is all 0x1185E0 leaves in
// the three colours at 0x509B3C, anew each frame.
constexpr uint32_t kPulses = 0x50E950, kFlickerLight = 0x50E948, kSceneLight = 0x509B3C;

void steady_light_begin(const rt::Mem& m) {
    if (!rt::ld32(m, kFlickers, 0)) return;
    stf(m, kFlickerLight, 0.85f);
    rt::st32(m, kFlickerCount, 5, 0);
}

void steady_light_end(const rt::Mem& m) {
    if (rt::ld32(m, kFlickers, 0) || rt::ld32(m, kPulses, 0)) return;
    for (uint32_t a = kSceneLight; a < kSceneLight + 12; a += 4) stf(m, a, ldf(m, a) * 0.25f);
}

// 0xFDDA0 goes over the room's lamps (40 pointers at 0x509B7C): those with
// 0x40 at +0x66 get a new random colour, with 0x80 a new random reach, in the
// frames whose number has none of the bits at +0x94. The number is now the
// tick's, and between ticks (with steady_lights, always) the two flags are off.
constexpr uint32_t kLamps = 0xFDDA0, kLampList = 0x509B7C, kMostLamps = 40;
constexpr uint32_t kLampFlags = 0x66;
constexpr uint8_t kLampRandom = 0xC0;
thread_local std::array<std::pair<uint32_t, uint8_t>, kMostLamps> t_lamps;
thread_local uint32_t t_lamp_count = 0;

// The frame's number, set to the tick's for a call.
thread_local bool t_frames_set = false;
thread_local uint32_t t_frames = 0;
void frames_begin(const rt::Mem& m) {
    t_frames = rt::ld32(m, kFrames, 0);
    t_frames_set = true;
    rt::st32(m, kFrames, ticks(m).count, 0);
}
void frames_end(const rt::Mem& m) {
    if (std::exchange(t_frames_set, false)) rt::st32(m, kFrames, t_frames, 0);
}

void lamps_begin(const rt::Mem& m, bool steady) {
    t_lamp_count = 0;
    if (!steady && ticks(m).due) return frames_begin(m);
    for (uint32_t i = 0; i < kMostLamps; ++i) {
        const uint32_t lamp = rt::ld32(m, kLampList + 4 * i, 0);
        if (!lamp) continue;
        const uint8_t flags = rt::ld8(m, lamp + kLampFlags, 0);
        if (!(flags & kLampRandom)) continue;
        rt::st8(m, lamp + kLampFlags, uint8_t(flags & ~kLampRandom), 0);
        t_lamps[t_lamp_count++] = {lamp, uint8_t(flags & kLampRandom)};
    }
}

void lamps_end(const rt::Mem& m) {
    frames_end(m);
    for (uint32_t i = 0; i < std::exchange(t_lamp_count, 0); ++i) {
        const uint32_t flags = t_lamps[i].first + kLampFlags;
        rt::st8(m, flags, uint8_t(rt::ld8(m, flags, 0) | t_lamps[i].second), 0);
    }
}

// ---- The sounds of effects' particles as they land

// 0xEE560 plays one if more than 5 frames have gone by since the last
// (0x5462D8 has that one's number): 5 a second at most on the console, 10 at
// 60 frames, 24 at 144. It is given the tick's number instead.
constexpr uint32_t kLandingSound = 0xEE560;

// ---- The first step

// 0x19B40 (eax the character's body) plays a step's sound as its walk's
// animation comes to a footfall. From standing the walk starts in its slowest
// gear and changes to the fast one, from its beginning, once the body is quick
// enough (0x915D0). On the console that comes before the slow one's first
// footfall; in shorter steps after it, and two steps sounded 0.07 to 0.08 s
// apart, the second cutting off the first. The second is now left out: with 0
// for the ground's kind 0x1A020 names no sound. The player's alone, who has
// those gears and never steps that fast; a ghoul that scurries may.
constexpr uint32_t kFootstep = 0x19B40;
constexpr uint32_t kGround = 0x874, kGroundSet = 0x880, kGroundGiven = 0x87E;  // 0x87E's counts if 0x880 isn't 0
constexpr uint32_t kActor = 8, kPlayers = 0x511B40, kPlayerNode = 0x93C;  // (as in play_tools.cpp)
constexpr double kStepsApart = 0.1;
struct Footstep {
    uint32_t body = 0;
    double time = 0;
};
thread_local Footstep t_footstep;                   // the player's last
thread_local uint32_t t_ground = 0;                 // where the ground's kind was taken away, 0 if it wasn't
thread_local uint8_t t_ground_kind = 0;

void footstep_begin(const rt::Mem& m, uint32_t body) {
    t_ground = 0;
    const uint32_t player = rt::ld32(m, kPlayers, 0);
    if (!player || rt::ld32(m, body + kActor, 0) != player - kPlayerNode) return;
    const Ticks& t = ticks(m);
    const double now = double(t.count) * double(kConsoleStep) + double(t.time);
    const float step = ldf(m, kTimeStep);
    const double since = now - t_footstep.time;
    if (t_footstep.body == body && step >= 0 && step < 0.033f && since >= 0 && since < kStepsApart) {
        t_ground = body + (rt::ld16(m, body + kGroundSet, 0) ? kGroundGiven : kGround);
        t_ground_kind = rt::ld8(m, t_ground, 0);
        return rt::st8(m, t_ground, 0, 0);
    }
    t_footstep = {body, now};
}

void footstep_end(const rt::Mem& m) {
    if (const uint32_t at = std::exchange(t_ground, 0)) rt::st8(m, at, t_ground_kind, 0);
}

// ---- The shimmer

// 0x11E7F0 adds 0.002 a frame to the offsets of the noise that bends the
// picture seen through a level's shimmering surfaces, and 0x11B7F0, called
// next, puts them into the vertices. (Its other caller, as a level loads,
// has them at 0.) What is too much for the step comes off again before.
constexpr uint32_t kShimmer = 0x11B7F0, kShimmerCaller = 0x11E9C9;
constexpr uint32_t kShimmerAcross = 0x510648, kShimmerDown = 0x51064C, kShimmerSpeed = 0x32B314;

void shimmer_begin(const rt::Mem& m, uint32_t esp) {
    const float step = ldf(m, kTimeStep);
    if (!(step >= 0 && step < 0.033f) || rt::ld32(m, esp, 0) != kShimmerCaller) return;
    const float excess = ldf(m, kShimmerSpeed) * (1.0f - step * 30.0f);
    stf(m, kShimmerAcross, ldf(m, kShimmerAcross) - excess);
    stf(m, kShimmerDown, ldf(m, kShimmerDown) - excess);
}

// ---- The health roulette

// 0x1301A0 draws a new number, 10 to 98, every frame while the wheel spins
// (0x433BE8 is 1): too fast to read at 144 frames a second. Between ticks
// the last one stays.
constexpr uint32_t kRoulette = 0x1301A0, kRouletteState = 0x433BE8, kRouletteNumber = 0x433C60;
thread_local bool t_number_kept = false;
thread_local uint32_t t_number = 0;

void roulette_begin(const rt::Mem& m) {
    t_number_kept = !ticks(m).due && rt::ld32(m, kRouletteState, 0) == 1;
    if (t_number_kept) t_number = rt::ld32(m, kRouletteNumber, 0);
}
// (0: the wheel has only now appeared, and has no number to keep.)
void roulette_end(const rt::Mem& m) {
    if (std::exchange(t_number_kept, false) && t_number) rt::st32(m, kRouletteNumber, t_number, 0);
}

}  // namespace

// The hooks are in the USA's layout only (Europe's is the same), as
// game_fixes.cpp's are. They change no register and no flag.
bool time_ui_begin(rt::Context& c, uint32_t fn) {
    const rt::Mem m{c.mem, c.mem_size};
    const bool on = by_time();
    const auto* settings = host::d3d_config().settings;
    const bool steady = settings && settings->steady_lights;
    switch (fn) {
        case kShaking:
            if (settings && settings->hold_to_shake) held_stick(m, c.esi, c.eax);
            if (on) shaking_begin(m, c.esi, c.eax);
            return true;
        case kLevelLight:
            if (steady) steady_light_begin(m);
            else if (on) level_light_begin(m);
            return true;
        case kLamps: if (on || steady) lamps_begin(m, steady); return true;
        case kLandingSound: if (on) frames_begin(m); return true;
        case kFootstep: if (on) footstep_begin(m, c.eax); return true;
        case kShimmer: if (on) shimmer_begin(m, c.esp); return true;
        case kRoulette: if (on) roulette_begin(m); return true;
        default: return false;
    }
}

bool time_ui_end(rt::Context& c, uint32_t fn) {
    const rt::Mem m{c.mem, c.mem_size};
    switch (fn) {
        case kShaking: shaking_end(m); return true;
        case kLamps: lamps_end(m); return true;
        case kLandingSound: frames_end(m); return true;
        case kFootstep: footstep_end(m); return true;
        case kRoulette: roulette_end(m); return true;
        case kLevelLight: {
            const auto* settings = host::d3d_config().settings;
            if (settings && settings->steady_lights) steady_light_end(m);
            return true;
        }
        case kShimmer: return true;
        default: return false;
    }
}

}  // namespace qilin::host
