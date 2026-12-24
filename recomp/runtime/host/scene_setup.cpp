// What a scene's first frame does over and over in many small loops, done here
// in place of the lifted functions with the same results (rt::instead_of,
// which qilin lift asks at the start of the functions in game.hpp's
// kInsteadHooks): resources looked for by name, the floor's cells looked over
// for steps, and the springs of a curtain or a flag laid out. Each leaves the
// memory, the registers its caller reads and the order in which memory is
// asked for as the lifted function does; only what lies below the stack
// differs, which nothing reads. A state it doesn't expect it leaves to the
// lifted function. With frame_rate = original, and in virtual time, which the
// lifted loops spend, those run as they are (but for --play).
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <vector>

#include "clock.hpp"
#include "guest.hpp"
#include "host.hpp"
#include "settings.hpp"

namespace qilin::host {
namespace {

static_assert(std::endian::native == std::endian::little);

// `n` bytes of the game's memory, or null where they aren't all there.
uint8_t* bytes_at(const rt::Context& c, uint32_t at, uint64_t n) { return at && at + n <= c.mem_size ? c.mem + at : nullptr; }
template <class T>
T read(const uint8_t* p) {
    T v;
    std::memcpy(&v, p, sizeof v);
    return v;
}
template <class T>
void write(uint8_t* p, T v) { std::memcpy(p, &v, sizeof v); }
float number(const rt::Mem& m, uint32_t at) { return std::bit_cast<float>(rt::ld32(m, at, 0)); }
uint32_t argument(const rt::Context& c, const rt::Mem& m, uint32_t k) { return rt::ld32(m, c.esp + 4 + 4 * k, 0); }

// The function's `ret`: done.
bool returned(rt::Context& c, const rt::Mem& m) {
    c.ret_to = rt::ld32(m, c.esp, 0);
    c.esp += 4;
    return true;
}

// ---- Names

// A name is four letters ("aid_") and the rest, capitals or not all the same
// (0xDF: a space ends it too, where two are compared).
constexpr uint8_t kAnyCase = 0xDF;
constexpr uint32_t kOurs = 0x5F646961;  // "aid_"

// 0x36030(edi: a list, its entries' size at +0, first at +4, end at +8; the
// name) finds the entry whose +0x88 is the name's sum, which it adds up anew
// for each entry it looks at (0x358B0). Null for none.
constexpr uint32_t kByName = 0x36030, kSumOfName = 0x88;

bool by_name(rt::Context& c, const rt::Mem& m) {
    const uint32_t size = rt::ld16(m, c.edi, 0), first = rt::ld32(m, c.edi + 4, 0), end = rt::ld32(m, c.edi + 8, 0);
    if (!size || (first < end && !bytes_at(c, first, uint64_t(end - first) + kSumOfName + 4))) return false;
    uint32_t sum = 0;
    if (first < end)
        for (uint32_t at = argument(c, m, 0) + 4;; ++at) {
            const uint8_t letter = rt::ld8(m, at, 0);
            if (!letter) break;
            sum = (sum << 4) + (letter & kAnyCase);
            if (const uint32_t high = sum & 0xF0000000) sum ^= high >> 24 | high;
        }
    c.eax = 0;
    for (uint32_t at = first; at < end; at += size)
        if (read<uint32_t>(c.mem + at + kSumOfName) == sum) {
            c.eax = at;
            break;
        }
    return returned(c, m);
}

// 0x34A70(the name, where the bundle goes, where its part goes) looks through
// the parts (+0x10: 0xA0 bytes each, +0xC: how many) of every open bundle
// (0x2C bytes each, +0x24: open) for one of that name; 1 if there is one.
// Two names that don't begin with "aid_" count as the same (0x357D0).
constexpr uint32_t kPartByName = 0x34A70, kBundles = 0x4DEDA8, kBundle = 0x2C, kPart = 0xA0;

bool part_by_name(rt::Context& c, const rt::Mem& m) {
    const uint32_t name = argument(c, m, 0), list = rt::ld32(m, kBundles, 0);
    const uint32_t first = rt::ld32(m, list + 4, 0), end = rt::ld32(m, list + 8, 0);
    const bool ours = rt::ld32(m, name, 0) == kOurs;
    std::array<uint8_t, kPart> wanted{};  // as compared, its end with it
    size_t letters = 0;
    if (ours)
        for (;; ++letters) {
            if (letters == wanted.size() - 4) return false;  // (longer than a part)
            wanted[letters] = rt::ld8(m, name + 4 + uint32_t(letters), 0) & kAnyCase;
            if (!wanted[letters]) break;
        }
    for (uint32_t bundle = first; bundle < end; bundle += kBundle) {
        if (!rt::ld32(m, bundle + 0x24, 0)) continue;
        const uint32_t count = rt::ld32(m, bundle + 0xC, 0), parts = rt::ld32(m, bundle + 0x10, 0);
        if (!count) continue;
        const uint8_t* const at = bytes_at(c, parts, uint64_t(count) * kPart);
        if (!at) return false;
        for (uint32_t k = 0; k < count; ++k) {
            const uint8_t* const part = at + size_t(k) * kPart;
            if ((read<uint32_t>(part) == kOurs) != ours) continue;
            if (ours) {
                size_t n = 0;
                while (n < letters && (part[4 + n] & kAnyCase) == wanted[n]) ++n;
                if (n < letters || (part[4 + n] & kAnyCase)) continue;
            }
            rt::st32(m, argument(c, m, 1), bundle, 0);
            rt::st32(m, argument(c, m, 2), parts + k * kPart, 0);
            c.eax = 1;
            return returned(c, m);
        }
    }
    c.eax = 0;
    return returned(c, m);
}

// ---- The floor's cells

// 0x112560(how many cells, how wide one is; edi: which floor) notes in each
// cell's +0x10 which of the eight round it lie less than one and a half times
// that much higher or lower, a bit each. It asks 0x36380 for them one by one,
// which works out how far each is too, with a root, for no one.
constexpr uint32_t kSteps = 0x112560, kFloors = 0x50E240, kRound = 0x2FD000, kSteepest = 0x32B210;
constexpr uint32_t kCell = 18, kHeight = 2, kLevel = 0x10;

bool steps(rt::Context& c, const rt::Mem& m) {
    const int32_t count = int32_t(argument(c, m, 0));
    const uint32_t floor = rt::ld32(m, kFloors + c.edi * 4, 0);
    const uint32_t width = rt::ld32(m, floor, 0), depth = rt::ld32(m, floor + 4, 0), cells = rt::ld32(m, floor + 0x10, 0);
    if (count <= 0 || !width || !depth || width > 0x4000 || depth > 0x4000 || uint32_t(count) > width * depth) return false;
    uint8_t* const at = bytes_at(c, cells, uint64_t(width) * depth * kCell);
    if (!at) return false;
    const float most = std::bit_cast<float>(argument(c, m, 1)) * number(m, kSteepest);
    std::array<std::array<int32_t, 2>, 8> round;
    for (uint32_t k = 0; k < 8; ++k) round[k] = {int32_t(rt::ld32(m, kRound + 8 * k, 0)), int32_t(rt::ld32(m, kRound + 8 * k + 4, 0))};
    int32_t x = 0, z = 0;
    for (int32_t k = 0; k < count; ++k) {
        uint8_t* const cell = at + size_t(k) * kCell;
        const int32_t height = read<int16_t>(cell + kHeight);
        uint8_t level = 0;
        for (uint32_t side = 0; side < 8; ++side) {
            const int32_t to_x = x + round[side][0], to_z = z + round[side][1];
            if (to_x < 0 || to_x >= int32_t(width) || to_z < 0 || to_z >= int32_t(depth)) continue;
            const int32_t other = read<int16_t>(at + size_t(to_z * int32_t(width) + to_x) * kCell + kHeight);
            if (most > float(std::abs(other - height))) level |= uint8_t(1u << side);
        }
        cell[kLevel] = level;
        if (++x == int32_t(width)) x = 0, ++z;
    }
    return returned(c, m);
}

// ---- A cloth's springs

// 0x10B1F0(how many points; eax: the points; ecx: the cloth) makes a cloth
// that moves of a mesh: its points are gathered into the cells of a box of
// about four by four by four, the middle of each cell's a point of the cloth,
// after four that hold it; springs go between those near each other. It looked
// at every point of the mesh for every cell.
constexpr uint32_t kSprings = 0x10B1F0;
constexpr uint32_t kAllocate = 0xF72D0, kGrow = 0x662A0, kMakeCloth = 0x10B160, kHeapOf = 0xF7100, kFree = 0x14D360, kHeapAllocate = 0x14E872,
                   kHeapSize = 0x14DED0, kSortSprings = 0x1024A0;
constexpr uint32_t kHeap = 0x507808, kHeaps = 0x507834, kHeapStep = 0x30;  // which heap is in use, and their handles
constexpr uint32_t kClothPoint = 0x30, kSpring = 0x1C;
constexpr size_t kMostCells = 16;     // along a side (five, but for a mesh this doesn't expect)
constexpr float kFarthest = 100'000;  // of a mesh's numbers

// A side of the box: where its cells begin, and how long one is.
struct Side {
    std::array<float, kMostCells> from;
    size_t cells = 0;
    float step = 0;

    bool set(const rt::Mem& m, float least, float most) {
        const float all = most - least, half = number(m, 0x32B0F4);
        step = all * number(m, 0x32B104);
        if (half > step) step = half;
        if (step >= all) step = all * number(m, 0x32B4E8);
        for (float at = least; most > at; at += step) {
            if (cells == from.size()) return false;
            from[cells++] = at;
        }
        return true;
    }
    // The cells a number lies in, a bit each: both ends count, so it can be two.
    uint32_t holding(float v) const {
        uint32_t in = 0;
        for (size_t k = 0; k < cells; ++k) in |= uint32_t(v >= from[k] && from[k] + step >= v) << k;
        return in;
    }
    uint32_t holding_first(float v) const {  // the mesh's first point: not the far end
        uint32_t in = 0;
        for (size_t k = 0; k < cells; ++k) in |= uint32_t(v >= from[k] && from[k] + step > v) << k;
        return in;
    }
};

using Point = std::array<float, 3>;
struct Gathered {
    Point sum{};
    int32_t points = 0;
};

// The mesh's points added up cell by cell, in their order; a cell that holds
// the first of them has none. False for a mesh this doesn't expect.
bool gather(const rt::Mem& m, const uint8_t* mesh, uint32_t n, std::array<Side, 3>& sides, std::vector<Gathered>& cells) {
    const auto point = [&](uint32_t k) { return read<Point>(mesh + size_t(k) * 12); };
    Point least = point(1), most = least;
    for (uint32_t k = 0; k < n; ++k) {
        const Point p = point(k);
        for (size_t side = 0; side < 3; ++side) {
            if (!(std::abs(p[side]) < kFarthest)) return false;
            if (!k) continue;  // (the box is that of the others)
            if (least[side] > p[side]) least[side] = p[side];
            if (p[side] > most[side]) most[side] = p[side];
        }
    }
    for (size_t side = 0; side < 3; ++side)
        if (!sides[side].set(m, least[side], most[side])) return false;
    const size_t row = sides[0].cells, layer = row * sides[1].cells;
    cells.assign(layer * sides[2].cells, {});
    const auto each = [&](const std::array<uint32_t, 3>& in, auto&& what) {
        for (uint32_t z = in[2]; z; z &= z - 1)
            for (uint32_t y = in[1]; y; y &= y - 1)
                for (uint32_t x = in[0]; x; x &= x - 1)
                    what(cells[size_t(std::countr_zero(z)) * layer + size_t(std::countr_zero(y)) * row + size_t(std::countr_zero(x))]);
    };
    for (uint32_t k = 1; k < n; ++k) {
        const Point p = point(k);
        each({sides[0].holding(p[0]), sides[1].holding(p[1]), sides[2].holding(p[2])}, [&](Gathered& g) {
            for (size_t side = 0; side < 3; ++side) g.sum[side] += p[side];
            ++g.points;
        });
    }
    const Point p = point(0);
    each({sides[0].holding_first(p[0]), sides[1].holding_first(p[1]), sides[2].holding_first(p[2])}, [](Gathered& g) { g.points = 0; });
    return true;
}

bool springs(rt::Context& c, const rt::Mem& m) {
    const uint32_t n = argument(c, m, 0), cloth = c.ecx;
    const uint8_t* const mesh = n >= 2 && n <= 0x10000 ? bytes_at(c, c.eax, uint64_t(n) * 12) : nullptr;
    std::array<Side, 3> sides;
    std::vector<Gathered> cells;
    if (!mesh || !gather(m, mesh, n, sides, cells)) return false;

    // From here on it is done, and memory asked for as the game does.
    const uint32_t entry = c.esp, ebx = c.ebx, ebp = c.ebp, esi = c.esi, edi = c.edi, cw = c.fpcw;
    c.esp -= 0x7C;  // (the function's own stack: what it calls has its where it was)
    const auto call = [&](uint32_t fn, std::initializer_list<uint32_t> args) {
        call_guest(c, fn, args);
        return c.eax;
    };
    const auto handle = [&](uint32_t heap) {
        const uint32_t h = rt::ld32(m, kHeaps + heap * kHeapStep, 0);
        return h ? h : rt::ld32(m, 0x24, 0);
    };
    const auto release = [&](uint32_t block) {  // with the heap it came from in use
        c.edi = block;
        const uint32_t from = call(kHeapOf, {}), before = rt::ld32(m, kHeap, 0), h = handle(from);
        rt::st32(m, kHeap, from, 0);
        call(kFree, {h, 0, block});
        rt::st32(m, kHeap, before, 0);
    };

    // A list of points, for two at first.
    uint32_t list = call(kAllocate, {0x28});
    rt::st32(m, list + 4, list + 0x10, 0), rt::st32(m, list + 8, list + 0x10, 0);
    rt::st16(m, list, 12, 0), rt::st16(m, list + 2, 2, 0);
    rt::st32(m, list + 0xC, list + 0x28, 0);
    const auto add = [&](const std::array<uint32_t, 3>& p) {
        if (rt::ld32(m, list + 8, 0) == rt::ld32(m, list + 0xC, 0)) c.eax = list, list = call(kGrow, {});
        const uint32_t to = rt::ld32(m, list + 8, 0);
        rt::st32(m, list + 8, to + rt::ld16(m, list, 0), 0);
        for (uint32_t k = 0; k < 3; ++k) rt::st32(m, to + 4 * k, p[k], 0);
    };
    const Point first = read<Point>(mesh);
    const float aside = number(m, 0x32B10C);
    const auto bits = [](float v) { return std::bit_cast<uint32_t>(v); };
    add({bits(first[0]), bits(first[1]), bits(first[2])});
    add({bits(first[0] + aside), bits(first[1]), bits(first[2])});
    add({bits(first[0]), bits(first[1] + aside), bits(first[2])});
    add({bits(first[0]), bits(first[1]), bits(first[2] + aside)});
    for (const Gathered& g : cells) {
        if (!g.points) continue;
        const double part = rt::fdiv<1u>(cw, 1.0, double(g.points));
        const auto mean = [&](float sum) { return rt::fst32(cw, rt::fmul<3u>(cw, double(sum), part)); };
        add({mean(g.sum[0]), mean(g.sum[1]), mean(g.sum[2])});
    }

    // The cloth, with room for a spring between any two.
    const uint32_t begin = rt::ld32(m, list + 4, 0), points = (rt::ld32(m, list + 8, 0) - begin) / rt::ld16(m, list, 0);
    c.edi = points, c.ebx = (points + 1) * points >> 1, c.esi = cloth;
    call(kMakeCloth, {});
    const uint32_t at = rt::ld32(m, cloth + 4, 0), all_springs = rt::ld32(m, cloth + 0x14, 0);
    uint8_t* const made = bytes_at(c, at, uint64_t(points) * kClothPoint);
    uint8_t* const spring = bytes_at(c, all_springs, uint64_t((points + 1) * points >> 1) * kSpring);
    if (!made || !spring) rt::trap(kSprings, "a cloth without memory");
    std::vector<Point> place(points);
    for (uint32_t k = 0; k < points; ++k) {
        uint8_t* const p = made + size_t(k) * kClothPoint;
        for (uint32_t w = 0; w < 3; ++w) write(p + 4 * w, rt::ld32(m, begin + 12 * k + 4 * w, 0));
        place[k] = read<Point>(p);
        write(p + 0xC, place[k]);
        write(p + 0x18, 0.0f), write(p + 0x1C, number(m, 0x32B4E4)), write(p + 0x20, 0.0f), write(p + 0x24, number(m, 0x32B0F8));
        p[0x28] = 0;
    }
    release(list);

    // How many of the marked springs hold each point.
    const uint32_t heap = rt::ld32(m, kHeap, 0), held = call(kHeapAllocate, {handle(heap), 0, points + 4});
    if (held) {
        const uint32_t tag = call(kHeapSize, {handle(heap), 0, held}) + held - 4;
        rt::st16(m, tag, 0x1234, 0);
        rt::st8(m, tag + 2, rt::ld8(m, rt::ld32(m, kHeaps + heap * kHeapStep, 0) ? kHeaps - 4 + heap * kHeapStep : 0x20, 0), 0);
    }
    uint8_t* const holds = bytes_at(c, held, points);
    if (!holds) rt::trap(kSprings, "a cloth's points without memory");
    std::memset(holds, 0, points);

    // Springs: of all pairs not in one place, every so manieth; and all those
    // of the first four, which hold the cloth, but for the first with the rest.
    const int32_t every = points <= 0x10 ? 1 : points <= 0x20 ? 2 : points > 0x28 ? 6 : 3;
    int32_t pair = 0;
    uint32_t count = rt::ld32(m, cloth + 8, 0);
    for (uint32_t a = 0; a + 1 < points; ++a) {
        const Point p = place[a];
        const bool holder = a - 1 < 3;
        for (uint32_t b = a + 1; b < points; ++b) {
            const Point& q = place[b];
            const float x = p[0] - q[0], y = p[1] - q[1], z = p[2] - q[2];
            if (!(z * z + y * y + x * x > 0)) continue;
            const bool one = pair == 0 || holder || b < 4;
            if (++pair == every) pair = 0;
            if (!one) continue;
            const double dx = rt::fsub<1u>(cw, double(p[0]), double(q[0])), dy = rt::fsub<1u>(cw, double(p[1]), double(q[1])),
                         dz = rt::fsub<1u>(cw, double(p[2]), double(q[2]));
            const double squared = rt::fadd<3u>(cw, rt::fadd<3u>(cw, rt::fmul<3u>(cw, dz, dz), rt::fmul<3u>(cw, dy, dy)), rt::fmul<3u>(cw, dx, dx));
            const float length = std::bit_cast<float>(rt::fst32(cw, rt::fsqrt<1u>(cw, squared)));
            uint8_t* const s = spring + size_t(count++) * kSpring;
            write(s, a), write(s + 4, b);
            write(s + 0x10, length), write(s + 0x14, number(m, 0x32B0F8) / (length * length)), write(s + 0x18, length * length);
        }
    }
    rt::st32(m, cloth + 8, count, 0);
    c.eax = cloth;
    call(kSortSprings, {});

    const uint32_t points_now = rt::ld32(m, cloth, 0), still = rt::ld32(m, cloth + 0x24, 0);
    for (uint32_t k = 0; k < points_now; ++k)
        for (uint32_t w = 0; w < 3; ++w) rt::st32(m, still + 12 * k + 4 * w, rt::ld32(m, at + kClothPoint * k + 4 * w, 0), 0);

    // Marked: springs between points whose cells touch, but for the holding
    // ones, until each point has a few; then those of points left without.
    const float two = number(m, 0x32B110);
    const Point near{sides[0].step * two, sides[1].step * two, sides[2].step * two};
    uint8_t* const marks = bytes_at(c, rt::ld32(m, cloth + 0x2C, 0), count);
    if (!marks) rt::trap(kSprings, "a cloth's springs without memory");
    const auto ends = [&](uint32_t k) { return read<std::array<uint32_t, 2>>(spring + size_t(k) * kSpring); };
    const auto loose = [](uint32_t a) { return a == 0 || a > 3; };
    for (uint32_t k = 0; k < count; ++k) {
        const auto [a, b] = ends(k);
        marks[k] = 0;
        if (loose(a) && loose(b)) {
            const Point &p = place[a], &q = place[b];
            if (near[0] > std::abs(p[0] - q[0]) && near[1] > std::abs(p[1] - q[1]) && near[2] > std::abs(p[2] - q[2]) &&
                ((holds[a] <= 3 && holds[b] <= 5) || (holds[b] <= 3 && holds[a] <= 5)))
                marks[k] = 1, ++holds[a], ++holds[b];
        }
        for (uint32_t w = 1; w <= 3; ++w)
            if ((a == 0 && b == w) || (a == w && b == 0)) rt::st32(m, cloth + 0x1B8 + 4 * w, k, 0);
    }
    for (uint32_t k = 0; k < count; ++k) {
        const auto [a, b] = ends(k);
        if (!marks[k] && loose(a) && loose(b) && (holds[a] <= 1 || holds[b] <= 1)) marks[k] = 1, ++holds[a], ++holds[b];
    }
    release(held);

    c.esp = entry, c.ebx = ebx, c.ebp = ebp, c.esi = esi, c.edi = edi;
    return returned(c, m);
}

// ---- A line against a mesh's triangles

// 0x551A0(the mesh's points, where the line begins, how it goes, where the
// normal goes, which kinds of triangle count, which don't, where it says how
// far along; eax: how many triangles and where, 20 bytes each: its three
// points and at +0x0C its kind) shortens the line to each triangle it goes
// through from the front (0x103400) and returns the last of them, the nearest
// so far, or 0. The floor's cells are laid out with a line for each, and
// people and things ask in play. Of two NaNs which comes out may differ.
constexpr uint32_t kThrough = 0x551A0, kTriangle = 20, kOverRoot = 0x1534C0;
constexpr uint32_t kBarriers = 0xC4000;  // kinds that count unless they are all left out

bool through(rt::Context& c, const rt::Mem& m) {
    const uint32_t count = rt::ld32(m, c.eax, 0), first = rt::ld32(m, c.eax + 4, 0);
    if (count > c.mem_size / kTriangle) return false;
    const uint8_t* const list = count ? bytes_at(c, first, uint64_t(count) * kTriangle) : nullptr;
    if (count && !list) return false;
    const uint32_t points = argument(c, m, 0), normal = argument(c, m, 3), wanted = argument(c, m, 4), without = argument(c, m, 5), far = argument(c, m, 6);
    const uint32_t from_at = argument(c, m, 1), way_at = argument(c, m, 2);
    using Vec = std::array<float, 3>;
    const auto vec = [&](uint32_t at) { return Vec{number(m, at), number(m, at + 4), number(m, at + 8)}; };
    const auto put = [&](uint32_t at, float v) { rt::st32(m, at, std::bit_cast<uint32_t>(v), 0); };
    const auto less = [](const Vec& a, const Vec& b) { return Vec{a[0] - b[0], a[1] - b[1], a[2] - b[2]}; };
    if (!count) return c.eax = 0, returned(c, m);
    const float least = number(m, 0x32B27C), one = number(m, 0x32B0F8), none = number(m, 0x32B100);
    const Vec from = vec(from_at);
    Vec way = vec(way_at);
    uint32_t met = 0;
    for (uint32_t k = 0; k < count; ++k) {
        const auto t = read<std::array<uint32_t, 4>>(list + size_t(k) * kTriangle);
        const uint32_t kind = t[3];
        if (!(kind & wanted) || ((without & ~kBarriers) && (kind & without)) || ((kind & kBarriers) && !(~without & kind & kBarriers))) continue;
        const Vec corner = vec(points + t[0] * 12), a = less(vec(points + t[1] * 12), corner), b = less(vec(points + t[2] * 12), corner);
        const float px = way[1] * b[2] - way[2] * b[1], py = way[2] * b[0] - way[0] * b[2], pz = way[0] * b[1] - way[1] * b[0];
        const float facing = py * a[1] + pz * a[2] + a[0] * px;
        if (least > facing) continue;
        const Vec s = less(from, corner);
        const float u = s[2] * pz + s[1] * py + s[0] * px;
        if (0.0f > u || u > facing) continue;
        const float qx = s[1] * a[2] - s[2] * a[1], qy = s[2] * a[0] - s[0] * a[2], qz = s[0] * a[1] - s[1] * a[0];
        const float v = way[1] * qy + way[2] * qz + way[0] * qx;
        if (0.0f > v || v + u > facing) continue;
        const float along = (qz * b[2] + qy * b[1] + b[0] * qx) / facing;
        put(far, along);  // (also of one it misses)
        if (0.0f > along || along > one) continue;
        met = first + k * kTriangle;
        for (uint32_t w = 0; w < 3; ++w) put(way_at + 4 * w, way[w] * along);
        way = vec(way_at);
        const Vec across{b[2] * a[1] - b[1] * a[2], b[0] * a[2] - b[2] * a[0], b[1] * a[0] - a[1] * b[0]};
        for (uint32_t w = 0; w < 3; ++w) put(normal + 4 * w, across[w]);
        const float squared = across[0] * across[0] + across[1] * across[1] + across[2] * across[2];
        if (squared != none) {
            // One over its length, by the game's own table (left on the x87).
            const uint32_t eax = c.eax, ecx = c.ecx, top = c.ftop, tags = c.ftag;
            call_guest(c, kOverRoot, {std::bit_cast<uint32_t>(squared)});
            const double by = c.st[c.ftop & 7];
            for (uint32_t w = 0; w < 3; ++w) rt::st32(m, normal + 4 * w, rt::fst32(c.fpcw, rt::fmul_m32(c.fpcw, by, rt::ld32(m, normal + 4 * w, 0))), 0);
            c.eax = eax, c.ecx = ecx, c.ftop = top, c.ftag = tags;
        }
        if (number(m, far) == none) break;
    }
    c.eax = met;
    return returned(c, m);
}

bool ours() {
    const auto* settings = d3d_config().settings;
    return settings && settings->frame_rate != platform::Settings::FrameRate::Original && (!clock::is_virtual() || self_playing());  // (as cloth.cpp)
}

}  // namespace

bool scene_setup_instead(rt::Context& c, uint32_t fn) {
    if (!ours()) return false;
    const rt::Mem m{c.mem, c.mem_size};
    switch (fn) {
        case kByName: return by_name(c, m);
        case kPartByName: return part_by_name(c, m);
        case kSteps: return steps(c, m);
        case kSprings: return springs(c, m);
        case kThrough: return through(c, m);
        default: return false;
    }
}

}  // namespace qilin::host
