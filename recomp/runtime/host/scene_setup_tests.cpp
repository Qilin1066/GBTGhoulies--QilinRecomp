// Tests for scene_setup.cpp on made-up memory: each function against the
// game's own loops, step for step, on the same state, with everything in the
// memory compared, what it asks the heap for and in which order. No game files.
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <random>
#include <string>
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

constexpr uint32_t kRam = 0x700000, kStack = 0x8000, kBack = 0x1234;
constexpr uint32_t kByName = 0x36030, kPartByName = 0x34A70, kSteps = 0x112560, kSprings = 0x10B1F0, kThrough = 0x551A0;
std::unique_ptr<uint8_t[]> g_ram;
rt::Context g_c{};
platform::Settings g_s;
std::mt19937 g_random(1);

rt::Mem mem() { return {g_c.mem, g_c.mem_size}; }
uint32_t word(uint32_t a) { return rt::ld32(mem(), a, 0); }
uint32_t half(uint32_t a) { return rt::ld16(mem(), a, 0); }
float number(uint32_t a) { return std::bit_cast<float>(word(a)); }
void set(uint32_t a, uint32_t v) { rt::st32(mem(), a, v, 0); }
void set(uint32_t a, float v) { set(a, std::bit_cast<uint32_t>(v)); }
void text(uint32_t a, const std::string& s) { std::memcpy(g_c.mem + a, s.c_str(), s.size() + 1); }

// What a function leaves: the memory above the stack in use, the registers.
struct Left {
    std::vector<uint8_t> memory;
    std::array<uint32_t, 6> registers{};
    std::vector<std::string> asked;
    bool operator==(const Left&) const = default;
};
std::vector<std::string> g_asked;

void enter(std::initializer_list<uint32_t> arguments) {
    g_c.esp = kStack;
    set(kStack, kBack);
    uint32_t at = kStack;
    for (const uint32_t a : arguments) set(at += 4, a);
    g_c.ebx = 0xB, g_c.ebp = 0xBB;
    g_asked.clear();
}
Left left(uint32_t eax) {
    std::memset(g_c.mem + kStack - 0x1000, 0, 0x1000);  // (what lies below the stack, which nothing reads)
    return {{g_c.mem, g_c.mem + kRam}, {eax, g_c.ebx, g_c.ebp, g_c.esi, g_c.edi, g_c.esp}, g_asked};
}
// The native function and the game's own from the same state; whether they leave the same.
template <class Reference>
bool same(uint32_t fn, std::initializer_list<uint32_t> arguments, bool gives, Reference&& reference) {
    enter(arguments);
    const rt::Context before = g_c;
    const std::vector<uint8_t> memory(g_c.mem, g_c.mem + kRam);
    if (!host::scene_setup_instead(g_c, fn) || g_c.ret_to != kBack) return false;
    const Left native = left(gives ? g_c.eax : 0);
    g_c = before;
    std::memcpy(g_c.mem, memory.data(), memory.size());
    g_asked.clear();
    const uint32_t eax = reference();
    g_c.ebx = before.ebx, g_c.ebp = before.ebp, g_c.esi = before.esi, g_c.edi = before.edi, g_c.esp = kStack + 4;
    return native == left(gives ? eax : 0);
}
// Nothing done, for the lifted function to do.
bool left_alone(uint32_t fn, std::initializer_list<uint32_t> arguments) {
    enter(arguments);
    const std::vector<uint8_t> memory(g_c.mem, g_c.mem + kRam);
    return !host::scene_setup_instead(g_c, fn) && g_c.esp == kStack && g_asked.empty() && std::memcmp(memory.data(), g_c.mem, kRam) == 0;
}

// ---- Names

uint32_t sum_of(uint32_t name) {  // 0x358B0
    uint32_t sum = 0;
    for (uint32_t at = name + 4; g_c.mem[at]; ++at) {
        sum = (sum << 4) + (g_c.mem[at] & 0xDFu);
        if (const uint32_t high = sum & 0xF0000000) sum ^= high >> 24 | high;
    }
    return sum;
}
uint32_t entry_of(uint32_t list, uint32_t name) {  // 0x36030
    for (uint32_t at = word(list + 4); at < word(list + 8); at += half(list))
        if (word(at + 0x88) == sum_of(name)) return at;
    return 0;
}
bool alike(uint32_t a, uint32_t b) {  // 0x357D0
    const bool one = word(a) == 0x5F646961, other = word(b) == 0x5F646961;
    if (!one || !other) return one == other;
    for (uint32_t k = 4;; ++k) {
        if ((g_c.mem[a + k] & 0xDF) != (g_c.mem[b + k] & 0xDF)) return false;
        if (!(g_c.mem[a + k] & 0xDF)) return true;
    }
}
uint32_t part_of(uint32_t name, uint32_t to_bundle, uint32_t to_part) {  // 0x34A70
    const uint32_t list = word(0x4DEDA8);
    for (uint32_t bundle = word(list + 4); bundle < word(list + 8); bundle += 0x2C) {
        if (!word(bundle + 0x24)) continue;
        for (uint32_t k = 0; k < word(bundle + 0xC); ++k)
            if (alike(word(bundle + 0x10) + k * 0xA0, name)) {
                set(to_bundle, bundle), set(to_part, word(bundle + 0x10) + k * 0xA0);
                return 1;
            }
    }
    return 0;
}

std::string some_name() {
    static const char* const names[] = {"aid_model_boy", "AID_model_boy", "aid_MODEL_BOY", "aid_model_boy2", "aid_model", "aid_", "aid_a b", "aid_a", "other", "x"};
    return g_random() % 3 ? names[g_random() % std::size(names)] : "aid_texture_ghoulies_long_name_" + std::to_string(g_random() % 20);
}

void names() {
    constexpr uint32_t kList = 0x9000, kEntries = 0x100000, kName = 0xA000, kParts = 0x200000, kBundles = 0xB000, kOut = 0xC000;
    int found = 0, missing = 0;
    for (int round = 0; round < 80; ++round) {
        const uint32_t size = 0x8C + 4 * (g_random() % 3), n = g_random() % 30;
        rt::st16(mem(), kList, uint16_t(size), 0), set(kList + 4, kEntries), set(kList + 8, kEntries + n * size);
        for (uint32_t k = 0; k < n; ++k) text(kEntries + k * size, some_name()), set(kEntries + k * size + 0x88, sum_of(kEntries + k * size));
        text(kName, some_name());
        g_c.edi = kList;
        CHECK(same(kByName, {kName}, true, [&] { return entry_of(kList, kName); }));
        ++(entry_of(kList, kName) ? found : missing);

        const uint32_t bundles = g_random() % 6;
        set(0x4DEDA8, kList + 0x40), set(kList + 0x44, kBundles), set(kList + 0x48, kBundles + bundles * 0x2C);
        for (uint32_t b = 0; b < bundles; ++b) {
            const uint32_t at = kBundles + b * 0x2C, parts = kParts + b * 0x2000, count = g_random() % 20;
            set(at + 0xC, count), set(at + 0x10, parts), set(at + 0x24, uint32_t(g_random() % 4));
            for (uint32_t k = 0; k < count; ++k) text(parts + k * 0xA0, some_name());
        }
        CHECK(same(kPartByName, {kName, kOut, kOut + 4}, true, [&] { return part_of(kName, kOut, kOut + 4); }));
        ++(part_of(kName, kOut, kOut + 4) ? found : missing);
    }
    CHECK(found > 25 && missing > 25);
    // A list past the memory's end, a name longer than a part's: the game's to do.
    rt::st16(mem(), kList, 0x8C, 0), set(kList + 4, kRam - 0x100), set(kList + 8, kRam + 0x100);
    g_c.edi = kList;
    CHECK(left_alone(kByName, {kName}));
    text(kName, "aid_" + std::string(200, 'a'));
    CHECK(left_alone(kPartByName, {kName, kOut, kOut + 4}));
}

// ---- The floor's cells

void steps_of(uint32_t count, float width, uint32_t which) {  // 0x112560 with 0x36380
    const uint32_t floor = word(0x50E240 + which * 4), cells = word(floor + 0x10);
    const auto height = [&](uint32_t cell) { return int16_t(half(cells + cell * 18 + 2)); };
    for (uint32_t k = 0; k < count; ++k) {
        uint8_t level = 0;
        for (uint32_t side = 0; side < 8; ++side) {
            const int32_t x = int32_t(k % word(floor)) + int32_t(word(0x2FD000 + side * 8)), z = int32_t(k / word(floor)) + int32_t(word(0x2FD004 + side * 8));
            if (x < 0 || z < 0 || x >= int32_t(word(floor)) || z >= int32_t(word(floor + 4))) continue;
            const float higher = float(height(uint32_t(z) * word(floor) + uint32_t(x))) - float(height(k));
            if (width * number(0x32B210) > std::fabs(higher)) level = uint8_t(level | 1 << side);
        }
        g_c.mem[cells + k * 18 + 0x10] = level;
    }
}

void floors() {
    constexpr uint32_t kFloor = 0x9000, kCells = 0x100000;
    const int32_t round[8][2] = {{0, -1}, {1, -1}, {1, 0}, {1, 1}, {0, 1}, {-1, 1}, {-1, 0}, {-1, -1}};
    for (uint32_t k = 0; k < 8; ++k) set(0x2FD000 + k * 8, uint32_t(round[k][0])), set(0x2FD004 + k * 8, uint32_t(round[k][1]));
    set(0x32B210, 1.5f), set(0x50E240 + 8, kFloor), set(kFloor + 0x10, kCells);
    for (int trial = 0; trial < 30; ++trial) {
        const uint32_t width = 1 + g_random() % 40, depth = 1 + g_random() % 40, all = width * depth;
        set(kFloor, width), set(kFloor + 4, depth);
        for (uint32_t k = 0; k < all * 18; ++k) g_c.mem[kCells + k] = uint8_t(g_random());
        const uint32_t range = trial % 5 ? 60 : 65536;
        for (uint32_t k = 0; k < all; ++k) rt::st16(mem(), kCells + k * 18 + 2, uint16_t(g_random() % range - range / 2), 0);
        const float wide = float(1 + g_random() % 30);  // (one and a half times it can be a height exactly)
        const uint32_t count = trial % 3 ? all : 1 + g_random() % all;
        g_c.edi = 2;
        CHECK(same(kSteps, {count, std::bit_cast<uint32_t>(wide)}, false, [&] { return steps_of(count, wide, 2), 0u; }));
    }
    g_c.edi = 2;
    CHECK(left_alone(kSteps, {0, 0}) && left_alone(kSteps, {word(kFloor) * word(kFloor + 4) + 1, 0}));
}

// ---- A cloth's springs

constexpr uint32_t kHeapStart = 0x600000, kMesh = 0x100000, kCloth = 0x9000;
uint32_t g_top = 0;

uint32_t block(uint32_t bytes) {  // its size before it, and what was there before
    const uint32_t at = g_top + 8;
    set(at - 8, bytes);
    std::memset(g_c.mem + at, 0xCD, bytes);
    g_top = (at + bytes + 15) & ~15u;
    return at;
}
void asked(const char* what, uint32_t a, uint32_t b) { g_asked.push_back(std::string(what) + ' ' + std::to_string(a) + ' ' + std::to_string(b)); }
uint32_t grown(uint32_t list) {  // 0x662A0
    const uint32_t size = half(list), n = (word(list + 8) - word(list + 4)) / size, room = n + half(list + 2), to = block(size * room + 0x10);
    asked("grow", list, to);
    std::memcpy(g_c.mem + to, g_c.mem + list, 0x10 + n * size);
    set(to + 4, to + 0x10), set(to + 8, to + 0x10 + n * size), set(to + 0xC, to + 0x10 + room * size);
    return to;
}
void make_cloth(uint32_t cloth, uint32_t points, uint32_t springs) {  // 0x10B160
    const uint32_t at = block(points * 0x3C + springs * 0x1D), then = at + springs * 0x1C;
    asked("cloth", points, springs);
    set(cloth, points), set(cloth + 4, then), set(cloth + 8, 0u), set(cloth + 0xC, springs), set(cloth + 0x14, at);
    set(cloth + 0x24, then + points * 0x30), set(cloth + 0x2C, then + points * 0x3C);
}
void freed(uint32_t heap, uint32_t at) { asked("free", heap, at), asked("in use", word(0x507808), 0); }
void sorted(uint32_t cloth) {  // 0x1024A0: here, the first with the last
    asked("sort", cloth, word(cloth + 8));
    const uint32_t n = word(cloth + 8), at = word(cloth + 0x14);
    if (n > 1) std::swap_ranges(g_c.mem + at, g_c.mem + at + 0x1C, g_c.mem + at + (n - 1) * 0x1C);
}
constexpr uint32_t kOtherHeap = 2;  // the one its blocks come from

void guest_functions() {
    host::register_hle(0xF72D0, "allocate", [](rt::Context& c) { asked("allocate", host::arg(c, 0), 0), host::ret(c, block(host::arg(c, 0)), 0); });
    host::register_hle(0x662A0, "grow", [](rt::Context& c) { host::ret(c, grown(c.eax), 0); });
    host::register_hle(0x10B160, "make a cloth", [](rt::Context& c) { make_cloth(c.esi, c.edi, c.ebx), host::ret(c, 0x77, 0); });
    host::register_hle(0xF7100, "heap of", [](rt::Context& c) { asked("heap of", c.edi, 0), host::ret(c, kOtherHeap, 0); });
    host::register_hle(0x14D360, "free", [](rt::Context& c) { freed(host::arg(c, 0), host::arg(c, 2)), host::ret(c, 1, 12); });
    host::register_hle(0x14E872, "heap allocate", [](rt::Context& c) { asked("heap", host::arg(c, 0), host::arg(c, 2)), host::ret(c, block(host::arg(c, 2)), 12); });
    host::register_hle(0x14DED0, "heap size", [](rt::Context& c) { host::ret(c, word(host::arg(c, 2) - 8), 12); });
    host::register_hle(0x1024A0, "sort springs", [](rt::Context& c) { sorted(c.eax), host::ret(c, 0x99, 0); });
}

// 0x10B1F0, loop for loop (its numbers are singles but for the lengths and means).
void springs_of(uint32_t mesh, uint32_t n, uint32_t cloth) {
    using Point = std::array<float, 3>;
    const auto point = [&](uint32_t k) { return Point{number(mesh + 12 * k), number(mesh + 12 * k + 4), number(mesh + 12 * k + 8)}; };
    asked("allocate", 0x28, 0);
    uint32_t list = block(0x28);
    set(list + 4, list + 0x10), set(list + 8, list + 0x10), rt::st16(mem(), list, 12, 0), rt::st16(mem(), list + 2, 2, 0), set(list + 0xC, list + 0x28);
    const auto add = [&](const Point& p) {
        if (word(list + 8) == word(list + 0xC)) list = grown(list);
        const uint32_t to = word(list + 8);
        set(list + 8, to + 12), set(to, p[0]), set(to + 4, p[1]), set(to + 8, p[2]);
    };
    const Point first = point(0);
    const float aside = number(0x32B10C);
    add(first), add({first[0] + aside, first[1], first[2]}), add({first[0], first[1] + aside, first[2]}), add({first[0], first[1], first[2] + aside});
    Point least = point(1), most = least, step{};
    for (uint32_t k = 2; k < n; ++k)
        for (size_t w = 0; w < 3; ++w) least[w] = std::min(least[w], point(k)[w]), most[w] = std::max(most[w], point(k)[w]);
    for (size_t w = 0; w < 3; ++w) {
        const float all = most[w] - least[w];
        step[w] = std::max(all * number(0x32B104), number(0x32B0F4));
        if (step[w] >= all) step[w] = all * number(0x32B4E8);
    }
    for (float z = least[2]; most[2] > z; z += step[2])
        for (float y = least[1]; most[1] > y; y += step[1])
            for (float x = least[0]; most[0] > x; x += step[0]) {
                if (first[0] >= x && x + step[0] > first[0] && first[1] >= y && y + step[1] > first[1] && first[2] >= z && z + step[2] > first[2]) continue;
                Point sum{};
                int32_t in = 0;
                for (uint32_t k = 1; k < n; ++k) {
                    const Point p = point(k);
                    if (!(p[0] >= x && x + step[0] >= p[0] && p[1] >= y && y + step[1] >= p[1] && p[2] >= z && z + step[2] >= p[2])) continue;
                    for (size_t w = 0; w < 3; ++w) sum[w] += p[w];
                    ++in;
                }
                if (!in) continue;
                const double part = 1.0 / double(in);
                add({float(double(sum[0]) * part), float(double(sum[1]) * part), float(double(sum[2]) * part)});
            }
    const uint32_t begin = word(list + 4), points = (word(list + 8) - begin) / 12;
    make_cloth(cloth, points, (points + 1) * points >> 1);
    const uint32_t at = word(cloth + 4), springs = word(cloth + 0x14);
    for (uint32_t k = 0; k < points; ++k) {
        for (uint32_t w = 0; w < 12; w += 4) set(at + k * 0x30 + w, word(begin + k * 12 + w)), set(at + k * 0x30 + 0xC + w, word(begin + k * 12 + w));
        set(at + k * 0x30 + 0x18, 0.0f), set(at + k * 0x30 + 0x1C, number(0x32B4E4)), set(at + k * 0x30 + 0x20, 0.0f), set(at + k * 0x30 + 0x24, 1.0f);
        g_c.mem[at + k * 0x30 + 0x28] = 0;
    }
    const auto release = [&](uint32_t what) {
        asked("heap of", what, 0);
        const uint32_t was = word(0x507808);
        set(0x507808, kOtherHeap), freed(word(0x507834 + kOtherHeap * 0x30), what), set(0x507808, was);
    };
    release(list);
    const uint32_t heap = word(0x507808);
    asked("heap", word(0x507834 + heap * 0x30), points + 4);
    const uint32_t held = block(points + 4);
    rt::st16(mem(), held + points, 0x1234, 0), g_c.mem[held + points + 2] = g_c.mem[0x507830 + heap * 0x30];
    std::memset(g_c.mem + held, 0, points);
    const auto place = [&](uint32_t k) { return Point{number(at + k * 0x30), number(at + k * 0x30 + 4), number(at + k * 0x30 + 8)}; };
    const int32_t every = points <= 0x10 ? 1 : points <= 0x20 ? 2 : points <= 0x28 ? 3 : 6;
    int32_t pair = 0;
    for (uint32_t a = 0; a + 1 < points; ++a)
        for (uint32_t b = a + 1; b < points; ++b) {
            const Point p = place(a), q = place(b);
            const float x = p[0] - q[0], y = p[1] - q[1], z = p[2] - q[2];
            if (!(z * z + y * y + x * x > 0)) continue;
            const bool one = pair == 0 || (a >= 1 && a <= 3) || b <= 3;
            pair = (pair + 1) % every;
            if (!one) continue;
            const double dx = double(p[0]) - double(q[0]), dy = double(p[1]) - double(q[1]), dz = double(p[2]) - double(q[2]);
            const float length = float(std::sqrt(dz * dz + dy * dy + dx * dx));
            const uint32_t s = springs + word(cloth + 8) * 0x1C;
            set(s, a), set(s + 4, b), set(s + 0x10, length), set(s + 0x14, 1.0f / (length * length)), set(s + 0x18, length * length);
            set(cloth + 8, word(cloth + 8) + 1);
        }
    sorted(cloth);
    for (uint32_t k = 0; k < points; ++k)
        for (uint32_t w = 0; w < 12; w += 4) set(word(cloth + 0x24) + k * 12 + w, word(at + k * 0x30 + w));
    const uint32_t marks = word(cloth + 0x2C), count = word(cloth + 8);
    uint8_t* const holds = g_c.mem + held;
    const auto loose = [](uint32_t a) { return a < 1 || a > 3; };
    for (uint32_t k = 0; k < count; ++k) {
        const uint32_t a = word(springs + k * 0x1C), b = word(springs + k * 0x1C + 4);
        const Point p = place(a), q = place(b);
        bool near = true;
        for (size_t w = 0; w < 3; ++w) near = near && step[w] * number(0x32B110) > std::fabs(p[w] - q[w]);
        const bool one = loose(a) && loose(b) && near && ((holds[a] <= 3 && holds[b] <= 5) || (holds[b] <= 3 && holds[a] <= 5));
        g_c.mem[marks + k] = one;
        if (one) ++holds[a], ++holds[b];
        if (a == 0 && b >= 1 && b <= 3) set(cloth + 0x1B8 + 4 * b, k);
        if (b == 0 && a >= 1 && a <= 3) set(cloth + 0x1B8 + 4 * a, k);
    }
    for (uint32_t k = 0; k < count; ++k) {
        const uint32_t a = word(springs + k * 0x1C), b = word(springs + k * 0x1C + 4);
        if (g_c.mem[marks + k] || !loose(a) || !loose(b) || (holds[a] > 1 && holds[b] > 1)) continue;
        g_c.mem[marks + k] = 1, ++holds[a], ++holds[b];
    }
    release(held);
}

void cloths() {
    guest_functions();
    g_c.fpcw = 0x27F;
    set(0x32B104, 0.25f), set(0x32B0F4, 0.1f), set(0x32B4E8, 0.5f), set(0x32B10C, 0.5f), set(0x32B4E4, -9.8f), set(0x32B0F8, 1.0f), set(0x32B110, 2.0f);
    set(0x507808, 1u);
    for (uint32_t heap = 0; heap < 4; ++heap) set(0x507834 + heap * 0x30, 0x1000 + heap), g_c.mem[0x507830 + heap * 0x30] = uint8_t(0x40 + heap);
    uint32_t largest = 0;
    for (int round = 0; round < 40; ++round) {
        const uint32_t n = round < 6 ? 2 + uint32_t(round) : 2 + g_random() % 300;
        // A curtain on a grid (ends of cells shared), one of any numbers, a flat one.
        for (uint32_t k = 0; k < n * 3; ++k) {
            const float any = float(int32_t(g_random() % 4001) - 2000) / 700;
            set(kMesh + k * 4, round % 3 == 0 ? float(g_random() % 9) / 4 : round % 3 == 2 && k % 3 == 1 ? 1.25f : any);
        }
        std::memset(g_c.mem + kHeapStart, 0, kRam - kHeapStart);
        g_c.eax = kMesh, g_c.ecx = kCloth, g_c.esi = 0x51, g_c.edi = 0xD1;
        g_top = kHeapStart;
        CHECK(same(kSprings, {n}, false, [&] { return g_top = kHeapStart, springs_of(kMesh, n, kCloth), 0u; }));
        CHECK(g_top < kRam);
        largest = std::max(largest, word(kCloth));
    }
    CHECK(largest > 0x28);  // (each of the ways to choose pairs was met)
    // One point, one far away or not a number: the game's to do.
    g_c.eax = kMesh, g_c.ecx = kCloth;
    CHECK(left_alone(kSprings, {1}));
    set(kMesh + 12, 1e9f);
    CHECK(left_alone(kSprings, {8}));
    set(kMesh + 12, 0x7FC00000u);
    CHECK(left_alone(kSprings, {8}));
}

// ---- A line against a mesh's triangles

double over_root(float squared) { return 1.0 / std::sqrt(double(squared)); }  // stands in for 0x1534C0

using Corner = std::array<float, 3>;
Corner corner_at(uint32_t a) { return {number(a), number(a + 4), number(a + 8)}; }
Corner away(const Corner& a, const Corner& b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
Corner cross(const Corner& a, const Corner& b) { return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]}; }
float product(const Corner& a, const Corner& b, const std::array<size_t, 3>& in) { return a[in[0]] * b[in[0]] + a[in[1]] * b[in[1]] + a[in[2]] * b[in[2]]; }

bool goes_through(const Corner& from, const Corner& way, const Corner& p, const Corner& q, const Corner& r, uint32_t far) {  // 0x103400
    const Corner one = away(q, p), two = away(r, p), across = cross(way, two), to = away(from, p);
    const float facing = product(across, one, {1, 2, 0});
    if (number(0x32B27C) > facing) return false;
    const float u = product(to, across, {2, 1, 0});
    if (0 > u || u > facing) return false;
    const Corner turned = cross(to, one);
    const float v = product(way, turned, {1, 2, 0});
    if (0 > v || v + u > facing) return false;
    const float along = product(turned, two, {2, 1, 0}) / facing;
    set(far, along);
    return !(0 > along || along > 1);
}
uint32_t through_of(uint32_t list, uint32_t points, uint32_t from, uint32_t way, uint32_t normal, uint32_t wanted, uint32_t without, uint32_t far) {  // 0x551A0
    uint32_t met = 0;
    for (uint32_t t = word(list + 4); t < word(list + 4) + word(list) * 20; t += 20) {
        const uint32_t kind = word(t + 0xC);
        if (!(kind & wanted)) continue;
        if ((without & 0xFFF3BFFF) && (without & kind)) continue;
        if ((kind & 0xC4000) && !(~without & kind & 0xC4000)) continue;
        const Corner p = corner_at(points + word(t) * 12), q = corner_at(points + word(t + 4) * 12), r = corner_at(points + word(t + 8) * 12);
        if (!goes_through(corner_at(from), corner_at(way), p, q, r, far)) continue;
        met = t;
        for (uint32_t w = 0; w < 12; w += 4) set(way + w, number(way + w) * number(far));
        const Corner n = cross(away(q, p), away(r, p));
        const float squared = n[0] * n[0] + n[1] * n[1] + n[2] * n[2];
        for (uint32_t w = 0; w < 3; ++w) set(normal + 4 * w, squared != 0 ? float(over_root(squared) * double(n[w])) : n[w]);
        if (number(far) == 0) break;
    }
    return met;
}

void lines() {
    constexpr uint32_t kList = 0x9000, kPoints = 0x100000, kTriangles = 0x200000, kFrom = 0xA000, kWay = 0xA010, kNormal = 0xA020, kFar = 0xA030;
    host::register_hle(0x1534C0, "over the root", [](rt::Context& c) {
        const float squared = std::bit_cast<float>(host::arg(c, 0));
        host::ret(c, 0x99, 0);
        c.ftop = (c.ftop - 1) & 7, c.st[c.ftop] = over_root(squared);
    });
    set(0x32B27C, 2e-7f), set(0x32B0F8, 1.0f), set(0x32B100, 0.0f), set(kList + 4, kTriangles);
    g_c.fpcw = 0x27F;
    const uint32_t kinds[] = {1, 2, 3, 0x4000, 0x4001, 0x80000, 0xC4002, 0};
    int met = 0, missed = 0, shortened = 0;
    for (int round = 0; round < 200; ++round) {
        // Numbers of a coarse grid: edges, corners and ends met exactly.
        const bool coarse = round % 2;
        const auto any = [&] { return coarse ? float(int32_t(g_random() % 9) - 4) / 2 : float(int32_t(g_random() % 4001) - 2000) / 700; };
        const uint32_t n = g_random() % 24;
        set(kList, n);
        for (uint32_t k = 0; k < 30 * 3; ++k) set(kPoints + k * 4, any());
        for (uint32_t k = 0; k < n; ++k) {
            for (uint32_t w = 0; w < 3; ++w) set(kTriangles + k * 20 + w * 4, uint32_t(g_random() % 30));
            set(kTriangles + k * 20 + 0xC, kinds[g_random() % std::size(kinds)]), set(kTriangles + k * 20 + 0x10, uint32_t(g_random()));
        }
        for (uint32_t w = 0; w < 3; ++w) set(kFrom + 4 * w, any()), set(kWay + 4 * w, 2 * any()), set(kNormal + 4 * w, 7.0f);
        set(kFar, 7.0f);
        const uint32_t wanted = round % 5 ? ~0u : kinds[g_random() % std::size(kinds)], without = round % 3 ? 0u : kinds[g_random() % std::size(kinds)];
        const uint32_t top = g_c.ftop, tags = g_c.ftag;
        g_c.eax = kList;
        CHECK(same(kThrough, {kPoints, kFrom, kWay, kNormal, wanted, without, kFar}, true, [&] {
            const uint32_t at = through_of(kList, kPoints, kFrom, kWay, kNormal, wanted, without, kFar);
            ++(at ? met : missed), shortened += at && number(kFar) < 1;
            return at;
        }));
        CHECK(g_c.ftop == top && g_c.ftag == tags);
    }
    CHECK(met > 20 && missed > 20 && shortened > 10);
    // A list past the memory's end: the game's to do.
    set(kList, 10u), set(kList + 4, kRam - 100), g_c.eax = kList;
    CHECK(left_alone(kThrough, {kPoints, kFrom, kWay, kNormal, ~0u, 0, kFar}));
    set(kList, 0u);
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
    names();
    floors();
    cloths();
    lines();
    CHECK(left_alone(0x1234, {}));
    // The console's own pace: all of it the game's to do.
    g_s.frame_rate = platform::Settings::FrameRate::Original;
    set(kMesh + 12, 1.0f);
    g_c.eax = kMesh, g_c.ecx = kCloth, g_c.edi = 2;
    CHECK(left_alone(kSprings, {8}) && left_alone(kSteps, {1, 0}) && left_alone(kByName, {0xA000}) && left_alone(kPartByName, {0xA000, 0xC000, 0xC004}));
    if (failures) std::fprintf(stderr, "%d check(s) failed\n", failures);
    else std::puts("all scene set-up tests passed");
    return failures != 0;
}
