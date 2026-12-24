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
#include <iterator>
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

// ---- The game's total times

// Four sums in floats, whose steps grow coarse beside a short frame: at 240 a
// second the first two ran 5% fast after an hour, 6% slow from the second on,
// nearly twice as fast after 19 hours and stood still after 29 (at 144 after
// 33), and with them the lamps, the menus' lights and the pictures of moving
// textures. 0x33C80 adds the frame's whole step (0x5096B8) to the first;
// 0x12B1F0, once in a frame of a scene, the step at the game's speed to the
// others, unless all stands still (0x4312DC): to all scenes' time, never set
// back, to the scene's, and to that of its play, which other times are added
// to as well. Kept exactly here, and each cell given the float nearest to it;
// one that holds something else than was given and added is taken as it is.
constexpr uint32_t kTotal = 0x4DEA60, kWholeStep = 0x5096B8;
constexpr uint32_t kSceneTotals[] = {0x4312C8, 0x4312CC, 0x4312D0}, kSceneFrames = 0x4312D8;  // (the last: how often 0x12B1F0 ran)

struct Total {
    double exact = 0;
    float given = 0;
    void take(float v) {
        if (v != given) exact = given = v;
    }
    void add(const rt::Mem& m, uint32_t at, float step) { exact += double(step), given = float(exact), stf(m, at, given); }
};
struct Totals {
    Total all, scene[3];
    float step = 0;  // what the last frame added to the scenes'
    uint32_t frames = 0;
};
thread_local Totals t_totals;

bool totals_kept() {
    const auto* settings = d3d_config().settings;
    return !clock::is_virtual_console() && !(settings && settings->frame_rate == platform::Settings::FrameRate::Original);
}

void totals_begin(const rt::Mem& m) {
    if (!totals_kept()) return;
    Totals& t = t_totals;
    t.all.take(ldf(m, kTotal));
    const uint32_t frames = rt::ld32(m, kSceneFrames, 0);
    const bool once = frames - std::exchange(t.frames, frames) == 1;
    // (Too small a step for the first one's float to move: the scene's own, far younger, tells that there was one.)
    const bool went_on = ldf(m, kSceneTotals[1]) != t.scene[1].given;
    for (size_t k = 0; k < std::size(kSceneTotals); ++k) {
        Total& s = t.scene[k];
        const float now = ldf(m, kSceneTotals[k]);
        if (once && now == s.given + t.step && (now != s.given || (k == 0 && went_on))) s.add(m, kSceneTotals[k], t.step);
        else s.take(now);
    }
    t.step = ldf(m, kTimeStep) * ldf(m, kTimeScale);
}
void totals_end(const rt::Mem& m) {
    if (totals_kept()) t_totals.all.add(m, kTotal, ldf(m, kWholeStep));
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
// (0x5462B0) gains 0.01 at every draw. Nothing sets it back: once round is
// taken off here, as after some hours the float has no room for a short step.
constexpr uint32_t kRipple = 0x5D710, kRipplePhase = 0x5462B0;

thread_local float t_ripple = 0;

void ripple_end(const rt::Mem& m) {
    const float s = frame_steps(m);
    constexpr float kRound = 6.2831853f;
    if (s != 1.0f) stf(m, kRipplePhase, std::fmod(t_ripple + (ldf(m, kRipplePhase) - t_ripple) * s, kRound));
}

// ---- The dust puffed from a character's bones

// 0x76390 ([esp + 4] the effect, [esp + 8] the character) puffs dust at three
// bones and sets a timer (+0xA0) to 0.01 s, less than any console frame: it
// ran out in the next, and every second frame puffed. The effect is over when
// no bone is left (+0x98), so at 60 frames a second it took half as long.
// Between ticks the timer is out of reach, and a tick takes a console frame
// off it.
constexpr uint32_t kDust = 0x76390, kDustTimer = 0xA0, kDustBone = 0x98;

// How fast time goes for a character, 0 while it is frozen.
float own_time(const rt::Mem& m, uint32_t actor) { return ldf(m, actor + 0x930) > 0 ? 0.0f : ldf(m, actor + 0x92C); }

struct Dust {
    uint32_t effect = 0;  // 0 for none
    float timer = 0;      // what it is to have afterwards
};
thread_local Dust t_dust;

void dust_begin(const rt::Mem& m, uint32_t effect, uint32_t actor) {
    t_dust = {};
    if (frame_steps(m) == 1.0f || !rt::ld32(m, effect + kDustBone, 0)) return;
    const float timer = ldf(m, effect + kDustTimer);
    if (!t_tick) {
        t_dust = {effect, timer};
        stf(m, effect + kDustTimer, 1.0f);
    } else if (timer > 0) {
        t_dust = {effect, timer - own_time(m, actor) / 30.0f};
    }
}

void dust_end(const rt::Mem& m) {
    const Dust dust = std::exchange(t_dust, {});
    if (dust.effect) stf(m, dust.effect + kDustTimer, dust.timer);
}

// ---- Things thrown at a target

// 0xCBD90 (ebx the thing) gives a thrown thing the speed (+0x3C) whose arc
// meets the target under its gravity (+0xC30, 0 for one that flies straight),
// and adds one frame's fall to it. In flight (0x1488D0) each frame's fall
// comes before its move. Together the thing is off the arc by one and a half
// frames' fall times the time flown: 12.5 a second low on the console, 6 at 60
// frames a second, 2.6 at 144, so there it flew higher and further. With the
// rest of the console's added at the throw, it passes the same places.
constexpr uint32_t kThrow = 0xCBD90, kThrownFall = 0xC30, kThrownSpeedY = 0x40;

thread_local uint32_t t_thrown_thing = 0;

void throw_end(const rt::Mem& m, uint32_t thing) {
    const float s = frame_steps(m), fall = ldf(m, thing + kThrownFall);
    if (s == 1.0f || fall == 0) return;
    stf(m, thing + kThrownSpeedY, ldf(m, thing + kThrownSpeedY) + 1.5f * fall * own_time(m, thing) * (1.0f - s) / 30.0f);
}

// Its flight (0x1488D0, [esp + 4] the thing) looks for what it meets a radius
// further than the frame's way, and leaves it there: every frame took it that
// radius on as well, some 2 units. On the console that is 60 a second on top
// of the 100 or so of its speed, at 60 frames a second 120 and at 144 almost
// 300. The thing is put back to where s of the radius takes it.
constexpr uint32_t kFlight = 0x1488D0, kThrownLanded = 0xC44, kThrownSpeed = 0x3C, kPlace = 8, kPlaceHolder = 0x88, kMatrixMade = 0x2A8;

struct Flight {
    uint32_t thing = 0;  // 0 for none
    std::array<float, 3> from{};
};
thread_local Flight t_flight;
thread_local std::unordered_map<uint32_t, float> t_flight_radius;  // each thing's, as its last free frame had it

void flight_begin(const rt::Mem& m, uint32_t thing) {
    t_flight = {};
    if (frame_steps(m) == 1.0f || rt::ld32(m, thing + kThrownLanded, 0) || rt::ld32(m, thing + kPlaceHolder, 0)) return;
    t_flight.thing = thing;
    for (uint32_t k = 0; k < 3; ++k) t_flight.from[k] = ldf(m, thing + kPlace + 4 * k);
}

void flight_end(const rt::Mem& m) {
    const auto [thing, from] = std::exchange(t_flight, {});
    if (!thing || rt::ld32(m, thing + kThrownLanded, 0) || rt::ld32(m, thing + kPlaceHolder, 0)) return;
    float length = 0, speed = 0, along = 0;
    std::array<float, 3> way{};
    for (uint32_t k = 0; k < 3; ++k) {
        const float v = ldf(m, thing + kThrownSpeed + 4 * k);
        way[k] = ldf(m, thing + kPlace + 4 * k) - from[k];
        length += way[k] * way[k], speed += v * v, along += way[k] * v;
    }
    length = std::sqrt(length), speed = std::sqrt(speed);
    if (length == 0 || speed == 0) return;
    const float s = frame_steps(m), own = speed * s / 30.0f * own_time(m, thing);
    if (t_flight_radius.size() > 256) t_flight_radius.clear();  // things long gone
    float whole = length;
    if (along > 0.999f * length * speed && length >= own) {
        t_flight_radius[thing] = length - own;
    } else {  // turned aside by a wall: as much of its way as when it flies free
        const auto radius = t_flight_radius.find(thing);
        if (radius == t_flight_radius.end()) return;
        whole = own + radius->second;
    }
    if (!(whole > 0)) return;
    const float share = (own + s * (whole - own)) / whole;
    for (uint32_t k = 0; k < 3; ++k) stf(m, thing + kPlace + 4 * k, from[k] + way[k] * share);
    rt::st32(m, thing + kMatrixMade, 0, 0);
}

// ---- Characters in the air

// In a leap (0x80200, [esp + 4] the movement, +8 its body) and when knocked
// down (0x133E50, eax the body) a character's speed gains the frame's fall
// before it moves by it, so it goes below the arc it leapt on by half a
// frame's fall times the time in the air: 3.3 units a second on the console
// with the usual fall of 200, half that at 60 frames a second. What is missing
// of the console's is added to its place, which then passes the same places.
constexpr uint32_t kLeapFall = 0x80200, kKnockedFall = 0x133E50, kBodyActor = 8, kBodyPlace = 0x18, kActorSpeedY = 0x40;

struct Fall {
    uint32_t body = 0;  // 0 for none
    float speed = 0;
};
thread_local Fall t_fall;

void fall_begin(const rt::Mem& m, uint32_t body) {
    t_fall = {};
    if (frame_steps(m) != 1.0f) t_fall = {body, ldf(m, rt::ld32(m, body + kBodyActor, 0) + kActorSpeedY)};
}

void fall_end(const rt::Mem& m) {
    const auto [body, was] = std::exchange(t_fall, {});
    if (!body) return;
    const uint32_t actor = rt::ld32(m, body + kBodyActor, 0), height = body + kBodyPlace + 4;
    const float gained = ldf(m, actor + kActorSpeedY) - was;
    stf(m, height, ldf(m, height) + gained * own_time(m, actor) * (1.0f - frame_steps(m)) / 60.0f);
}

// ---- The camera brought round

// Where a wall or the way Cooper goes asks for it, the game brings the camera
// round by itself (+0xAC of its controller), at +0xD0 degrees a second (640):
// 0x78630, which 0x78840 calls, sets the camera's goal as far on from where it
// is now as that makes in this frame, 21 degrees on the console. The camera
// goes to its goal at four times the distance a second, so with a goal half as
// far off at 60 frames a second it came round half as fast. The goal is put as
// far ahead as the console's.
constexpr uint32_t kComesRound = 0xAC, kRoundSpeed = 0xD0;

struct Round {
    uint32_t controller = 0;  // 0 for none
    uint32_t speed = 0;
};
thread_local Round t_round;

}  // namespace

void camera_round_begin(const rt::Mem& m, uint32_t controller) {
    t_round = {};
    const float s = frame_steps(m);
    if (s == 1.0f || !controller || !rt::ld32(m, controller + kComesRound, 0)) return;
    t_round = {controller, rt::ld32(m, controller + kRoundSpeed, 0)};
    stf(m, controller + kRoundSpeed, std::bit_cast<float>(t_round.speed) / s);
}

void camera_round_end(const rt::Mem& m) {
    const auto [controller, speed] = std::exchange(t_round, {});
    if (controller) rt::st32(m, controller + kRoundSpeed, speed, 0);
}

// ---- The blunderbuss's shots

// While the trigger is held, one plan (0x9FA80 its step, [esp + 4] the plan)
// fires them all. Aiming (+0x18 is 1) it shoots and goes over to the recoil
// (2) in the same frame; the first frame that finds the recoil's animation at
// its end goes back to aiming, and the next one shoots. The animation takes
// about 0.42 s, so the console finds its end at the 13th frame and shoots at
// the 14th, 0.467 s; at higher rates less is lost over both waits (0.425 s at
// 240). The end is kept from the plan, as if the animation still ran, until
// the shot falls where whole console frames would have it. With nothing left
// to aim at the plan ends there instead, and isn't held.
constexpr uint32_t kGunPlan = 0x9FA80, kPlanBody = 8, kPlanPhase = 0x18, kPlanSingle = 0x1C;
constexpr uint32_t kRecoil = 2;  // the phase
// The actor's animation, by way of +0x50, +0x58 and 0: how far it is (of 1),
// its speed, and whether it stops at its end (1).
constexpr uint32_t kAnimAt = 0x14, kAnimSpeed = 0x1C, kAnimOnce = 0x2A;

struct Recoil {
    uint32_t plan = 0;  // 0 for none
    float frames = 0;   // the console's since the shot
    float next = 0;     // the same at which the next is due, 0 while the animation runs
};
thread_local Recoil t_recoil;
thread_local uint32_t t_gun_plan = 0;     // the plan being gone through
thread_local uint32_t t_recoil_anim = 0;  // the animation whose end is kept from it

// Whom the actor aims at (0x28C50): the entry of kind 3 in its list.
uint32_t aimed_at(const rt::Mem& m, uint32_t actor) {
    const uint32_t control = rt::ld32(m, actor + 0x958, 0);
    uint32_t entry = control ? rt::ld32(m, control + 0x28, 0) : 0;
    while (entry && rt::ld16(m, entry + 8, 0) != 3) entry = rt::ld32(m, entry + 4, 0);
    return entry ? rt::ld32(m, entry + 0x20, 0) : 0;
}

void gun_plan_begin(const rt::Mem& m, uint32_t plan) {
    t_gun_plan = plan;
    t_recoil_anim = 0;
    if (rt::ld32(m, plan + kPlanPhase, 0) != kRecoil) t_recoil = {};  // (a new plan may have an old one's place)
    const float s = frame_steps(m);
    if (s == 1.0f || t_recoil.plan != plan) return;
    const uint32_t actor = rt::ld32(m, rt::ld32(m, plan + kPlanBody, 0) + 8, 0);
    uint32_t anim = rt::ld32(m, actor + 0x50, 0);
    if (!anim || !(anim = rt::ld32(m, rt::ld32(m, anim + 0x58, 0), 0)) || rt::ld8(m, anim + kAnimOnce, 0) != 1) return;
    const float at = ldf(m, anim + kAnimAt);
    if (ldf(m, anim + kAnimSpeed) < 0 ? at > 0 : at < 1) return;
    if (t_recoil.next == 0) t_recoil.next = std::ceil(t_recoil.frames - 0.01f) + 1.0f;
    // Found now, the end has the shot in the next frame.
    if (t_recoil.frames + s >= t_recoil.next - 0.01f || !aimed_at(m, actor)) return;
    t_recoil_anim = anim;
    rt::st8(m, anim + kAnimOnce, 0, 0);
}

void gun_plan_end(const rt::Mem& m) {
    if (const uint32_t anim = std::exchange(t_recoil_anim, 0)) rt::st8(m, anim + kAnimOnce, 1, 0);
    const uint32_t plan = std::exchange(t_gun_plan, 0);
    if (t_recoil.plan != plan && rt::ld32(m, plan + kPlanPhase, 0) == kRecoil && rt::ld32(m, plan + kPlanSingle, 0) == 1)
        t_recoil = {plan, 0, 0};
}

// ---- The right stick let go with a gun in hand

// 0x7D5A0 (eax the stick's state: +0x14 how far it was pushed the frame
// before, +0x1C 1 in the first 0.2 s of a push, then 3) takes the stick for let
// go, and strikes with the gun, if it fell by more than 0.05 since the frame
// before; held on for the 0.2 s it shoots. In a shorter frame it falls by less,
// and one let go within 0.08 s went unnoticed at 240 until the 0.2 s were over
// and it shot instead. It is compared with the last tick's as well.
constexpr uint32_t kGunStick = 0x7D5A0, kStickWas = 0x14, kStickPhase = 0x1C;

thread_local uint32_t t_gun_stick = 0;   // the state being gone through
thread_local uint32_t t_stick = 0;       // the state, 0 while it isn't in that phase
thread_local float t_stick_at_tick = 0;  // how far it was pushed

void gun_stick_begin(const rt::Mem& m, uint32_t stick) {
    const bool pushed = rt::ld32(m, stick + kStickPhase, 0) == 1;
    if (pushed && t_stick == stick && frame_steps(m) != 1.0f)
        stf(m, stick + kStickWas, std::max(ldf(m, stick + kStickWas), t_stick_at_tick));
    if (!pushed) t_stick = 0;
    t_gun_stick = stick;
}

void gun_stick_end(const rt::Mem& m) {
    const uint32_t stick = std::exchange(t_gun_stick, 0);
    if (rt::ld32(m, stick + kStickPhase, 0) != 1) {
        t_stick = 0;
    } else if (t_tick || t_stick != stick) {
        t_stick = stick;
        t_stick_at_tick = ldf(m, stick + kStickWas);
    }
}

// The hooks are in the USA's layout only, as the shadows' are.
bool time_actors_begin(rt::Context& c, uint32_t fn) {
    const rt::Mem m{c.mem, c.mem_size};
    const auto argument = [&] { return rt::ld32(m, c.esp + 4, 0); };
    switch (fn) {
        case kFrameStart: next_tick(m), t_recoil.frames += frame_steps(m), totals_begin(m); return true;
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
        case kDust: dust_begin(m, argument(), rt::ld32(m, c.esp + 8, 0)); return true;
        case kThrow: t_thrown_thing = c.ebx; return true;
        case kFlight: flight_begin(m, argument()); return true;
        case kLeapFall: fall_begin(m, rt::ld32(m, argument() + 8, 0)); return true;
        case kKnockedFall: fall_begin(m, c.eax); return true;
        case kGunPlan: gun_plan_begin(m, argument()); return true;
        case kGunStick: gun_stick_begin(m, c.eax); return true;
        default: return false;
    }
}

bool time_actors_end(rt::Context& c, uint32_t fn) {
    const rt::Mem m{c.mem, c.mem_size};
    switch (fn) {
        case kFrameStart: totals_end(m); return true;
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
        case kDust: dust_end(m); return true;
        case kThrow: throw_end(m, t_thrown_thing); return true;
        case kFlight: flight_end(m); return true;
        case kLeapFall:
        case kKnockedFall: fall_end(m); return true;
        case kGunPlan: gun_plan_end(m); return true;
        case kGunStick: gun_stick_end(m); return true;
        default: return false;
    }
}

}  // namespace qilin::host
