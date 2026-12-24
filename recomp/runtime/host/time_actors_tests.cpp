// Tests for time_actors.cpp: the lifted functions' arithmetic stood in for,
// on made-up memory, at the console's step and at shorter ones. No game files.
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>
#include <utility>

#include "host.hpp"
#include "settings.hpp"

using namespace qilin;

namespace {
int failures = 0;
#define CHECK(cond)                                                                      \
    do {                                                                                 \
        if (!(cond)) {                                                                   \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                  \
        }                                                                                \
    } while (0)

constexpr uint32_t kRam = 0x560000, kStep = 0x5096C0;
std::unique_ptr<uint8_t[]> g_ram;
rt::Context g_c{};

rt::Mem mem() { return {g_c.mem, g_c.mem_size}; }
void put(uint32_t a, float v) { rt::st32(mem(), a, std::bit_cast<uint32_t>(v), 0); }
float get(uint32_t a) { return std::bit_cast<float>(rt::ld32(mem(), a, 0)); }
void add(uint32_t a, float v) { put(a, get(a) + v); }
bool near(float a, float b, float by) { return std::abs(a - b) <= by; }

void clear() {
    std::fill_n(g_ram.get(), kRam, uint8_t(0));
    g_c = {};
    g_c.mem = g_ram.get();
    g_c.mem_size = kRam;
    g_c.esp = 0x8000;
    put(0x4312C4, 1.0f);  // the game's time at its usual pace
}

// A hooked function, `original` standing in for the lifted code.
void run(uint32_t fn, const std::function<void()>& original) {
    CHECK(host::time_actors_begin(g_c, fn));
    original();
    CHECK(host::time_actors_end(g_c, fn));
}

// Frames of a second's 1/rate each, `rate` a multiple of 30.
void frames(int count, int rate, const std::function<void()>& frame) {
    put(kStep, 1.0f / float(rate));
    for (int i = 0; i < count; ++i) {
        run(0x33C80, [] {});
        frame();
    }
}

constexpr uint32_t kThing = 0x10000;

void test_shakes(int rate) {
    clear();
    rt::st32(mem(), 0x4E1738, kThing, 0);
    rt::st8(mem(), kThing + 0x80, 2, 0);
    put(kThing + 0x30, 1.0f), put(kThing + 0x34, 1.0f);
    int turns = 0;
    frames(rate, rate, [&] {
        const float side = get(kThing + 0x34);
        run(0x48F90, [] {  // its time is up: each second frame a factor
            const uint8_t second = rt::ld8(mem(), kThing + 0x83, 0);
            if (second) put(kThing + 0x30, get(kThing + 0x30) * 0.9f);
            put(kThing + 0x34, -get(kThing + 0x34));
            rt::st8(mem(), kThing + 0x83, second ^ 1, 0);
        });
        turns += get(kThing + 0x34) != side;
    });
    CHECK(std::abs(turns - 30) <= 1);
    CHECK(near(get(kThing + 0x30), std::pow(0.9f, 15.0f), 0.03f));
    // One that ends between ticks isn't written to.
    frames(2, 60, [] {
        run(0x48F90, [] {
            rt::st32(mem(), 0x4E1738, 0, 0);
            put(kThing + 0x34, 7.0f);
        });
        CHECK(get(kThing + 0x34) == 7.0f);
        rt::st32(mem(), 0x4E1738, kThing, 0);
    });
}

// A broken thing of two pieces, its model's list at 0x11000.
constexpr uint32_t kPieces = 0x12000, kPiece = 0xB0;
void broken_thing() {
    clear();
    const rt::Mem m = mem();
    rt::st32(m, g_c.esp + 4, kThing, 0);
    rt::st32(m, kThing + 0x2A4, kPieces, 0);
    rt::st32(m, kThing + 0x204, 0x11000, 0);
    rt::st32(m, 0x11000, 0x11100, 0);
    rt::st32(m, 0x11110, 0x11200, 0);
    rt::st32(m, 0x11210, 0x11300, 0);
    rt::st8(m, 0x11300, 2, 0);  // two groups of one
    rt::st8(m, 0x11316, 1, 0), rt::st8(m, 0x11322, 1, 0);
    for (const uint32_t p : {kPieces, kPieces + kPiece}) {
        rt::st32(m, p + 0x8C, 1, 0);
        put(p, 0.5f), put(p + 4, 0.7f), put(p + 8, -0.3f), put(p + 0xC, 1.0f);
    }
}
void fly(uint32_t p) {
    for (uint32_t k = 0; k < 3; ++k) add(p + 0x30 + 4 * k, get(p + 4 * k));
    add(p + 4, -0.05f);
    for (uint32_t k = 3; k < 6; ++k) put(p + 4 * k, get(p + 4 * k) * 0.95f);
}

void test_pieces(int rate) {
    broken_thing();
    frames(rate, rate, [] { run(0x3FB80, [] { fly(kPieces); }); });
    // The console's thirty frames: 30 v and 0.05 x 30 x 29 / 2 fallen.
    CHECK(near(get(kPieces + 0x30), 15.0f, 0.01f));
    CHECK(near(get(kPieces + 0x34), 21.0f - 21.75f, 0.01f));
    CHECK(near(get(kPieces + 0x38), -9.0f, 0.01f));
    CHECK(near(get(kPieces + 4), 0.7f - 1.5f, 0.001f));
    CHECK(near(get(kPieces + 0xC), std::pow(0.95f, 30.0f), 0.001f));
    // The other, left out by the original every time, is as it was.
    const uint32_t other = kPieces + kPiece;
    CHECK(get(other) == 0.5f && get(other + 4) == 0.7f && get(other + 8) == -0.3f && get(other + 0xC) == 1.0f);
    // A bounce halves the speed, whatever the frame's length.
    const auto bounce = [](uint32_t live) {
        run(0x3FB80, [&] {
            put(kPieces, get(kPieces) * 0.5f), put(kPieces + 4, get(kPieces + 4) * -0.5f), put(kPieces + 8, get(kPieces + 8) * 0.5f);
            rt::st32(mem(), kPieces + 0x8C, live, 0);
        });
    };
    put(kPieces, 0.4f), put(kPieces + 4, -1.0f), put(kPieces + 8, 0.0f);
    put(kPieces + 0xA8, 4.0f);
    bounce(rate == 30 ? 1 : 0);  // (stopped as too slow, by a speed that is only the frame's share)
    CHECK(near(get(kPieces), 0.2f, 0.001f) && near(get(kPieces + 4), 0.5f, 0.02f));
    CHECK(rt::ld32(mem(), kPieces + 0x8C, 0) == 1);
    put(kPieces, 0.02f), put(kPieces + 4, -0.05f);
    bounce(0);  // too slow by the console's measure too
    CHECK(rt::ld32(mem(), kPieces + 0x8C, 0) == 0);
}

constexpr uint32_t kRoom = 0x20000, kBits = 0x21000, kPoint = 0x22000, kSpeed = 0x23000;
void scenery() {
    clear();
    const rt::Mem m = mem();
    rt::st32(m, 0x511B20, kRoom, 0);
    rt::st32(m, kRoom + 0x1C, kBits, 0);
    rt::st32(m, kRoom - 0x730, 0x24000, 0);
    rt::st32(m, 0x24000, 0x24100, 0);
    rt::st32(m, 0x24110, 0x24200, 0);
    rt::st32(m, 0x24210, 0x24300, 0);
    rt::st8(m, 0x24301, 1, 0);
    rt::st32(m, kBits, 1, 0), rt::st32(m, kBits + 4, kPoint, 0);
    put(kBits + 0x1C, 0.02f);
    rt::st8(m, kBits + 0x1D5, 1, 0);
    rt::st32(m, g_c.esp + 4, kBits, 0);
}
void step_bit() {
    run(0x10CFE0, [] {
        const float at = get(kPoint);
        put(kPoint, at + (at - get(kPoint + 0xC)) * (1.0f - get(kBits + 0x1C)));
        put(kPoint + 0xC, at);
    });
}
void move_bits() {
    run(0x446A0, [] {
        if (!rt::ld8(mem(), kBits + 0x1D5, 0)) return;
        step_bit();
        add(kBits + 0x1D0, get(kStep));
        const float by = get(kPoint) - get(kPoint + 0xC), age = get(kBits + 0x1D0);
        if ((by * by < 0.0003f && age > 1.0f) || age > 4.0f) rt::st8(mem(), kBits + 0x1D5, 0, 0);
    });
}

void throw_at(float speed, int rate) {
    scenery();
    put(kStep, 1.0f / float(rate));
    put(kSpeed, speed);
    g_c.eax = kSpeed, g_c.edx = 0;
    run(0x44A90, [] { put(kPoint + 0xC, get(kPoint) - get(kSpeed) * std::min(get(kStep), 1.0f / 60.0f) * 60.0f); });
    CHECK(get(kSpeed) == speed);
}

float throw_bit(int rate) {
    throw_at(1.0f, rate);
    frames(rate, rate, move_bits);
    CHECK(get(kBits + 0x1C) == 0.02f);
    CHECK(near(get(kBits + 0x1D0), 1.0f, 0.001f));
    return get(kPoint);
}

void test_scenery(int rate) {
    CHECK(near(throw_bit(rate), throw_bit(30), 0.5f));  // some 22 units
    // Still moving by the console's measure: not at rest, until four seconds old.
    for (const float a_second : {0.9f, 0.3f}) {
        throw_at(a_second / 30.0f, rate);
        put(kBits + 0x1C, 0.0f);
        put(kBits + 0x1D0, 1.5f);
        frames(rate, rate, move_bits);
        CHECK(rt::ld8(mem(), kBits + 0x1D5, 0) == (a_second > 0.6f ? 1 : 0));  // (at rest below 0.52 a second)
    }
    throw_at(1.0f, rate);
    put(kBits + 0x1D0, 3.9f);
    frames(rate, rate, move_bits);
    CHECK(rt::ld8(mem(), kBits + 0x1D5, 0) == 0);
}

void test_keys(int rate) {
    clear();
    rt::st32(mem(), g_c.esp + 4, kThing, 0);
    const auto key = [&] { run(0x6EA00, [] { add(kThing + 0x18, 0.06f), add(kThing + 0xC, 0.2f); }); };
    frames(rate, rate, key);
    CHECK(near(get(kThing + 0xC), 6.0f, 0.001f) && near(get(kThing + 0x18), 1.8f, 0.001f));
    // Held by something turned on its side: up is along the holder's x.
    clear();
    rt::st32(mem(), g_c.esp + 4, kThing, 0);
    rt::st32(mem(), kThing + 0x88, 0x11000, 0);
    put(0x11040, 1.0f);
    frames(rate, rate, [] { run(0x6EA00, [] { add(kThing + 0x18, 0.06f), add(kThing + 8, 0.2f); }); });
    CHECK(near(get(kThing + 8), 6.0f, 0.001f) && get(kThing + 0xC) == 0.0f);

    clear();
    rt::st32(mem(), g_c.esp + 4, kThing, 0);
    rt::st32(mem(), kThing + 0x9C0, 1, 0);
    put(kThing + 0x9F4, 5.0f), put(kThing + 0xA5C, 0.1f);
    float turned = 0;
    frames(rate, rate, [&] {
        run(0x6CFD0, [&] {
            turned += get(kThing + 0xA5C);
            put(kThing + 0xA5C, get(kThing + 0xA5C) * 0.992f);
        });
    });
    const float left = std::pow(0.992f, 30.0f);
    CHECK(near(turned, 0.1f * (1.0f - left) / 0.008f, 0.005f) && near(get(kThing + 0xA5C), 0.1f * left, 0.0001f));
    // One the original leaves as it is keeps its turn.
    const float turn = get(kThing + 0xA5C);
    run(0x6CFD0, [] {});
    CHECK(get(kThing + 0xA5C) == turn);
}

void test_chances(int rate) {
    clear();
    rt::st32(mem(), g_c.esp + 4, kThing, 0);
    rt::st32(mem(), kThing + 0xA0, 0x11000, 0);
    rt::st32(mem(), kThing + 0x9C, 2, 0);
    uint32_t rolls = 0, blinks = 0;
    frames(rate, rate, [&] {
        run(0x76720, [] { rt::st32(mem(), 0x1100C, rt::ld32(mem(), 0x1100C, 0) + 1, 0); });
        run(0x57450, [] { rt::st32(mem(), 0x4E60B8, 1, 0), put(0x4E60BC, 0.1f); });
        blinks += rt::ld32(mem(), 0x4E60B8, 0);
        CHECK(get(0x4E60BC) == (rt::ld32(mem(), 0x4E60B8, 0) ? 0.1f : 0.0f));
        rt::st32(mem(), 0x4E60B8, 0, 0), put(0x4E60BC, 0.0f);
    });
    rolls = rt::ld32(mem(), 0x1100C, 0);
    CHECK(rolls >= 29 && rolls <= 31 && blinks == rolls);
    // One already begun runs on in every frame.
    rt::st32(mem(), 0x4E60B8, 1, 0);
    frames(3, rate, [] {
        const float before = get(0x4E60BC);
        run(0x57450, [] { add(0x4E60BC, -0.01f); });
        CHECK(get(0x4E60BC) < before);
    });
}

void test_ripple(int rate) {
    clear();
    frames(rate, rate, [] { run(0x5D710, [] { add(0x5462B0, 0.01f); }); });
    CHECK(near(get(0x5462B0), 0.3f, 0.001f));
    if (rate == 30) return;
    // Hours on it goes as far in a second, whole turns left out.
    put(0x5462B0, 20000.0f);
    frames(rate, rate, [] { run(0x5D710, [] { add(0x5462B0, 0.01f); }); });
    CHECK(near(get(0x5462B0), std::fmod(20000.3f, 6.2831853f), 0.01f));
}

// The game's total times late in a long sitting: a minute more is a minute, where the
// floats alone are off or stand still. Not `kept`: as the original adds them.
void test_totals(int rate, float late, bool kept) {
    clear();
    constexpr uint32_t kTotal = 0x4DEA60, kScenes = 0x4312C8, kScene = 0x4312CC, kPlay = 0x4312D0;
    const float step = 1.0f / float(rate);
    put(kTotal, late), put(kScenes, late), put(kPlay, 100.0f);
    bool still = false;
    float alone = late;
    const auto minute = [&] {
        for (int i = 0; i < 60 * rate; ++i) {
            put(kStep, step), put(0x5096B8, step), alone += step;
            run(0x33C80, [&] { add(kTotal, get(0x5096B8)); });
            const float by = still ? 0.0f : step * get(0x4312C4);
            add(kScenes, by), add(kScene, by);
            if (!still) add(kPlay, by);
            rt::st32(mem(), 0x4312D8, rt::ld32(mem(), 0x4312D8, 0) + 1, 0);
        }
        put(0x5096B8, 0.0f);
        run(0x33C80, [] {});  // (the scenes' are put right at the next frame's start)
    };
    minute();
    if (!kept) {
        CHECK(near(get(kTotal), alone, 0.02f) && near(get(kScenes), alone, 0.02f));
        return;
    }
    CHECK(near(get(kTotal), late + 60, 0.03f) && near(get(kScenes), late + 60, 0.03f));
    CHECK(near(get(kScene), 60, 0.01f) && near(get(kPlay), 160, 0.01f));
    still = true;  // (a hit's standstill)
    minute();
    CHECK(near(get(kTotal), late + 120, 0.04f) && near(get(kScenes), late + 60, 0.03f) && near(get(kPlay), 160, 0.01f));
    // A new scene, and a time added to its play by the game.
    still = false, put(kScene, 0.0f), put(kPlay, 7.0f);
    minute();
    CHECK(near(get(kScenes), late + 120, 0.04f) && near(get(kScene), 60, 0.01f) && near(get(kPlay), 67, 0.01f));
}

// The dust: three bones every second console frame, 45 in a second.
void test_dust(int rate) {
    clear();
    rt::st32(mem(), g_c.esp + 4, kThing, 0), rt::st32(mem(), g_c.esp + 8, 0x20000, 0);
    rt::st32(mem(), kThing + 0x98, 1, 0);
    put(0x20000 + 0x92C, 1.0f);
    int bones = 0;
    frames(rate, rate, [&] {
        run(0x76390, [&] {
            if (get(kThing + 0xA0) > 0) add(kThing + 0xA0, -get(kStep));
            else put(kThing + 0xA0, 0.01f), bones += 3;
        });
    });
    CHECK(bones == 45);
}

// One frame of its flight as the original has it: the fall, the way, and its
// radius (2) on top.
void fly_thrown(float step) {
    add(kThing + 0x40, get(kThing + 0xC30) * step);
    std::array<float, 3> v{get(kThing + 0x3C), get(kThing + 0x40), get(kThing + 0x44)};
    const float speed = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    for (uint32_t k = 0; k < 3; ++k) add(kThing + 8 + 4 * k, v[k] * step + 2.0f * v[k] / speed);
}

// A thing thrown: where the console has it after each of its frames.
void test_throw(int rate) {
    clear();
    g_c.ebx = kThing;
    put(kThing + 0x92C, 1.0f);
    rt::st32(mem(), g_c.esp + 4, kThing, 0);
    // Where the console has it, with the same function at its step.
    put(kThing + 0xC30, -250.0f), put(kThing + 0x3C, 90.0f), put(kThing + 0x40, 40.0f - 250.0f / 30.0f);
    std::array<std::array<float, 2>, 15> console{};
    for (auto& place : console) fly_thrown(1.0f / 30.0f), place = {get(kThing + 8), get(kThing + 0xC)};
    for (uint32_t k = 0; k < 3; ++k) put(kThing + 8 + 4 * k, 0.0f);
    int frame = 0;
    frames(rate / 2, rate, [&] {
        if (!frame) run(0xCBD90, [] { put(kThing + 0x40, 40.0f - 250.0f * get(kStep)); });
        run(0x1488D0, [] { fly_thrown(get(kStep)); });
        if (++frame % (rate / 30) == 0) {
            const auto& place = console[size_t(frame / (rate / 30) - 1)];
            CHECK(near(get(kThing + 8), place[0], 0.1f) && near(get(kThing + 0xC), place[1], 0.1f));
        }
    });
    // Along a wall that lets a third of the way through: a third of the same.
    put(kStep, 1.0f / float(rate));
    const float x = get(kThing + 8), speed = std::hypot(get(kThing + 0x3C), get(kThing + 0x40));
    run(0x1488D0, [&] { add(kThing + 8, (speed * get(kStep) + 2.0f) / 3); });
    CHECK(near(get(kThing + 8) - x, (speed * get(kStep) + 60.0f * get(kStep)) / 3, 0.05f));
    // Where it lands it stays.
    run(0x1488D0, [] { put(kThing + 8, 500.0f), rt::st32(mem(), kThing + 0xC44, 1, 0); });
    CHECK(get(kThing + 8) == 500.0f);
    // One that flies straight is left alone.
    run(0xCBD90, [] { put(kThing + 0xC30, 0.0f), put(kThing + 0x40, 7.0f); });
    CHECK(get(kThing + 0x40) == 7.0f);
}

constexpr uint32_t kBody = 0x20000;

void body() {
    clear();
    rt::st32(mem(), kBody + 8, kThing, 0);
    put(kThing + 0x92C, 1.0f);
}

// A leap of one second, up at 100 and falling by 200 a second: the places are
// the console's at every 1/30 s, for one at half its own pace too.
void test_leap(int rate, uint32_t fn, float pace) {
    body();
    put(kThing + 0x92C, pace);
    put(kThing + 0x40, 100.0f);
    constexpr uint32_t kMove = 0x22000;
    rt::st32(mem(), kMove + 8, kBody, 0);
    rt::st32(mem(), g_c.esp + 4, kMove, 0);
    g_c.eax = kBody;
    float want = 0, speed = 100.0f;
    for (int i = 0; i < 30; ++i) {
        speed -= 200.0f * pace / 30.0f, want += speed * pace / 30.0f;
        frames(rate / 30, rate, [&] {
            const float dt = get(kStep) * pace;
            run(fn, [&] { add(kThing + 0x40, -200.0f * dt); });
            add(kBody + 0x1C, get(kThing + 0x40) * dt);
        });
        CHECK(near(get(kBody + 0x1C), want, 0.01f));
    }
}

// The camera brought round 90 degrees: its goal is what this frame turns ahead,
// and it goes there at four times the distance a second (0x78630, 0x13CE80).
void test_round(int rate) {
    clear();
    constexpr uint32_t controller = kThing;
    rt::st32(mem(), controller + 0xAC, 1, 0), put(controller + 0xD0, 640.0f);
    float at = 0;
    frames(rate / 6, rate, [&] {
        host::camera_round_begin(mem(), controller);
        const float ahead = get(controller + 0xD0) * get(kStep);
        host::camera_round_end(mem());
        CHECK(near(ahead, 640.0f / 30, 0.001f) && get(controller + 0xD0) == 640.0f);
        at += 4 * ahead * get(kStep);
    });
    CHECK(near(at, 4 * 640.0f / 30 / 6, 0.01f));
    rt::st32(mem(), controller + 0xAC, 0, 0);  // it stands where it is
    host::camera_round_begin(mem(), controller);
    CHECK(get(controller + 0xD0) == 640.0f);
    host::camera_round_end(mem());
}

// Slowed to half by game_speed: what a second did takes two, at the original
// frame rate as at any other.
void test_slowed(int rate) {
    broken_thing();
    put(0x4312C4, 0.5f);
    frames(2 * rate, rate, [] { run(0x3FB80, [] { fly(kPieces); }); });
    CHECK(near(get(kPieces + 0x30), 15.0f, 0.01f) && near(get(kPieces + 0x34), 21.0f - 21.75f, 0.01f));
    clear();
    put(0x4312C4, 0.5f);
    rt::st32(mem(), g_c.esp + 4, kThing, 0);
    frames(2 * rate, rate, [] { run(0x6EA00, [] { add(kThing + 0x18, 0.06f), add(kThing + 0xC, 0.2f); }); });
    CHECK(near(get(kThing + 0xC), 6.0f, 0.001f));
}

// The blunderbuss's plan as 0x9FA80 goes through it, its trigger held: the
// shot and the recoil in one frame, the animation's end found, a frame of
// aiming. Memory: the plan, its body and actor, the actor's animation and aim.
constexpr uint32_t kPlan = 0x23000, kGunner = 0x24000, kGunBody = 0x25000, kAnim = 0x26000, kAim = 0x27000;
void gunner() {
    const rt::Mem m = mem();
    rt::st32(m, g_c.esp + 4, kPlan, 0);
    rt::st32(m, kPlan + 8, kGunBody, 0), rt::st32(m, kGunBody + 8, kGunner, 0);
    rt::st32(m, kPlan + 0x18, 1, 0), rt::st32(m, kPlan + 0x1C, 1, 0);
    rt::st32(m, kGunner + 0x50, kAnim + 0x100, 0), rt::st32(m, kAnim + 0x158, kAnim + 0x200, 0);
    rt::st32(m, kAnim + 0x200, kAnim, 0);
    rt::st8(m, kAnim + 0x2A, 1, 0), put(kAnim + 0x1C, 1.0f);
    // Another entry first, then the one for whom it aims at.
    rt::st32(m, kGunner + 0x958, kAim, 0), rt::st32(m, kAim + 0x28, kAim + 0x100, 0);
    rt::st32(m, kAim + 0x108, 1, 0), rt::st32(m, kAim + 0x104, kAim + 0x200, 0);
    rt::st32(m, kAim + 0x208, 3, 0), rt::st32(m, kAim + 0x220, kThing, 0);
}

// The frame, from the first shot's, of the second one; or, with the aim lost
// after the first, of the plan's end. `recoil` is the animation's length.
int second_shot(int rate, float recoil, bool aim_lost = false) {
    clear();
    gunner();
    int shot = 0, frame = 0;
    frames(rate, rate, [&] {
        ++frame;
        run(0x9FA80, [&] {
            if (rt::ld32(mem(), kPlan + 0x18, 0) == 1) {
                if (frame > 1 && !shot) shot = frame - 1;
                rt::st32(mem(), kPlan + 0x18, 2, 0), put(kAnim + 0x14, 0);
                if (aim_lost) rt::st32(mem(), kAim + 0x220, 0, 0);
            } else if (rt::ld8(mem(), kAnim + 0x2A, 0) == 1 && get(kAnim + 0x14) >= 1) {
                rt::st32(mem(), kPlan + 0x18, 1, 0);
                if (aim_lost && !shot) shot = frame - 1;
            }
        });
        CHECK(rt::ld8(mem(), kAnim + 0x2A, 0) == 1);
        add(kAnim + 0x14, get(kStep) / recoil);
    });
    return shot;
}

void test_blunderbuss(int rate) {
    // The console's 13, 14, 14 and 15 frames.
    for (const auto& [recoil, console] : {std::pair{0.39f, 13}, {0.4167f, 14}, {0.428f, 14}, {0.44f, 15}}) {
        const int shot = second_shot(rate, recoil);
        CHECK(shot * 30 >= console * rate && (shot - 1) * 30 < console * rate);
    }
    // The aim lost, the plan isn't kept.
    CHECK(second_shot(rate, 0.428f, true) == int(std::ceil(0.428f * float(rate))));
}

// The stick pushed for 0.1 s and let go within `fall` seconds: when it counts
// as let go, from there, or -1 for not within the 0.2 s.
float let_go(int rate, float fall) {
    clear();
    constexpr uint32_t kStick = 0x22000;
    g_c.eax = kStick;
    float at = -1, time = 0;
    frames(rate / 5, rate, [&] {
        time += 1.0f / float(rate);
        const float pushed = std::clamp(1.0f - (time - 0.1f) / fall, 0.0f, 1.0f);
        run(0x7D5A0, [&] {
            const uint32_t phase = rt::ld32(mem(), kStick + 0x1C, 0);
            if (phase == 0 && pushed > 0.11f) rt::st32(mem(), kStick + 0x1C, 1, 0);
            if (phase == 1 && pushed < get(kStick + 0x14) - 0.05f) {
                rt::st32(mem(), kStick + 0x1C, 2, 0);
                at = time - 0.1f;
            }
            put(kStick + 0x14, pushed);
        });
    });
    return at;
}

void test_let_go(int rate) {
    for (const float fall : {0.01f, 0.05f, 0.1f, 0.3f}) {
        const float at = let_go(rate, fall);
        CHECK(at >= 0 && at <= 0.051f);
    }
    CHECK(let_go(rate, 1.0f) == -1);  // as slow as this the console doesn't see it either
}

// At the console's step, and at any step with the original frame rate, the
// originals' numbers stay to the bit.
void test_untouched(float step) {
    broken_thing();
    put(kStep, step);
    run(0x33C80, [] {});
    std::array<float, 6> want{};
    CHECK(host::time_actors_begin(g_c, 0x3FB80));
    for (uint32_t k = 0; k < 6; ++k) want[k] = get(kPieces + 4 * k);
    CHECK(want[0] == 0.5f && want[1] == 0.7f && want[2] == -0.3f && want[3] == 1.0f);
    CHECK(host::time_actors_end(g_c, 0x3FB80));
    float turn = 0;
    rt::st32(mem(), kThing + 0x9C0, 1, 0);
    put(kThing + 0x9F4, 5.0f), put(kThing + 0xA5C, 0.1f);
    run(0x6CFD0, [&] { turn = get(kThing + 0xA5C); });
    CHECK(turn == 0.1f);
    run(0x6EA00, [] { put(kThing + 0xC, 0.2f), put(kThing + 0x18, 0.06f); });
    CHECK(get(kThing + 0xC) == 0.2f && get(kThing + 0x18) == 0.06f);
    run(0x5D710, [] { put(0x5462B0, 0.01f); });
    CHECK(get(0x5462B0) == 0.01f);
    body();
    put(kStep, step);
    g_c.eax = kBody, put(kBody + 0x1C, 5.0f);
    run(0x133E50, [] { add(kThing + 0x40, -3.0f); });
    CHECK(get(kBody + 0x1C) == 5.0f);
    rt::st32(mem(), kThing + 0xAC, 1, 0), put(kThing + 0xD0, 640.0f);
    host::camera_round_begin(mem(), kThing);
    CHECK(get(kThing + 0xD0) == 640.0f);
    host::camera_round_end(mem());
    CHECK(get(kThing + 0xD0) == 640.0f);
    const uint32_t stack = rt::ld32(mem(), g_c.esp + 4, 0);
    gunner();
    run(0x9FA80, [] { rt::st32(mem(), kPlan + 0x18, 2, 0); });
    put(kAnim + 0x14, 1.0f);  // its end, seen at once
    run(0x9FA80, [] { CHECK(rt::ld8(mem(), kAnim + 0x2A, 0) == 1); });
    rt::st32(mem(), g_c.esp + 4, stack, 0);
    constexpr uint32_t kStick = 0x22000;
    rt::st32(mem(), kStick + 0x1C, 1, 0), g_c.eax = kStick;
    float was = 0;
    for (const float pushed : {1.0f, 0.97f, 0.94f}) {
        run(0x7D5A0, [&] { CHECK(get(kStick + 0x14) == was); put(kStick + 0x14, pushed); });
        was = pushed;
    }
    for (int i = 0; i < 3; ++i) {  // a tick every frame
        run(0x33C80, [] {});
        rt::st32(mem(), 0x4E60B8, 0, 0);
        run(0x57450, [] { rt::st32(mem(), 0x4E60B8, 1, 0); });
        CHECK(rt::ld32(mem(), 0x4E60B8, 0) == 1);
    }
}
}  // namespace

int main() {
    g_ram = std::make_unique<uint8_t[]>(kRam);
    host::use_test_build_tables();
    platform::Settings settings;
    settings.frame_rate = platform::Settings::FrameRate::Unlimited;
    host::D3dConfig config;
    config.settings = &settings;
    host::register_d3d(config);
    for (const int rate : {30, 60, 90, 240}) {
        test_shakes(rate);
        test_pieces(rate);
        test_scenery(rate);
        test_keys(rate);
        test_chances(rate);
        test_ripple(rate);
        test_dust(rate);
        test_throw(rate);
        test_round(rate);
        test_blunderbuss(rate);
        test_let_go(rate);
        for (const float pace : {1.0f, 0.5f}) test_leap(rate, 0x80200, pace), test_leap(rate, 0x133E50, pace);
        test_slowed(rate);
    }
    for (const int rate : {60, 144, 240})
        for (const float late : {0.0f, 5000.0f, 70000.0f, 140000.0f}) test_totals(rate, late, true);
    test_untouched(1.0f / 30.0f);
    test_untouched(1.0f / 15.0f);
    settings.frame_rate = platform::Settings::FrameRate::Original;
    test_slowed(30);
    test_untouched(1.0f / 60.0f);
    test_totals(30, 70000.0f, false);
    if (failures) std::fprintf(stderr, "%d check(s) failed\n", failures);
    else std::printf("all time_actors tests passed\n");
    return failures != 0;
}
