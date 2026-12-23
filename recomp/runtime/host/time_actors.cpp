// Things the game moves by a fixed amount each frame, not by the time step.
// The console draws 30 frames a second, so each amount is really one per
// 1/30 s: at 60 frames a second these ran twice as fast, at 144 almost five
// times. The hooks here (game.hpp's kTimeActorHooks) run beside the lifted
// originals and make each amount the share of it that belongs to the frame's
// time. For a step of the console's length or longer, and at the original
// frame rate, they change nothing, unless the game is slowed (game_speed,
// comfort.cpp): then what moves by the frame slows as all else does.
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <unordered_map>
#include <utility>
#include <vector>

#include "clock.hpp"
#include "host.hpp"
#include "settings.hpp"

namespace qilin::host {
namespace {

constexpr uint32_t kTimeStep = 0x5096C0, kTimeScale = 0x4312C4;

float ldf(const rt::Mem& m, uint32_t a) { return std::bit_cast<float>(rt::ld32(m, a, 0)); }
void stf(const rt::Mem& m, uint32_t a, float v) { rt::st32(m, a, std::bit_cast<uint32_t>(v), 0); }

// The frame's time step in the console's (a thirtieth of a second), at the
// speed the game goes: 1 where nothing is to be changed. Never quite zero,
// which speeds are divided by.
float frame_steps(const rt::Mem& m) {
    if (clock::is_virtual_console()) return 1.0f;
    const float step = ldf(m, kTimeStep), speed = ldf(m, kTimeScale);
    if (speed > 0 && speed < 1) return step >= 0 ? std::clamp(step * 30.0f * speed, 0.001f, 1.0f) : 1.0f;
    const auto* settings = d3d_config().settings;
    if (settings && settings->frame_rate == platform::Settings::FrameRate::Original) return 1.0f;
    return step >= 0 && step < 0.033f ? std::max(step * 30.0f, 0.001f) : 1.0f;
}

// What can't be done in part (a sign turned over, a chance rolled) is done on
// 30 of a second's frames, the ticks. 0x33C80 runs once a frame, before
// anything that asks.
constexpr uint32_t kFrameStart = 0x33C80;

thread_local float t_tick_phase = 0;
thread_local bool t_tick = true;

void next_tick(const rt::Mem& m) {
    t_tick_phase += frame_steps(m);
    t_tick = t_tick_phase >= 0.9999f;  // (30 steps of 1/60 don't add up to exactly 15)
    if (t_tick) t_tick_phase = std::max(t_tick_phase - 1.0f, 0.0f);
}

// ---- The camera's shakes

// 0x48F90 turns each shake's offset (+0x30, how far) to the other side
// (+0x34, the sign) every frame, and once its time is up shrinks it by a
// factor every second one (+0x83 says which). Between ticks the sign and
// +0x83 are put back, with +0x83 clear meanwhile so that nothing shrinks. The
// shake's own time runs on in every frame.
constexpr uint32_t kShakes = 0x48F90, kFirstShake = 0x4E1738;

struct Shake {
    uint32_t at = 0, sign = 0;
    uint8_t second = 0;
};
thread_local std::vector<Shake> t_shakes;

void shakes_begin(const rt::Mem& m) {
    t_shakes.clear();
    if (t_tick) return;
    for (uint32_t at = rt::ld32(m, kFirstShake, 0); at; at = rt::ld32(m, at + 4, 0)) {
        const uint8_t state = rt::ld8(m, at + 0x80, 0);
        if (state != 2 && state != 3) continue;  // (1: new, its first side is chosen in this frame)
        t_shakes.push_back({at, rt::ld32(m, at + 0x34, 0), rt::ld8(m, at + 0x83, 0)});
        rt::st8(m, at + 0x83, 0, 0);
    }
}

void shakes_end(const rt::Mem& m) {
    if (t_shakes.empty()) return;
    // The list as it is now: one that has ended is gone from it.
    for (uint32_t at = rt::ld32(m, kFirstShake, 0); at; at = rt::ld32(m, at + 4, 0)) {
        const auto was = std::ranges::find(t_shakes, at, &Shake::at);
        if (was == t_shakes.end()) continue;
        rt::st32(m, at + 0x34, was->sign, 0);
        rt::st8(m, at + 0x83, was->second, 0);
    }
    t_shakes.clear();
}

// ---- The pieces of broken things

// 0x3FB80 ([esp + 4] the thing) moves each piece by its speed (+0), takes
// 0.05 off the speed's height and leaves 0.95 of its spin (+0xC), all once a
// frame. Of a console frame's share s the piece moves s times its speed, and
// s(1 - s)/2 of the 0.05 on top: the places a piece passes at 1/30 s are then
// the console's exactly, whatever steps led there.
constexpr uint32_t kPieces = 0x3FB80, kPieceSize = 0xB0;
constexpr uint32_t kPieceLive = 0x8C, kPieceAge = 0xA8;
constexpr float kPieceFall = 0.05f, kSpinKept = 0.95f;
constexpr float kPieceRests = 0.1f, kPieceLife = 6.0f;  // it stops when slower than this after a bounce, or this old

struct Piece {
    uint32_t at = 0, live = 0;
    std::array<uint32_t, 6> was{};   // its speed and spin
    std::array<uint32_t, 6> given{};
};
thread_local std::vector<Piece> t_pieces;
thread_local float t_piece_steps = 1;

void pieces_begin(const rt::Mem& m, uint32_t thing) {
    t_pieces.clear();
    const float s = t_piece_steps = frame_steps(m);
    const uint32_t pieces = rt::ld32(m, thing + 0x2A4, 0);
    uint32_t model = rt::ld32(m, thing + 0x204, 0);
    if (s == 1.0f || !pieces || !model || !(model = rt::ld32(m, model, 0))) return;
    model = rt::ld32(m, rt::ld32(m, model + 0x10, 0) + 0x10, 0);
    uint32_t count = 0;
    for (uint32_t group = 0; group < rt::ld8(m, model, 0); ++group) count += rt::ld8(m, model + 0x16 + 0xC * group, 0);
    const float spin = std::pow(kSpinKept, s - 1.0f);  // times the original's own 0.95
    for (uint32_t i = 0; i < count; ++i) {
        Piece p;
        p.at = pieces + kPieceSize * i;
        p.live = rt::ld32(m, p.at + kPieceLive, 0);
        if (!p.live) continue;
        for (uint32_t k = 0; k < 6; ++k) {
            p.was[k] = rt::ld32(m, p.at + 4 * k, 0);
            float v = std::bit_cast<float>(p.was[k]) * (k < 3 ? s : spin);
            if (k == 1) v += kPieceFall * s * (1.0f - s) / 2;
            stf(m, p.at + 4 * k, v);
            p.given[k] = std::bit_cast<uint32_t>(v);
        }
        t_pieces.push_back(p);
    }
}

void pieces_end(const rt::Mem& m) {
    const float s = t_piece_steps;
    for (const Piece& p : t_pieces) {
        std::array<uint32_t, 3> now{};
        for (uint32_t k = 0; k < 3; ++k) now[k] = rt::ld32(m, p.at + 4 * k, 0);
        if (std::equal(now.begin(), now.end(), p.given.begin())) {
            // Not moved: its time was up, or the original left it out (it
            // skips one when another of its group goes).
            for (uint32_t k = 0; k < 6; ++k) rt::st32(m, p.at + 4 * k, p.was[k], 0);
        } else if (now[0] == p.given[0] && now[2] == p.given[2] && std::bit_cast<float>(now[1]) < std::bit_cast<float>(p.given[1])) {
            rt::st32(m, p.at, p.was[0], 0), rt::st32(m, p.at + 8, p.was[2], 0);
            stf(m, p.at + 4, std::bit_cast<float>(p.was[1]) - kPieceFall * s);
        } else {
            // Bounced: the speed is what the wall or the floor left of the
            // one given. The original's test for rest saw it that much slower.
            float speed2 = 0;
            for (uint32_t k = 0; k < 3; ++k) {
                const float v = std::bit_cast<float>(now[k]) / s;
                stf(m, p.at + 4 * k, v);
                speed2 += v * v;
            }
            if (!rt::ld32(m, p.at + kPieceLive, 0) && speed2 >= kPieceRests * kPieceRests && ldf(m, p.at + kPieceAge) <= kPieceLife)
                rt::st32(m, p.at + kPieceLive, p.live, 0);
        }
    }
    t_pieces.clear();
}

// ---- The bits of a room's scenery that are thrown off

// Their points move as a cloth's do: a step carries on the last one's way,
// less a damping (+0x1C). 0x44A90 (eax a speed, edx which bit) throws one, by
// its speed times 60 times the step, a sixtieth of a second at most: that is
// all of the speed in a console frame, and also in one of half the length.
// 0x446A0 then moves them each frame, one step (0x10CFE0) each, and stops
// those that hardly moved (after a second) or that are four seconds old.
constexpr uint32_t kThrowBit = 0x44A90, kMoveBits = 0x446A0, kStepBit = 0x10CFE0;
constexpr uint32_t kRoom = 0x511B20, kBitSize = 0x1E0, kBitAge = 0x1D0, kBitLive = 0x1D5;
constexpr float kBitRests = 0.0003f, kBitRestsFrom = 1.0f, kBitLife = 4.0f;

struct Thrown {
    uint32_t speed = 0;  // the speed's address, 0 for none
    std::array<uint32_t, 3> was{};
};
thread_local Thrown t_thrown;
struct BitDamping {
    uint32_t bit = 0, damping = 0;
};
thread_local BitDamping t_bit_damping;
struct BitAge {
    uint32_t bit = 0;
    float age = 0;
};
thread_local std::vector<BitAge> t_bit_ages;
thread_local std::unordered_map<uint32_t, float> t_bit_steps;  // each bit's last step, in the console's

void throw_bit_begin(const rt::Mem& m, uint32_t speed, uint32_t which) {
    t_thrown = {};
    const float s = frame_steps(m);
    if (t_bit_steps.size() > 1024) t_bit_steps.clear();  // bits long gone
    t_bit_steps[rt::ld32(m, rt::ld32(m, kRoom, 0) + 0x1C, 0) + kBitSize * which] = s;
    const float took = std::min(ldf(m, kTimeStep) * ldf(m, kTimeScale), 1.0f / 60.0f);
    if (s == 1.0f || !(took > 0)) return;
    const float share = s / 60.0f / took;
    t_thrown.speed = speed;
    for (uint32_t k = 0; k < 3; ++k) {
        t_thrown.was[k] = rt::ld32(m, speed + 4 * k, 0);
        stf(m, speed + 4 * k, std::bit_cast<float>(t_thrown.was[k]) * share);
    }
}

void throw_bit_end(const rt::Mem& m) {
    if (t_thrown.speed)
        for (uint32_t k = 0; k < 3; ++k) rt::st32(m, t_thrown.speed + 4 * k, t_thrown.was[k], 0);
    t_thrown = {};
}

// What a step keeps of the last one's way, for this step's length and the
// last one's (as game_fixes.cpp's move_cloth_begin).
void step_bit_begin(const rt::Mem& m, uint32_t bit) {
    t_bit_damping = {};
    const float s = frame_steps(m);
    const auto [last, first] = t_bit_steps.try_emplace(bit, s);
    const float before = std::exchange(last->second, s);
    if (before == 1.0f && s == 1.0f) return;
    const uint32_t damping = rt::ld32(m, bit + 0x1C, 0);
    t_bit_damping = {bit, damping};
    const float kept = std::pow(std::max(0.0f, 1.0f - std::bit_cast<float>(damping)), s);
    stf(m, bit + 0x1C, 1.0f - kept * std::min(s / before, 8.0f));
}

void step_bit_end(const rt::Mem& m) {
    if (t_bit_damping.bit) rt::st32(m, t_bit_damping.bit + 0x1C, t_bit_damping.damping, 0);
    t_bit_damping = {};
}

// The original's test for rest is of the way moved in a frame, which a
// shorter one passes while the bit still flies. It sees every bit as just
// thrown, too young to stop, and the test is made here after it.
void move_bits_begin(const rt::Mem& m) {
    t_bit_ages.clear();
    if (frame_steps(m) == 1.0f) return;
    const uint32_t room = rt::ld32(m, kRoom, 0), scenery = rt::ld32(m, room - 0x730, 0);
    if (!scenery) return;
    const uint32_t model = rt::ld32(m, rt::ld32(m, scenery, 0) + 0x10, 0);
    if (rt::ld32(m, model + 0x2C, 0)) return;  // these play an animation instead, by time
    const uint32_t count = rt::ld8(m, rt::ld32(m, model + 0x10, 0) + 1, 0), bits = rt::ld32(m, room + 0x1C, 0);
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t bit = bits + kBitSize * i;
        if (!rt::ld8(m, bit + kBitLive, 0)) continue;
        t_bit_ages.push_back({bit, ldf(m, bit + kBitAge)});
        stf(m, bit + kBitAge, 0.0f);
    }
}

void move_bits_end(const rt::Mem& m) {
    const float s = t_bit_ages.empty() ? 1.0f : frame_steps(m);
    for (const auto& [bit, before] : t_bit_ages) {
        const float age = before + ldf(m, bit + kBitAge);
        stf(m, bit + kBitAge, age);
        if (age <= kBitRestsFrom) continue;
        const uint32_t count = rt::ld32(m, bit, 0), points = rt::ld32(m, bit + 4, 0);
        float moved = 0;
        for (uint32_t i = 0; i < count; ++i)
            for (uint32_t k = 0; k < 3; ++k) {
                const float by = ldf(m, points + 0x30 * i + 4 * k) - ldf(m, points + 0x30 * i + 0xC + 4 * k);
                moved += by * by;
            }
        if (age > kBitLife || moved < kBitRests * s * s) rt::st8(m, bit + kBitLive, 0, 0);
    }
    t_bit_ages.clear();
}

// ---- The keys

// The ghouly key (0x6EA00, [esp + 4] the key) turns 0.06 and rises 0.2 a
// frame while its life runs by time, so it went as many times too high.
constexpr uint32_t kGhoulyKey = 0x6EA00;
constexpr float kKeyTurn = 0.06f, kKeyRise = 0.2f;

struct Key {
    uint32_t key = 0;
    float over = 0;  // the share of a console frame it moves too much
};
thread_local Key t_key;

void ghouly_key_begin(const rt::Mem& m, uint32_t key) { t_key = {key, 1.0f - frame_steps(m)}; }

void ghouly_key_end(const rt::Mem& m) {
    const auto [key, over] = std::exchange(t_key, {});
    if (over == 0) return;
    stf(m, key + 0x18, ldf(m, key + 0x18) - kKeyTurn * over);
    const float down = kKeyRise * over;
    if (const uint32_t holder = rt::ld32(m, key + 0x88, 0)) {
        // Its place is in its holder's space: down there, by the matrix 0x41730 uses.
        for (uint32_t k = 0; k < 3; ++k) stf(m, key + 8 + 4 * k, ldf(m, key + 8 + 4 * k) - ldf(m, holder + 0x40 + 0x10 * k) * down);
    } else {
        stf(m, key + 0xC, ldf(m, key + 0xC) - down);
    }
}

// The key that breaks (0x6CFD0, [esp + 4] the key) turns by +0xA5C a frame,
// which then loses 0.008 of itself. It is given the turn those shrinking
// ones add up to over the frame's time.
constexpr uint32_t kBreakKey = 0x6CFD0, kBreakKeyTurn = 0xA5C;
constexpr float kTurnKept = 0.992f;

struct BreakKey {
    uint32_t key = 0, was = 0, given = 0;
    float kept = 1;
};
thread_local BreakKey t_break_key;

void break_key_begin(const rt::Mem& m, uint32_t key) {
    t_break_key = {};
    const float s = frame_steps(m);
    // (It turns while it has a model and time left; without, it is deleted here.)
    if (s == 1.0f || !rt::ld32(m, key + 0x9C0, 0) || !(ldf(m, key + 0x9F4) > 0)) return;
    const float turn = ldf(m, key + kBreakKeyTurn), kept = std::pow(kTurnKept, s);
    const float given = turn * (1.0f - kept) / (1.0f - kTurnKept);
    t_break_key = {key, std::bit_cast<uint32_t>(turn), std::bit_cast<uint32_t>(given), kept};
    stf(m, key + kBreakKeyTurn, given);
}

void break_key_end(const rt::Mem& m) {
    const BreakKey k = std::exchange(t_break_key, {});
    if (!k.key) return;
    const bool turned = rt::ld32(m, k.key + kBreakKeyTurn, 0) != k.given;
    stf(m, k.key + kBreakKeyTurn, std::bit_cast<float>(k.was) * (turned ? k.kept : 1.0f));
}

// ---- Chances rolled each frame

// An electric effect (0x76720, [esp + 4]) gives each of its sparks (8 bytes
// each from +0xA0, +0x9C of them) another picture (+4) four times in ten.
constexpr uint32_t kElectric = 0x76720;

struct Electric {
    uint32_t sparks = 0;
    std::vector<uint32_t> pictures;
};
thread_local Electric t_electric;

void electric_begin(const rt::Mem& m, uint32_t effect) {
    Electric& e = t_electric;
    e.pictures.clear();
    if (t_tick) return;
    e.sparks = rt::ld32(m, effect + 0xA0, 0);
    const uint32_t count = rt::ld32(m, effect + 0x9C, 0);
    for (uint32_t i = 0; i < count; ++i) e.pictures.push_back(rt::ld32(m, e.sparks + 8 * i + 4, 0));
}

void electric_end(const rt::Mem& m) {
    Electric& e = t_electric;
    for (uint32_t i = 0; i < e.pictures.size(); ++i) rt::st32(m, e.sparks + 8 * i + 4, e.pictures[i], 0);
    e.pictures.clear();
}

// The portrait beside a text (0x57450) starts its short animation, a blink,
// one time in a hundred: 0x4E60B8 becomes 1, and 0x4E60BC its time.
constexpr uint32_t kPortrait = 0x57450, kPortraitState = 0x4E60B8, kPortraitTime = 0x4E60BC;

thread_local bool t_portrait_still = false;
thread_local uint32_t t_portrait_time = 0;

void portrait_begin(const rt::Mem& m) {
    t_portrait_still = !t_tick && rt::ld32(m, kPortraitState, 0) == 0;
    t_portrait_time = rt::ld32(m, kPortraitTime, 0);
}

void portrait_end(const rt::Mem& m) {
    if (!std::exchange(t_portrait_still, false)) return;
    rt::st32(m, kPortraitState, 0, 0);
    rt::st32(m, kPortraitTime, t_portrait_time, 0);
}

// ---- The ripple in a cloth's texture

// 0x5D710 draws a cloth whose texture ripples, by a sine whose phase
// (0x5462B0) gains 0.01 at every draw.
constexpr uint32_t kRipple = 0x5D710, kRipplePhase = 0x5462B0;

thread_local float t_ripple = 0;

void ripple_end(const rt::Mem& m) {
    const float s = frame_steps(m);
    if (s != 1.0f) stf(m, kRipplePhase, t_ripple + (ldf(m, kRipplePhase) - t_ripple) * s);
}

}  // namespace

// The hooks are in the USA's layout only, as the shadows' are.
bool time_actors_begin(rt::Context& c, uint32_t fn) {
    const rt::Mem m{c.mem, c.mem_size};
    const auto argument = [&] { return rt::ld32(m, c.esp + 4, 0); };
    switch (fn) {
        case kFrameStart: next_tick(m); return true;
        case kShakes: shakes_begin(m); return true;
        case kPieces: pieces_begin(m, argument()); return true;
        case kThrowBit: throw_bit_begin(m, c.eax, c.edx); return true;
        case kMoveBits: move_bits_begin(m); return true;
        case kStepBit: step_bit_begin(m, argument()); return true;
        case kGhoulyKey: ghouly_key_begin(m, argument()); return true;
        case kBreakKey: break_key_begin(m, argument()); return true;
        case kElectric: electric_begin(m, argument()); return true;
        case kPortrait: portrait_begin(m); return true;
        case kRipple: t_ripple = ldf(m, kRipplePhase); return true;
        default: return false;
    }
}

bool time_actors_end(rt::Context& c, uint32_t fn) {
    const rt::Mem m{c.mem, c.mem_size};
    switch (fn) {
        case kFrameStart: return true;
        case kShakes: shakes_end(m), photo_moment_done(m); return true;
        case kPieces: pieces_end(m); return true;
        case kThrowBit: throw_bit_end(m); return true;
        case kMoveBits: move_bits_end(m); return true;
        case kStepBit: step_bit_end(m); return true;
        case kGhoulyKey: ghouly_key_end(m); return true;
        case kBreakKey: break_key_end(m); return true;
        case kElectric: electric_end(m); return true;
        case kPortrait: portrait_end(m); return true;
        case kRipple: ripple_end(m); return true;
        default: return false;
    }
}

}  // namespace qilin::host
