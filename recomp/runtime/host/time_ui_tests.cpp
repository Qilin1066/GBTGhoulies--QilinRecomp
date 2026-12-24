// Tests for time_ui.cpp: the lifted functions' arithmetic stood in for, on
// made-up memory, at the console's step and at shorter ones. No game files.
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <memory>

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

constexpr uint32_t kRam = 0x560000, kStep = 0x5096C0, kFrames = 0x4DEA58;
std::unique_ptr<uint8_t[]> g_ram;
rt::Context g_c{};

rt::Mem mem() { return {g_c.mem, g_c.mem_size}; }
uint32_t word(uint32_t a) { return rt::ld32(mem(), a, 0); }
void set(uint32_t a, uint32_t v) { rt::st32(mem(), a, v, 0); }
float get(uint32_t a) { return std::bit_cast<float>(word(a)); }
void put(uint32_t a, float v) { set(a, std::bit_cast<uint32_t>(v)); }

// (The frame's number goes on: the ticks are counted by it from test to test.)
void clear() {
    const uint32_t frame = word(kFrames);
    std::fill_n(g_ram.get(), kRam, uint8_t(0));
    set(kFrames, frame);
    g_c.esp = 0x8000;
}

// A hooked function, `original` standing in for the lifted code.
void run(uint32_t fn, const std::function<void()>& original) {
    CHECK(host::time_ui_begin(g_c, fn));
    original();
    CHECK(host::time_ui_end(g_c, fn));
}

// `count` frames of 1/rate s each.
void frames(int count, int rate, const std::function<void(int)>& frame) {
    put(kStep, 1.0f / float(rate));
    for (int i = 0; i < count; ++i) {
        set(kFrames, word(kFrames) + 1);
        frame(i);
        CHECK(get(kStep) == 1.0f / float(rate));
    }
}

bool about(int a, int b) { return a >= b - 1 && a <= b + 1; }

// 0x109810 with a stick at `x`, by the parameters at 0x30260C.
constexpr uint32_t kStick = 0x20000, kStickNow = 0x21000;
void shaking(float x) {
    g_c.esi = kStick, g_c.eax = kStickNow;
    put(kStickNow, x);
    run(0x109810, [&] {
        const float moved = std::abs(get(kStick) - x);
        put(kStick, x);
        CHECK(word(kStick + 4) == 0);
        float level = get(kStick + 8);
        level = moved > 0.3f ? std::min(level + 0.5f, 1.0f) : std::max(level - 0.1f, 0.0f);
        put(kStick + 8, level);
        const uint32_t shaken = word(kStick + 0x14);
        if (level != (shaken == 2 ? 0.0f : 1.0f)) return put(kStick + 0x10, 0.067f);
        put(kStick + 0x10, std::max(get(kStick + 0x10) - get(kStep), 0.0f));
        if (get(kStick + 0x10) == 0) set(kStick + 0x14, shaken == 2 ? 1 : 2);
    });
}

// A stick swept from side to side 3 times a second, 2 units each way: 0.4 a
// console frame, and 0.2 a frame at 60.
int shaken_frames(int rate) {
    clear();
    set(kStick + 0x14, 1);
    put(kStick + 0x10, 0.067f);
    int shaken = 0;
    frames(2 * rate, rate, [&](int i) {
        const float sweep = std::fmod(6.0f * float(i + 1) / float(rate), 2.0f);
        shaking(sweep < 1 ? 2 * sweep - 1 : 3 - 2 * sweep);
        shaken += word(kStick + 0x14) == 2;
    });
    return shaken;
}

// How often 0x1185E0 throws a new brightness in 4 seconds.
int flickers(int rate) {
    clear();
    set(0x50E944, 1);
    int thrown = 0;
    frames(4 * rate, rate, [&](int) {
        run(0x1185E0, [&] {
            const uint32_t left = word(0x50E94C) - 1;
            set(0x50E94C, left);
            if (int32_t(left) <= 0) ++thrown, set(0x50E94C, 2);
        });
    });
    return thrown;
}

// How often 0xFDDA0 gives a lamp another reach in 4 seconds, every fourth frame.
int lamp_changes(int rate) {
    clear();
    constexpr uint32_t lamp = 0x30000;
    set(0x509B7C + 4 * 7, lamp);
    set(0x509B7C + 4 * 9, lamp);  // the same one twice
    rt::st8(mem(), lamp + 0x66, 0x92, 0);
    int changed = 0;
    frames(4 * rate, rate, [&](int) {
        const uint32_t frame = word(kFrames);
        run(0xFDDA0, [&] {
            const uint8_t flags = rt::ld8(mem(), lamp + 0x66, 0);
            CHECK((flags & 0x12) == 0x12);
            if (!(flags & 0x80) || (word(kFrames) & 3)) return;
            ++changed;
            rt::st8(mem(), lamp + 0x66, uint8_t(flags | 1), 0);
        });
        CHECK(word(kFrames) == frame);
        CHECK((rt::ld8(mem(), lamp + 0x66, 0) & 0xFE) == 0x92);
    });
    CHECK(rt::ld8(mem(), lamp + 0x66, 0) == 0x93);
    return changed;
}

// How many sounds 0xEE560 plays in 4 seconds with a particle landing every frame.
int sounds(int rate) {
    clear();
    int played = 0;
    frames(4 * rate, rate, [&](int) {
        const uint32_t frame = word(kFrames);
        run(0xEE560, [&] {
            if (word(kFrames) - word(0x5462D8) <= 5) return;
            ++played;
            set(0x5462D8, word(kFrames));
        });
        CHECK(word(kFrames) == frame);
    });
    return played;
}

// How many steps sound when two footfalls come `apart` frames from each other,
// with a ghoul's two right after each other in between, which both sound; the
// ground's kind is as it was after each.
int footsteps(int rate, int apart, bool given) {
    clear();
    constexpr uint32_t body = 0x30000, other = 0x32000;
    for (const uint32_t b : {body, other}) {
        rt::st8(mem(), b + 0x874, 5, 0);
        rt::st8(mem(), b + 0x87E, 7, 0);
        rt::st16(mem(), b + 0x880, given ? 1 : 0, 0);
        rt::st32(mem(), b + 8, b + 0x1000, 0);
    }
    rt::st32(mem(), 0x511B40, body + 0x1000 + 0x93C, 0);  // the first is the player's
    int played = 0, others = 0;
    const auto step = [&](uint32_t b, int& count) {
        g_c.eax = b;
        run(0x19B40, [&] { count += rt::ld8(mem(), b + (given ? 0x87E : 0x874), 0) != 0; });
        CHECK(rt::ld8(mem(), b + 0x874, 0) == 5 && rt::ld8(mem(), b + 0x87E, 0) == 7);
    };
    frames(rate, rate, [&](int i) {
        if (i == rate / 2 || i == rate / 2 + apart) step(body, played);
        if (i == rate / 2 + 1 || i == rate / 2 + 2) step(other, others);
    });
    CHECK(others == 2);
    return played;
}

// How far the shimmer goes in 4 seconds.
float shimmer(int rate, uint32_t caller) {
    clear();
    put(0x32B314, 0.002f);
    set(g_c.esp, caller);
    frames(4 * rate, rate, [&](int) {
        for (const uint32_t a : {0x510648u, 0x51064Cu}) put(a, get(a) + 0.002f);
        run(0x11B7F0, [] {});
        CHECK(get(0x510648) == get(0x51064C));
    });
    return get(0x510648);
}

// How many numbers the roulette shows in 4 seconds of spinning.
int numbers(int rate) {
    clear();
    set(0x433BE8, 1);
    set(0x433C60, 10);
    int shown = 0;
    frames(4 * rate, rate, [&](int i) {
        const uint32_t before = word(0x433C60);
        run(0x1301A0, [&] { set(0x433C60, uint32_t(1000 + i)); });
        shown += word(0x433C60) != before;
    });
    // Once it has stopped the number is the game's own.
    set(0x433BE8, 2);
    frames(1, rate, [](int) { run(0x1301A0, [] { set(0x433C60, 77); }); });
    CHECK(word(0x433C60) == 77);
    return shown;
}

}  // namespace

int main() {
    g_ram = std::make_unique<uint8_t[]>(kRam);
    g_c.mem = g_ram.get();
    g_c.mem_size = kRam;
    set(kFrames, 100);
    host::use_test_build_tables();
    platform::Settings settings;
    settings.frame_rate = platform::Settings::FrameRate::Original;
    host::D3dConfig config;
    config.settings = &settings;
    host::register_d3d(config);

    // The game as it was: right at 30 frames a second, and by the frame above.
    const int free_at_30 = shaken_frames(30);
    CHECK(free_at_30 > 45 && shaken_frames(60) == 0);
    CHECK(flickers(30) == 60 && flickers(60) == 120);
    CHECK(lamp_changes(30) == 30 && lamp_changes(60) == 60);
    CHECK(sounds(30) == 20 && sounds(60) == 40);
    CHECK(std::abs(shimmer(30, 0x11E9C9) - 0.24f) < 1e-4f && std::abs(shimmer(60, 0x11E9C9) - 0.48f) < 1e-4f);
    CHECK(numbers(30) == 120 && numbers(60) == 240);

    // By time: at the console's step to the bit what it was, and as often at any other.
    settings.frame_rate = platform::Settings::FrameRate::Unlimited;
    const float shimmer_at_30 = shimmer(30, 0x11E9C9);
    settings.frame_rate = platform::Settings::FrameRate::Original;
    CHECK(shimmer(30, 0x11E9C9) == shimmer_at_30);
    settings.frame_rate = platform::Settings::FrameRate::Unlimited;
    CHECK(shaken_frames(30) == free_at_30);
    CHECK(flickers(30) == 60 && lamp_changes(30) == 30 && sounds(30) == 20 && numbers(30) == 120);
    for (const int rate : {50, 60, 75, 144, 240}) {
        const int shaken = shaken_frames(rate);
        CHECK(std::abs(float(shaken) / float(rate) - float(free_at_30) / 30.0f) < 0.15f);
        CHECK(about(flickers(rate), 60));
        CHECK(about(lamp_changes(rate), 30));
        CHECK(about(sounds(rate), 20));
        CHECK(std::abs(shimmer(rate, 0x11E9C9) - 0.24f) < 1e-3f);
        CHECK(about(numbers(rate), 120));
    }
    // The step from the walk's slow gear is one with the fast one's right after
    // it, and only that; at the console's step both are let be.
    for (const bool given : {false, true}) {
        CHECK(footsteps(60, 4, given) == 1 && footsteps(144, 11, given) == 1 && footsteps(240, 20, given) == 1);
        CHECK(footsteps(60, 7, given) == 2 && footsteps(144, 16, given) == 2 && footsteps(240, 26, given) == 2);
        CHECK(footsteps(30, 2, given) == 2 && footsteps(20, 1, given) == 2);
        settings.frame_rate = platform::Settings::FrameRate::Original;
        CHECK(footsteps(240, 20, given) == 2);
        settings.frame_rate = platform::Settings::FrameRate::Unlimited;
    }
    // The shimmer's vertices made as a level loads: the offsets are let be.
    CHECK(std::abs(shimmer(60, 0x11CCF0) - 0.48f) < 1e-4f);
    // Slower than the console: one a frame, as the original.
    CHECK(numbers(20) == 80 && flickers(20) == 40);
    CHECK(!host::time_ui_begin(g_c, 0x1234) && !host::time_ui_end(g_c, 0x1234));

    if (failures) std::fprintf(stderr, "%d check(s) failed\n", failures);
    else std::puts("all time_ui tests passed");
    return failures != 0;
}
