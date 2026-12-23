// Tests for cloth.cpp on made-up cloths: each of its loops against the game's
// own (0x102280, 0x10C340, 0x114910, 0x4B800) one point at a time, in the
// order its instructions have, compared byte for byte; that the cloth's
// counts are as they were after each; and that nothing is done with
// frame_rate = original. No game files.
#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <random>
#include <utility>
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

constexpr uint32_t kRam = 0x560000, kStack = 0x8000, kCloth = 0x9000, kHolder = 0x9800, kPlanes = 0xA000, kList = 0xC000, kCorners = 0xD000;
constexpr uint32_t kPoints = 0x100000, kSprings = 0x140000, kChosen = 0x180000, kNormals = 0x190000, kGreys = 0x1A0000;
std::unique_ptr<uint8_t[]> g_ram;
rt::Context g_c{};
platform::Settings g_s;
std::mt19937 g_random(1066);

rt::Mem mem() { return {g_c.mem, g_c.mem_size}; }
uint32_t word(uint32_t a) { return rt::ld32(mem(), a, 0); }
float number(uint32_t a) { return std::bit_cast<float>(word(a)); }
void set(uint32_t a, uint32_t v) { rt::st32(mem(), a, v, 0); }
void set(uint32_t a, float v) { set(a, std::bit_cast<uint32_t>(v)); }
float any(float from, float to) { return std::uniform_real_distribution<float>(from, to)(g_random); }
uint32_t below(uint32_t n) { return g_random() % n; }

using V = std::array<float, 3>;
V vec(uint32_t a) { return {number(a), number(a + 4), number(a + 8)}; }
void set(uint32_t a, const V& v) {
    for (uint32_t k = 0; k < 3; ++k) set(a + 4 * k, v[k]);
}
V operator-(const V& a, const V& b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }

// rows by columns points about a unit apart, some held, and a spring for each
// pair of neighbours, those between two free points first.
void make_cloth(uint32_t rows, uint32_t columns) {
    std::memset(g_ram.get() + kCloth, 0, 0x400);
    const uint32_t n = rows * columns;
    set(kCloth, n), set(kCloth + 4, kPoints), set(kCloth + 0x14, kSprings);
    set(kCloth + 0x28, kNormals), set(kCloth + 0x2C, kGreys), set(kCloth + 0x30, columns << 16 | rows);
    set(kCloth + 0x34, 0.8f), set(kCloth + 0x38, 1.1f), set(kCloth + 0x3C, V{0.3f, -0.8f, 0.5f});
    set(kCloth + 0x18, 0x01020104u);  // the byte at +0x19 picks the springs' first way
    for (uint32_t k = 0; k < n; ++k) {
        const uint32_t p = kPoints + k * 48;
        const V at{float(k % columns) + any(-0.4f, 0.4f), float(k / columns) + any(-0.4f, 0.4f), any(-0.5f, 0.5f)};
        std::memset(g_ram.get() + p, 0x5A, 48);
        set(p, at), set(p + 12, V{at[0] + any(-0.1f, 0.1f), at[1] + any(-0.1f, 0.1f), at[2] + any(-0.1f, 0.1f)});
        g_ram[p + 0x28] = below(6) == 0;
    }
    std::vector<std::pair<uint32_t, uint32_t>> pairs;
    for (uint32_t k = 0; k < n; ++k) {
        if ((k + 1) % columns) pairs.push_back({k, k + 1});
        if (k + columns < n) pairs.push_back({k + columns, k});
    }
    const auto held = [](uint32_t k) { return g_ram[kPoints + k * 48 + 0x28] != 0; };
    const auto rest = std::stable_partition(pairs.begin(), pairs.end(), [&](const auto& p) { return !held(p.first) && !held(p.second); });
    set(kCloth + 8, uint32_t(pairs.size())), set(kCloth + 0x10, uint32_t(rest - pairs.begin()));
    for (size_t k = 0; k < pairs.size(); ++k) {
        const uint32_t s = kSprings + uint32_t(k) * 28;
        const float length = any(0.7f, 1.2f);
        set(s, pairs[k].first), set(s + 4, pairs[k].second), set(s + 8, kPoints + pairs[k].first * 48), set(s + 12, kPoints + pairs[k].second * 48);
        set(s + 16, length), set(s + 24, length * length);
    }
}

// The memory `reference` leaves, against what the hook on `fn` leaves, with
// the lifted function between its two halves in `lifted`.
template <typename Reference, typename Lifted>
bool same(uint32_t fn, Reference reference, Lifted lifted) {
    const std::vector<uint8_t> before(g_ram.get(), g_ram.get() + kRam);
    const uint32_t returned = reference();
    const std::vector<uint8_t> wanted(g_ram.get(), g_ram.get() + kRam);
    std::memcpy(g_ram.get(), before.data(), kRam);
    CHECK(host::cloth_begin(g_c, fn));
    lifted();
    CHECK(host::cloth_end(g_c, fn));
    return std::memcmp(g_ram.get(), wanted.data(), kRam) == 0 && g_c.eax == returned;
}

// ---- 0x102280

void to_distance(uint32_t held, uint32_t moved, float length) {  // 0x101F10
    const V from = vec(held), d = vec(moved) - from;
    const float by = 2.0f / ((d[0] * d[0] + d[2] * d[2] + d[1] * d[1]) * (1.0f / (length * length)) + 1.0f);
    set(moved, V{d[0] * by + from[0], d[1] * by + from[1], d[2] * by + from[2]});
}
uint32_t springs() {
    uint32_t k = 0;
    for (; k < word(kCloth + 0x10); ++k) {
        const uint32_t s = kSprings + k * 28, a = word(s + 8), b = word(s + 12);
        const V d = vec(b) - vec(a);
        const float now = d[0] * d[0] + d[2] * d[2] + d[1] * d[1], length = number(s + 24), by = (now - length) / ((length + now) * 2.0f);
        for (uint32_t n = 0; n < 3; ++n) set(a + 4 * n, number(a + 4 * n) + d[n] * by);
        for (uint32_t n = 0; n < 3; ++n) set(b + 4 * n, number(b + 4 * n) - d[n] * by);
    }
    for (; k < word(kCloth + 8); ++k) {
        const uint32_t s = kSprings + k * 28, a = kPoints + word(s) * 48, b = kPoints + word(s + 4) * 48;
        if (g_ram[a + 0x28]) to_distance(a, b, number(s + 16));
        else if (g_ram[b + 0x28]) to_distance(b, a, number(s + 16));
    }
    return 0;
}

// ---- 0x10C340

bool goes_through(uint32_t triangle, const V& o, const V& d, float& along) {  // 0x103400
    const V corner = vec(word(triangle)), one = vec(word(triangle + 4)) - corner, two = vec(word(triangle + 8)) - corner;
    const V p{d[1] * two[2] - d[2] * two[1], d[2] * two[0] - d[0] * two[2], d[0] * two[1] - d[1] * two[0]};
    const float facing = p[1] * one[1] + p[2] * one[2] + p[0] * one[0];
    if (number(0x32B27C) > facing) return false;
    const V s = o - corner;
    const float u = s[2] * p[2] + s[1] * p[1] + s[0] * p[0];
    if (0.0f > u || u > facing) return false;
    const V q{s[1] * one[2] - s[2] * one[1], s[2] * one[0] - s[0] * one[2], s[0] * one[1] - s[1] * one[0]};
    const float v = d[1] * q[1] + d[2] * q[2] + d[0] * q[0];
    if (0.0f > v || v + u > facing) return false;
    along = (q[2] * two[2] + q[1] * two[1] + two[0] * q[0]) / facing;
    return !(0.0f > along) && !(along > 1.0f);
}
uint32_t g_met = 0;  // how many springs met a triangle
uint32_t against_room(uint32_t triangles) {
    uint32_t last = 0;
    for (uint32_t k = 0; k < word(kCloth + 8); ++k) {
        if (!g_ram[kChosen + k]) continue;
        const uint32_t s = kSprings + k * 28, first = kPoints + word(s) * 48, second = kPoints + word(s + 4) * 48;
        const V a = vec(first), b = vec(second);
        last = 0;
        for (uint32_t t = 0; t < triangles && !last; ++t) {
            const uint32_t triangle = kList + t * 40;
            float along = 0;
            const bool there = goes_through(triangle, a, b - a, along);
            if (!there && !goes_through(triangle, b, a - b, along)) continue;
            last = triangle, ++g_met;
            const V& o = there ? a : b;
            const V d = there ? b - a : a - b, n = vec(triangle + 12);
            const V place{d[0] * along + o[0], d[1] * along + o[1], d[2] * along + o[2]};
            const uint32_t behind = there ? second : first;
            const V p = vec(behind), far = place - p;
            const float by = (far[2] * n[2] + far[1] * n[1] + far[0] * n[0]) / (n[2] * n[2] + n[1] * n[1] + n[0] * n[0]);
            V now, speed, was = vec(behind + 12);
            for (uint32_t c = 0; c < 3; ++c) now[c] = n[c] * number(0x32B250) + (p[c] + n[c] * by), speed[c] = now[c] - was[c];
            const float into = speed[2] * n[2] + speed[1] * n[1] + speed[0] * n[0];
            const V moved = p - now;
            const float keep = std::min(number(0x32B350) / (moved[2] * moved[2] + moved[1] * moved[1] + moved[0] * moved[0]), number(0x32B174));
            for (uint32_t c = 0; c < 3; ++c) was[c] = now[c] - ((speed[c] - into * n[c]) * keep + into * n[c] * number(0x32B248));
            set(behind, now), set(behind + 12, was);
        }
    }
    return last;
}
void make_triangles(uint32_t n) {
    for (uint32_t t = 0; t < n; ++t) {
        const V corner{any(-2, 6), any(-2, 6), any(-1, 1)};
        for (uint32_t c = 0; c < 3; ++c) {
            const uint32_t at = kCorners + (t * 3 + c) * 16;
            set(at, V{corner[0] + any(-6, 6), corner[1] + any(-6, 6), corner[2] + any(-1, 1)}), set(kList + t * 40 + c * 4, at);
        }
        const V one = vec(kCorners + (t * 3 + 1) * 16) - vec(kCorners + t * 48), two = vec(kCorners + (t * 3 + 2) * 16) - vec(kCorners + t * 48);
        set(kList + t * 40 + 12, V{one[1] * two[2] - one[2] * two[1], one[2] * two[0] - one[0] * two[2], one[0] * two[1] - one[1] * two[0]});
    }
    for (uint32_t k = 0; k < word(kCloth + 8); ++k) g_ram[kChosen + k] = below(4) != 0;
}

// ---- 0x114910, its planes

uint32_t against_planes(bool someone_near) {
    for (uint32_t k = 0; k < word(kCloth); ++k) {
        const uint32_t p = kPoints + k * 48;
        if (g_ram[p + 0x28]) continue;
        for (uint32_t plane = word(kHolder + 4); plane < word(kHolder + 8); plane += 64) {
            const V at = vec(p), n = vec(plane);
            const float x = at[0] * n[0], y = at[1] * n[1], z = at[2] * n[2], above = (someone_near ? y + z + x : x + y + z) + number(plane + 12);
            if (!(0.0f > above)) continue;
            for (uint32_t c = 0; c < 3; ++c) set(p + 4 * c, (0.0f - above) * n[c] + at[c]);
        }
    }
    return someone_near;
}

// ---- 0x4B800

uint32_t normals() {
    const uint32_t rows = word(kCloth + 0x30) & 0xFFFF, columns = word(kCloth + 0x30) >> 16;
    const float size = number(kCloth + 0x38) * number(kCloth + 0x34);
    const V light = vec(kCloth + 0x3C);
    for (uint32_t row = 0; row + 1 < rows; ++row) {
        for (uint32_t column = 0; column + 1 < columns; ++column) {
            const uint32_t k = row * columns + column, p = kPoints + k * 48;
            const V a = vec(p + 48) - vec(p), b = vec(p + columns * 48) - vec(p);
            V n{b[2] * a[1] - b[1] * a[2], b[0] * a[2] - b[2] * a[0], b[1] * a[0] - b[0] * a[1]};
            const float by = size * 2.0f / (n[0] * n[0] + n[1] * n[1] + n[2] * n[2] + size * size);
            for (float& c : n) c *= by;
            set(kNormals + k * 12, n);
            const float lit = (light[0] * n[0] + n[2] * light[2] + n[1] * light[1]) * number(g_ram[kCloth + 0x1E9] ? 0x32B1C4 : 0x32B0F4) + 0.5f;
            const uint32_t grey = uint32_t(int64_t(double(lit) * double(number(0x32B158)))) & 0xFF;
            set(kGreys + k * 4, 0xFF000000u | grey * 0x10101u);
        }
        set(kGreys + (row * columns + columns - 1) * 4, word(kGreys + (row * columns + columns - 2) * 4));
    }
    for (uint32_t k = 0; k < columns; ++k) set(kGreys + ((rows - 1) * columns + k) * 4, word(kGreys + ((rows - 2) * columns + k) * 4));
    return 0;
}

void all_of_them() {
    for (uint32_t round = 0; round < 60; ++round) {
        make_cloth(2 + below(7), 2 + below(9));  // (sizes that leave one, two and three over of four)
        g_c.edi = g_c.esi = g_c.ebx = kCloth, g_c.esp = kStack, g_c.eax = 0;
        CHECK(same(0x102280, springs, [] { CHECK(word(kCloth + 8) == 0 && !g_ram[kCloth + 0x19]); }));

        const uint32_t triangles = round % 13;
        make_triangles(triangles);
        set(kCloth + 0x2C, kChosen), set(kStack + 4, kList), set(kStack + 8, triangles);
        CHECK(same(0x10C340, [&] { return against_room(triangles); }, [] { CHECK(word(kCloth + 8) == 0); }));
        g_c.eax = 0;

        const uint32_t planes = below(6);
        set(kCloth + 0x150, kHolder), set(kHolder + 4, kPlanes), set(kHolder + 8, kPlanes + planes * 64);
        for (uint32_t k = 0; k < planes; ++k) {
            const uint32_t at = kPlanes + k * 64;
            set(at, V{any(-1, 1), any(-1, 1), any(-1, 1)}), set(at + 12, any(-1, 3));
        }
        set(kStack + 4, kCloth);
        const bool someone_near = round & 1;
        CHECK(same(0x114910, [&] { return against_planes(someone_near); }, [&] {
            CHECK(word(kHolder + 8) == kPlanes);
            g_c.eax = someone_near;
        }));
        g_c.eax = 0;

        set(kCloth + 0x2C, kGreys);
        g_ram[kCloth + 0x1E9] = round >> 1 & 1;
        CHECK(same(0x4B800, normals, [] { CHECK(word(kCloth + 0x30) == 0); }));
    }
    CHECK(g_met > 100);  // (the triangles were in the way often enough to say something)
}

// The console's frame rate: the lifted loops find the cloth as it was.
void left_alone() {
    g_s.frame_rate = platform::Settings::FrameRate::Original;
    make_cloth(5, 5);
    const std::vector<uint8_t> before(g_ram.get(), g_ram.get() + kRam);
    for (const uint32_t fn : {0x102280u, 0x10C340u, 0x114910u, 0x4B800u}) {
        CHECK(host::cloth_begin(g_c, fn));
        CHECK(std::memcmp(g_ram.get(), before.data(), kRam) == 0);
        CHECK(host::cloth_end(g_c, fn));
    }
    CHECK(std::memcmp(g_ram.get(), before.data(), kRam) == 0);
    CHECK(!host::cloth_begin(g_c, 0x102281) && !host::cloth_end(g_c, 0x102281));
}
}  // namespace

int main() {
    host::use_test_build_tables();
    g_ram = std::make_unique<uint8_t[]>(kRam);
    g_c.mem = g_ram.get(), g_c.mem_size = kRam, g_c.fpcw = 0x27F;
    g_s.frame_rate = platform::Settings::FrameRate::Sixty;
    host::D3dConfig config;
    config.settings = &g_s;
    host::register_d3d(config);
    const std::pair<uint32_t, float> constants[] = {{0x32B0F8, 1.0f}, {0x32B110, 2.0f}, {0x32B0F4, 0.5f}, {0x32B27C, 1e-6f}, {0x32B250, 0.01f},
                                                    {0x32B350, 0.02f}, {0x32B174, 0.9f}, {0x32B248, 0.25f}, {0x32B158, 255.0f}, {0x32B1C4, 0.35f}};
    for (const auto& [at, value] : constants) set(at, value);
    all_of_them();
    left_alone();
    if (failures) std::fprintf(stderr, "%d check(s) failed\n", failures);
    else std::puts("cloth: springs, triangles, planes and normals as the game's own loops leave them");
    return failures != 0;
}
