// Tests for time_more.cpp: the lifted functions' counting stood in for, on
// made-up memory, at the console's step and at shorter ones. No game files.
#include <algorithm>
#include <bit>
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
float g_speed = 1;  // the game's, 0x4312C4
rt::Context g_c{};

rt::Mem mem() { return {g_c.mem, g_c.mem_size}; }
uint32_t word(uint32_t a) { return rt::ld32(mem(), a, 0); }
void set(uint32_t a, uint32_t v) { rt::st32(mem(), a, v, 0); }
uint8_t byte(uint32_t a) { return rt::ld8(mem(), a, 0); }

// (The frame's number goes on: the ticks are counted by it from test to test.)
void clear() {
    const uint32_t frame = word(kFrames);
    std::fill_n(g_ram.get(), kRam, uint8_t(0));
    set(kFrames, frame);
    set(0x4312C4, std::bit_cast<uint32_t>(g_speed));
    g_c.esp = 0x8000;
}

// A hooked function, `original` standing in for the lifted code.
void run(uint32_t fn, const std::function<void()>& original) {
    CHECK(host::time_more_begin(g_c, fn));
    original();
    CHECK(host::time_more_end(g_c, fn));
}

// The frames of 1/rate s it takes until `done`, 1000 at most.
int frames_until(int rate, const std::function<void()>& frame, const std::function<bool()>& done) {
    set(kStep, std::bit_cast<uint32_t>(1.0f / float(rate)));
    int count = 0;
    while (count < 1000 && !done()) {
        set(kFrames, word(kFrames) + 1);
        frame();
        ++count;
    }
    return count;
}

// Three pairs of curtains by 0x1137E0: one drawn open, one at rest, one drawn
// shut, which must keep pace with each other. The frames until they are done.
int curtains(int rate) {
    clear();
    constexpr uint32_t list = 0x20000, first = 0x20010, size = 0x2C;
    set(0x50E388, list);
    set(list + 4, first);
    set(list + 8, first + 3 * size);
    rt::st8(mem(), first + 0x28, 1, 0);
    rt::st8(mem(), first + 2 * size + 0x28, 2, 0);
    set(first + 2 * size + 0x24, 100);
    return frames_until(rate, [&] {
        run(0x1137E0, [&] {
            for (uint32_t i = 0; i < 3; ++i) {
                const uint32_t pair = first + i * size, state = byte(pair + 0x28), count = word(pair + 0x24);
                if (state != 1 && state != 2) continue;
                if (count == (state == 1 ? 100u : 0u)) rt::st8(mem(), pair + 0x28, 0, 0);
                else set(pair + 0x24, state == 1 ? count + 1 : count - 1);
            }
        });
        CHECK(word(first + 0x24) + word(first + 2 * size + 0x24) == 100);
        CHECK(word(first + size + 0x24) == 0 && byte(first + size + 0x28) == 0);
        CHECK(byte(first + 0x28) == (byte(first + 2 * size + 0x28) ? 1 : 0));
    }, [&] { return !byte(first + 0x28); });
}

// A screen's picture drawn by `fn` until its count is 27, `entry` the current
// entry's offset. The large picture is loaded after 3 frames.
int picture(int rate, uint32_t fn, uint32_t chosen, uint32_t entry, uint32_t count) {
    clear();
    constexpr uint32_t screen = 0x30000;
    set(g_c.esp + 4, screen);
    if (chosen) set(screen + chosen, 2);
    const uint32_t at = screen + entry + count;
    int drawn = 0;
    return frames_until(rate, [&] {
        const bool loaded = ++drawn > 3;
        run(fn, [&] {
            if (loaded) set(at, word(at) + 1);
        });
        CHECK(loaded || word(at) == 0);
    }, [&] { return word(at) >= 27; }) - 3;
}
int first_screen(int rate) { return picture(rate, 0xD9640, 0x85C, 2 * 0x2C4, 0x2B0); }
int second_screen(int rate) { return picture(rate, 0xE62F0, 0x850, 2 * 0x2C0, 0x2B0); }
int third_screen(int rate) { return picture(rate, 0xDDF20, 0, 0, 0xB84); }

// The frames a screen waits from `count` on, by the update `fn` whose state
// and count are at these addresses.
int wait(int rate, uint32_t fn, uint32_t state, uint32_t at, uint32_t count) {
    clear();
    g_c.eax = 0x30000;  // 0x475B0's screen
    set(state, 1), set(at, count);
    bool under = false;
    const int frames = frames_until(rate, [&] {
        run(fn, [&] {
            if (word(at)) set(at, word(at) - 1);
            under = !word(at);
        });
        CHECK(word(at) <= count);
    }, [&] { return under; });
    set(state, 2), set(at, 9);  // another state: its count is left alone
    for (int i = 0; i < 4; ++i) set(kFrames, word(kFrames) + 1), run(fn, [] {});
    CHECK(word(at) == 9);
    return frames;
}
int between_scenes(int rate) { return wait(rate, 0x12C340, 0x54632C, 0x546348, 15); }
int other_screen(int rate) { return wait(rate, 0x475B0, 0x300CC, 0x300F4, 5); }

// As long as `ticks` of the console's frames, to within `by` of them.
bool lasts(int frames, int rate, int ticks, float by = 1.1f) {
    const float console = float(frames) * 30.0f / float(rate);
    return console > float(ticks) - by && console < float(ticks) + by;
}
}  // namespace

int main() {
    host::use_test_build_tables();
    g_ram = std::make_unique<uint8_t[]>(kRam);
    g_c.mem = g_ram.get();
    g_c.mem_size = kRam;
    platform::Settings settings;
    settings.frame_rate = platform::Settings::FrameRate::Original;
    host::D3dConfig config;
    config.settings = &settings;
    host::register_d3d(config);

    // The game as it was: as many frames at any rate.
    CHECK(curtains(30) == 101 && curtains(60) == 101);
    for (const auto screen : {first_screen, second_screen, third_screen}) CHECK(screen(30) == 27 && screen(60) == 27);
    CHECK(between_scenes(30) == 15 && between_scenes(144) == 15 && other_screen(30) == 5 && other_screen(144) == 5);
    // Slowed by game_speed, the curtains are slower at that rate too.
    g_speed = 0.5f;
    CHECK(lasts(curtains(30), 30, 202, 2.1f) && lasts(curtains(60), 60, 202, 2.1f));
    g_speed = 1;

    // By time: the same at the console's step and at a longer one, and as long at any other.
    settings.frame_rate = platform::Settings::FrameRate::Unlimited;
    for (const int rate : {20, 30}) {
        CHECK(curtains(rate) == 101);
        for (const auto screen : {first_screen, second_screen, third_screen}) CHECK(screen(rate) == 27);
        CHECK(between_scenes(rate) == 15 && other_screen(rate) == 5);
    }
    for (const int rate : {50, 60, 75, 144, 240}) {
        // (Their ticks are their own: in the first frame after others' tests one is due, and the next may be close.)
        CHECK(lasts(curtains(rate), rate, 101, 2.1f));
        for (const auto screen : {first_screen, second_screen, third_screen}) CHECK(lasts(screen(rate), rate, 27));
        CHECK(lasts(between_scenes(rate), rate, 15) && lasts(other_screen(rate), rate, 5));
    }
    g_speed = 0.75f;
    CHECK(lasts(curtains(144), 144, 134, 2.1f) && lasts(first_screen(144), 144, 27));
    CHECK(!host::time_more_begin(g_c, 0x1234) && !host::time_more_end(g_c, 0x1234));

    if (failures) std::fprintf(stderr, "%d check(s) failed\n", failures);
    else std::puts("all time_more tests passed");
    return failures != 0;
}
