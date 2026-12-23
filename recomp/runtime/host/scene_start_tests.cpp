// Tests for scene_start.cpp on made-up memory: its sort against the C
// runtime's qsort as the game has it (0x166780 and 0x166710, step for step on
// the bytes), and a light map's points by hand and by what must hold of them.
// No game files.
#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <random>
#include <vector>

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

constexpr uint32_t kRam = 0x560000, kSort = 0x166780, kEachPoint = 0x52660, kStack = 0x8000;
constexpr uint32_t kRecords = 0x100000, kTable = 0x200000, kHolder = 0x9000, kMap = 0x300000;
std::unique_ptr<uint8_t[]> g_ram;
rt::Context g_c{};
platform::Settings g_s;

rt::Mem mem() { return {g_c.mem, g_c.mem_size}; }
uint32_t word(uint32_t a) { return rt::ld32(mem(), a, 0); }
void set(uint32_t a, uint32_t v) { rt::st32(mem(), a, v, 0); }
void set(uint32_t a, float v) { set(a, std::bit_cast<uint32_t>(v)); }

// ---- The sort

int by_surface(const uint8_t* a, const uint8_t* b) {  // 0x1021A0
    const auto marked = [](const uint8_t* e) {
        uint32_t pair[2];
        std::memcpy(pair, e, 8);
        return g_ram[kTable + pair[0] * 48 + 0x28] | g_ram[kTable + pair[1] * 48 + 0x28];
    };
    return !marked(a) ? -1 : marked(b) ? 0 : 1;
}
void exchange(uint8_t* a, uint8_t* b, size_t w) {
    if (a != b) std::swap_ranges(a, a + w, b);
}
void reference(uint8_t* base, uint32_t n, uint32_t w) {
    if (n < 2) return;
    uint8_t *lows[30], *highs[30], *low = base, *high = base + size_t(n - 1) * w;
    int depth = 0;
    for (;;) {
        const uint32_t count = uint32_t(size_t(high - low) / w) + 1;
        if (count <= 8) {
            for (uint8_t* last = high; last > low; last -= w) {
                uint8_t* most = low;
                for (uint8_t* p = low + w; p <= last; p += w)
                    if (by_surface(p, most) > 0) most = p;
                exchange(most, last, w);
            }
        } else {
            uint8_t* middle = low + size_t(count >> 1) * w;
            if (by_surface(low, middle) > 0) exchange(low, middle, w);
            if (by_surface(low, high) > 0) exchange(low, high, w);
            if (by_surface(middle, high) > 0) exchange(middle, high, w);
            uint8_t *up = low, *down = high;
            for (;;) {
                if (middle > up) {
                    do up += w;
                    while (up < middle && by_surface(up, middle) <= 0);
                }
                if (middle <= up) {
                    do up += w;
                    while (up <= high && by_surface(up, middle) <= 0);
                }
                do down -= w;
                while (down > middle && by_surface(down, middle) > 0);
                if (down < up) break;
                exchange(up, down, w);
                if (middle == down) middle = up;
            }
            down += w;
            if (middle < down) {
                do down -= w;
                while (down > middle && by_surface(down, middle) == 0);
            }
            if (middle >= down) {
                do down -= w;
                while (down > low && by_surface(down, middle) == 0);
            }
            if (down - low >= high - up) {
                if (low < down) lows[depth] = low, highs[depth++] = down;
                if (up < high) {
                    low = up;
                    continue;
                }
            } else {
                if (up < high) lows[depth] = up, highs[depth++] = high;
                if (low < down) {
                    high = down;
                    continue;
                }
            }
        }
        if (--depth < 0) return;
        low = lows[depth], high = highs[depth];
    }
}

void arguments(uint32_t n, uint32_t size, uint32_t compare) {
    g_c.esp = kStack;
    set(kStack, 0x1234u), set(kStack + 4, kRecords), set(kStack + 8, n), set(kStack + 12, size), set(kStack + 16, compare);
}

void sorts() {
    std::mt19937 random(1);
    set(0x5462E0, kHolder), set(kHolder + 4, kTable);
    // Every fourth with none marked, as a cloth's are at first.
    for (int round = 0; round < 500; ++round) {
        const uint32_t n = round < 160 ? uint32_t(round / 4) : 2 + random() % (round % 4 ? 3000 : 400), surfaces = 1 + random() % 200, one_in = 1 + random() % 6;
        for (uint32_t k = 0; k < surfaces; ++k) g_ram[kTable + k * 48 + 0x28] = round % 4 == 0 || random() % one_in ? 0 : uint8_t(1 << random() % 8);
        for (uint32_t k = 0; k < n; ++k) {
            uint32_t e[7] = {uint32_t(random() % surfaces), uint32_t(random() % surfaces), k, uint32_t(random()), 0, 0, k};
            std::memcpy(g_ram.get() + kRecords + k * 28, e, 28);
        }
        std::vector<uint8_t> expected(g_ram.get() + kRecords, g_ram.get() + kRecords + n * 28);
        reference(expected.data(), n, 28);
        arguments(n, 28, 0x1021A0);
        CHECK(host::scene_start_begin(g_c, kSort) && host::scene_start_end(g_c, kSort));
        CHECK(word(kStack + 8) == (n < 2 ? n : 0) && g_c.esp == kStack);
        CHECK(std::equal(expected.begin(), expected.end(), g_ram.get() + kRecords));
    }
    // Another comparison or size, the console's own pace: the game's to do.
    const std::vector<uint8_t> before(g_ram.get() + kRecords, g_ram.get() + kRecords + 100 * 28);
    const auto left_alone = [&](uint32_t size, uint32_t compare) {
        arguments(100, size, compare);
        CHECK(host::scene_start_begin(g_c, kSort) && host::scene_start_end(g_c, kSort));
        return word(kStack + 8) == 100 && std::equal(before.begin(), before.end(), g_ram.get() + kRecords);
    };
    CHECK(left_alone(28, 0xFE430) && left_alone(1, 0x1021A0));
    g_s.frame_rate = platform::Settings::FrameRate::Original;
    CHECK(left_alone(28, 0x1021A0));
    g_s.frame_rate = platform::Settings::FrameRate::Sixty;
}

// ---- Light maps

// The points after the hook, and that the function had no columns to go through but has them back.
std::vector<uint8_t> each_point(uint32_t what, uint16_t columns, uint16_t rows, const std::vector<uint8_t>& points) {
    g_c.esp = kStack, g_c.esi = kMap;
    set(kStack + 4, what);
    rt::st16(mem(), kMap + 0x24, columns, 0), rt::st16(mem(), kMap + 0x28, rows, 0);
    std::copy(points.begin(), points.end(), g_ram.get() + kMap + 0x2C);
    CHECK(host::scene_start_begin(g_c, kEachPoint));
    CHECK(rt::ld16(mem(), kMap + 0x24, 0) == (what == 0xFEB70 || what == 0xFEBE0 ? 0 : columns));
    CHECK(host::scene_start_end(g_c, kEachPoint) && rt::ld16(mem(), kMap + 0x24, 0) == columns);
    return {g_ram.get() + kMap + 0x2C, g_ram.get() + kMap + 0x2C + points.size()};
}

void light_maps() {
    set(0x32B154, 1 / 255.0f), set(0x32B110, 2.0f), set(0x32B1B0, 4.0f), set(0x32B28C, 60.0f), set(0x32B1E4, 360.0f);
    set(0x32B0F8, 1.0f), set(0x32B150, 1 / 60.0f), set(0x32B158, 255.0f);
    constexpr uint32_t kDarkest = 0x50D784, kBrightest = 0x50D788, kSaturation = 0x50D78C, kFrom = 0x50D790, kTo = 0x50D794;
    g_c.fpcw = 0x27F;
    const std::vector<uint8_t> points = {10, 20, 30, 200, 100, 50, 50, 50, 50, 90, 250, 90, 90, 90, 251, 0, 0, 5};
    set(kDarkest, 1e6f), set(kBrightest, 0.0f);
    CHECK(each_point(0xFEB70, 3, 2, points) == points);
    CHECK(word(kDarkest) == std::bit_cast<uint32_t>(5 * (1 / 255.0f)) && word(kBrightest) == std::bit_cast<uint32_t>(251 * (1 / 255.0f)));
    // No saturation: a grey as bright as the largest part; the range to itself.
    set(kDarkest, 0.0f), set(kBrightest, 1.0f), set(kSaturation, 0.0f), set(kFrom, 0.0f), set(kTo, 1.0f);
    const auto near_to = [](const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
        return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](int x, int y) { return x - y <= 1 && y - x <= 1; });
    };
    CHECK(near_to(each_point(0xFEBE0, 3, 2, points), {30, 30, 30, 200, 200, 200, 50, 50, 50, 250, 250, 250, 251, 251, 251, 5, 5, 5}));
    // As it was: every sixth of the circle of hues, to a rounding towards zero.
    set(kSaturation, 1.0f);
    std::vector<uint8_t> hues;
    for (const auto& p : {std::array<uint8_t, 3>{200, 100, 50}, {100, 200, 50}, {50, 200, 100}, {50, 100, 200}, {100, 50, 200}, {200, 50, 100}, {0, 0, 0}, {255, 0, 0}, {255, 255, 255}})
        hues.insert(hues.end(), p.begin(), p.end());
    CHECK(near_to(each_point(0xFEBE0, 3, 3, hues), hues));
    // The same colour gives the same wherever it is: thousands of others between (more than are remembered).
    std::vector<uint8_t> many;
    for (uint32_t k = 0; k < 20'000; ++k) {
        const uint32_t colour = k % 7 == 6 ? 0x3264C8u : k * 2'654'435u;
        many.insert(many.end(), {uint8_t(colour), uint8_t(colour >> 8), uint8_t(colour >> 16)});
    }
    set(kSaturation, 0.6f), set(kFrom, 0.1f), set(kTo, 0.8f);
    const std::vector<uint8_t> made = each_point(0xFEBE0, 200, 100, many);
    bool same = true;
    for (size_t k = 0; k < many.size(); k += 3 * 997) {
        const std::vector<uint8_t> alone = each_point(0xFEBE0, 1, 1, {many[k], many[k + 1], many[k + 2]});
        same = same && std::equal(alone.begin(), alone.end(), made.begin() + std::ptrdiff_t(k));
    }
    for (size_t k = 6; k < 20'000; k += 7) same = same && std::equal(made.begin() + 18, made.begin() + 21, made.begin() + std::ptrdiff_t(k * 3));
    CHECK(same);
    set(kSaturation, 1.0f);
    // A range the other way round, and one of nothing.
    set(kFrom, 1.0f), set(kTo, 0.0f);
    CHECK(near_to(each_point(0xFEBE0, 1, 2, {0, 0, 0, 255, 255, 255}), {255, 255, 255, 0, 0, 0}));
    set(kBrightest, 0.0f), set(kTo, 0.5f);
    CHECK(near_to(each_point(0xFEBE0, 1, 1, {9, 9, 9}), {127, 127, 127}));
    // Another function's, a map without points, the console's own pace.
    CHECK(each_point(0x1234, 3, 2, points) == points);
    set(kStack + 4, 0xFEBE0u), rt::st16(mem(), kMap + 0x24, 0, 0);
    CHECK(host::scene_start_begin(g_c, kEachPoint) && host::scene_start_end(g_c, kEachPoint));
    g_s.frame_rate = platform::Settings::FrameRate::Original;
    set(kStack + 4, 0xFEBE0u), rt::st16(mem(), kMap + 0x24, 3, 0);
    CHECK(host::scene_start_begin(g_c, kEachPoint) && rt::ld16(mem(), kMap + 0x24, 0) == 3 && host::scene_start_end(g_c, kEachPoint));
}
}  // namespace

int main() {
    host::use_test_build_tables();
    g_ram = std::make_unique<uint8_t[]>(kRam);
    g_c.mem = g_ram.get(), g_c.mem_size = kRam;
    g_s.frame_rate = platform::Settings::FrameRate::Sixty;
    host::D3dConfig config;
    config.settings = &g_s;
    host::register_d3d(config);
    sorts();
    light_maps();
    CHECK(!host::scene_start_begin(g_c, 0x1234) && !host::scene_start_end(g_c, 0x1234));
    if (failures) std::fprintf(stderr, "%d check(s) failed\n", failures);
    else std::puts("all scene start tests passed");
    return failures != 0;
}
