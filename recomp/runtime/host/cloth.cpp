// The cloths' heaviest loops, done here in place of the lifted ones with the
// same results, bit for bit (rt::before_entry, rt::after_return, which qilin
// lift hooks from game.hpp's kClothHooks). Curtains, flags, webs and the
// clothes of some ghouls are points joined by springs, moved several times a
// frame: 13 to 20% of the game's thread in a furnished room or a fight.
//
// Each hook does the work and has the lifted function find nothing to go
// through, so its registers and stack are its own as ever; what is taken away
// for that is put back at its return. With frame_rate = original, and in
// virtual time, which the lifted loops spend, they run as they are.
//
// A cloth: points at +0x04 (48 bytes each: where it is, where it was at
// +0x0C, held in place if the byte at +0x28 is set), how many springs at
// +0x08, those between two free points at +0x10, the springs at +0x14 (28
// bytes each).
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <utility>

#include "clock.hpp"
#include "four_floats.hpp"
#include "guest.hpp"
#include "host.hpp"
#include "settings.hpp"

namespace qilin::host {
namespace {

constexpr uint32_t kPoint = 48, kSpring = 28, kHeld = 0x28;
constexpr uint32_t kOne = 0x32B0F8, kTwo = 0x32B110, kHalf = 0x32B0F4;

float ldf(const rt::Mem& m, uint32_t at) { return std::bit_cast<float>(rt::ld32(m, at, 0)); }
void stf(const rt::Mem& m, uint32_t at, float v) { rt::st32(m, at, std::bit_cast<uint32_t>(v), 0); }

struct Vec {
    float x, y, z;
};
Vec vec(const rt::Mem& m, uint32_t at) { return {ldf(m, at), ldf(m, at + 4), ldf(m, at + 8)}; }
void set(const rt::Mem& m, uint32_t at, const Vec& v) { stf(m, at, v.x), stf(m, at + 4, v.y), stf(m, at + 8, v.z); }
bool in_memory(const rt::Mem& m, uint32_t at, uint64_t n) { return at && at + n <= m.size; }

// Four points' places, a coordinate each.
struct Places {
    Four x, y, z, rest;
};
Places places(const float* const (&p)[4]) {
    Places r{load_four(p[0]), load_four(p[1]), load_four(p[2]), load_four(p[3])};
    transpose(r.x, r.y, r.z, r.rest);
    return r;
}

// Words of a cloth changed while the lifted function runs, and what they were.
template <size_t N>
struct Lent {
    std::array<std::pair<uint32_t, uint32_t>, N> words{};
    size_t n = 0;
    void lend(const rt::Mem& m, uint32_t at, uint32_t now) {
        words[n++] = {at, rt::ld32(m, at, 0)};
        rt::st32(m, at, now, 0);
    }
    void give_back(const rt::Mem& m) {
        while (n) --n, rt::st32(m, words[n].first, words[n].second, 0);
    }
};

// ---- The springs (0x102280, edi the cloth)

// Each spring in turn moves its two points towards its length, the next one
// from where that left them, so there is an order and no doing four at once.
// The function has two ways; the byte at +0x19 chooses this one, without a
// square root.
constexpr uint32_t kSprings = 0x102280;
thread_local Lent<2> t_springs;

void springs(const rt::Mem& m, uint32_t cloth) {
    if (!rt::ld8(m, cloth + 0x19, 0) || t_springs.n) return;
    const uint32_t points = rt::ld32(m, cloth + 4, 0), all = rt::ld32(m, cloth + 8, 0), free = rt::ld32(m, cloth + 0x10, 0);
    const uint32_t first = rt::ld32(m, cloth + 0x14, 0);
    if (!in_memory(m, first, uint64_t(std::max(all, free)) * kSpring)) return;
    const float one = ldf(m, kOne), two = ldf(m, kTwo);
    for (uint32_t k = 0, at = first; k < free; ++k, at += kSpring) {
        const uint32_t a = rt::ld32(m, at + 8, 0), b = rt::ld32(m, at + 12, 0);
        const float length = ldf(m, at + 0x18);  // squared
        const Vec from = vec(m, a), to = vec(m, b);
        const float x = to.x - from.x, y = to.y - from.y, z = to.z - from.z;
        const float now = x * x + z * z + y * y;
        const float by = (now - length) / ((length + now) * two);
        const Vec move{x * by, y * by, z * by};
        set(m, a, {from.x + move.x, from.y + move.y, from.z + move.z});
        if (a != b) set(m, b, {to.x - move.x, to.y - move.y, to.z - move.z});
        else set(m, b, {ldf(m, b) - move.x, ldf(m, b + 4) - move.y, ldf(m, b + 8) - move.z});
    }
    // Those with a point held in place: the other one goes to its distance (0x101F10).
    for (uint32_t k = free, at = first + free * kSpring; k < all; ++k, at += kSpring) {
        uint32_t held = points + rt::ld32(m, at, 0) * kPoint, moved = points + rt::ld32(m, at + 4, 0) * kPoint;
        if (!rt::ld8(m, held + kHeld, 0)) {
            std::swap(held, moved);
            if (!rt::ld8(m, held + kHeld, 0)) continue;
        }
        const float length = ldf(m, at + 0x10);
        const Vec from = vec(m, held), to = vec(m, moved);
        const float x = to.x - from.x, y = to.y - from.y, z = to.z - from.z;
        const float by = two / ((x * x + z * z + y * y) * (one / (length * length)) + one);
        set(m, moved, {x * by + from.x, y * by + from.y, z * by + from.z});
    }
    t_springs.lend(m, cloth + 8, 0);  // no springs
    t_springs.lend(m, cloth + 0x18, rt::ld32(m, cloth + 0x18, 0) & ~0xFF00u);  // and the way that asks for no others
}

// ---- The springs against a room's triangles (0x10C340)

// esi the cloth, [esp + 4] up to twelve triangles near it (40 bytes each: its
// corners' addresses, its normal at +0x0C) and [esp + 8] how many. Each
// spring whose byte in the list at +0x2C is set is a line from one point to
// the other (0x10C100): the first triangle it goes through from the front,
// seen from its first point or else from its second (0x103400), puts the
// point behind it back in front. Returns the triangle the last of them met, or 0.
constexpr uint32_t kAgainstRoom = 0x10C340, kTriangle = 40, kMostTriangles = 16;
thread_local Lent<1> t_against;
thread_local uint32_t t_met = 0;

struct Triangles {
    struct Group {
        Places corner, one, two;  // the first corner, and the sides from it to the others
    };
    std::array<Group, kMostTriangles / 4> group;
    std::array<uint32_t, kMostTriangles / 4> used;  // bit n: lane n is a triangle
    size_t groups = 0;
};

struct Meeting {
    uint32_t triangle;
    bool from_second;
    float along;
};

// 0x103400 for a group: the lanes not met by the line from `o` along `d`, and how far along the others are.
FourMask missed(const Triangles::Group& t, const Vec& o, const Vec& d, Four least, Four one, Four& along) {
    const Four dx = four(d.x), dy = four(d.y), dz = four(d.z), none = four(0.0f);
    const Four px = dy * t.two.z - dz * t.two.y, py = dz * t.two.x - dx * t.two.z, pz = dx * t.two.y - dy * t.two.x;
    const Four facing = py * t.one.y + pz * t.one.z + px * t.one.x;
    FourMask miss = least > facing;
    if (bits(miss) == 15) return miss;
    const Four sx = four(o.x) - t.corner.x, sy = four(o.y) - t.corner.y, sz = four(o.z) - t.corner.z;
    const Four u = sz * pz + sy * py + sx * px;
    miss = miss | (none > u) | (u > facing);
    if (bits(miss) == 15) return miss;
    const Four qx = sy * t.one.z - sz * t.one.y, qy = sz * t.one.x - sx * t.one.z, qz = sx * t.one.y - sy * t.one.x;
    const Four v = dy * qy + dz * qz + dx * qx;
    miss = miss | (none > v) | (v + u > facing);
    along = (qz * t.two.z + qy * t.two.y + t.two.x * qx) / facing;
    return miss | (none > along) | (along > one);
}

bool meets(const Triangles& all, const Vec& a, const Vec& b, Four least, Four one, Meeting& met) {
    const Vec there{b.x - a.x, b.y - a.y, b.z - a.z}, back{a.x - b.x, a.y - b.y, a.z - b.z};
    for (size_t g = 0; g < all.groups; ++g) {
        Four along_there = four(0.0f), along_back = four(0.0f);
        const uint32_t first = ~bits(missed(all.group[g], a, there, least, one, along_there)) & all.used[g];
        const uint32_t second = ~bits(missed(all.group[g], b, back, least, one, along_back)) & all.used[g];
        if (!(first | second)) continue;
        const uint32_t lane = uint32_t(std::countr_zero(first | second));
        float along[4];
        met.from_second = !(first >> lane & 1);
        store_four(along, met.from_second ? along_back : along_there);
        met.triangle = uint32_t(g * 4 + lane), met.along = along[lane];
        return true;
    }
    return false;
}

struct Answer {
    float apart, far, most, rubbed;  // [0x32B250], [0x32B350], [0x32B174], [0x32B248]
};
// The point at `at` put back in front of the triangle met at `place`, its
// normal `n`; where it was (what gives it its speed) changed so that it
// loses speed, the more the further it had to be moved.
void put_back(const rt::Mem& m, uint32_t at, const Vec& place, const Vec& n, const Answer& k) {
    const Vec p = vec(m, at), was = vec(m, at + 12);
    const float by = ((place.z - p.z) * n.z + (place.y - p.y) * n.y + (place.x - p.x) * n.x) / (n.z * n.z + n.y * n.y + n.x * n.x);
    const Vec now{n.x * k.apart + (p.x + n.x * by), n.y * k.apart + (p.y + n.y * by), n.z * k.apart + (p.z + n.z * by)};
    const Vec speed{now.x - was.x, now.y - was.y, now.z - was.z};
    const float into = speed.z * n.z + speed.y * n.y + speed.x * n.x;
    const Vec across{into * n.x, into * n.y, into * n.z};
    const float dx = p.x - now.x, dy = p.y - now.y, dz = p.z - now.z;
    float keep = k.far / (dz * dz + dy * dy + dx * dx);
    if (keep > k.most) keep = k.most;
    set(m, at + 12, {now.x - ((speed.x - across.x) * keep + across.x * k.rubbed), now.y - ((speed.y - across.y) * keep + across.y * k.rubbed),
                     now.z - ((speed.z - across.z) * keep + across.z * k.rubbed)});
    set(m, at, now);
}

void against_room(const rt::Mem& m, uint32_t esp, uint32_t cloth) {
    t_met = 0;
    if (t_against.n) return;
    const uint32_t list = rt::ld32(m, esp + 4, 0), n = rt::ld32(m, esp + 8, 0), count = rt::ld32(m, cloth + 8, 0);
    const uint32_t points = rt::ld32(m, cloth + 4, 0), springs_at = rt::ld32(m, cloth + 0x14, 0), chosen = rt::ld32(m, cloth + 0x2C, 0);
    if (!count || int32_t(n) < 0 || n > kMostTriangles) return;
    if (!in_memory(m, springs_at, uint64_t(count) * kSpring) || !in_memory(m, chosen, count)) return;
    Triangles all;
    const uint64_t cloth_ends = points + uint64_t(rt::ld32(m, cloth, 0)) * kPoint;
    for (uint32_t from = 0; from < n; from += 4) {
        float corners[3][4][4] = {};
        uint32_t used = 0;
        for (uint32_t k = from; k < std::min(n, from + 4); ++k) {
            used |= 1u << (k - from);
            for (uint32_t c = 0; c < 3; ++c) {
                const uint32_t corner = rt::ld32(m, list + k * kTriangle + c * 4, 0);
                if (corner < cloth_ends && uint64_t(corner) + 12 > points) return;  // (its own points: they move as it goes)
                const Vec v = vec(m, corner);
                corners[c][k - from][0] = v.x, corners[c][k - from][1] = v.y, corners[c][k - from][2] = v.z;
            }
        }
        const auto corner = [&](size_t c) { return places({corners[c][0], corners[c][1], corners[c][2], corners[c][3]}); };
        Triangles::Group& g = all.group[all.groups];
        const Places b = corner(1), c = corner(2);
        g.corner = corner(0);
        g.one = {b.x - g.corner.x, b.y - g.corner.y, b.z - g.corner.z, b.rest};
        g.two = {c.x - g.corner.x, c.y - g.corner.y, c.z - g.corner.z, c.rest};
        all.used[all.groups++] = used;
    }
    const Four least = four(ldf(m, 0x32B27C)), one = four(ldf(m, kOne));
    const Answer answer{ldf(m, 0x32B250), ldf(m, 0x32B350), ldf(m, 0x32B174), ldf(m, 0x32B248)};
    for (uint32_t k = 0; k < count && all.groups; ++k) {
        if (!rt::ld8(m, chosen + k, 0)) continue;
        t_met = 0;
        const uint32_t first = points + rt::ld32(m, springs_at + k * kSpring, 0) * kPoint,
                       second = points + rt::ld32(m, springs_at + k * kSpring + 4, 0) * kPoint;
        const Vec a = vec(m, first), b = vec(m, second);
        Meeting met{};
        if (!meets(all, a, b, least, one, met)) continue;
        t_met = list + met.triangle * kTriangle;
        const float t = met.along;
        const Vec place = met.from_second ? Vec{(a.x - b.x) * t + b.x, (a.y - b.y) * t + b.y, (a.z - b.z) * t + b.z}
                                          : Vec{(b.x - a.x) * t + a.x, (b.y - a.y) * t + a.y, (b.z - a.z) * t + a.z};
        put_back(m, met.from_second ? first : second, place, vec(m, t_met + 12), answer);
    }
    t_against.lend(m, cloth + 8, 0);
}

// ---- A cloth of rows and columns against people and the planes round it (0x114910)

// [esp + 4] the cloth, its rows at +0x30 and columns at +0x32 (16 bits each);
// the planes from [[cloth + 0x150] + 4] to [... + 8], 64 bytes each. The
// function first looks who stands near, the player and the nearest other, and
// leaves a rounded line (two ends and how thick) for each; then each point is
// kept out of the other's, the player's, a ball at the end of the player's
// (0x1025E0, 0x102860), and out of each plane in turn. No point has to do with
// another, so it finds a cloth of no rows and the points all come after, four
// at once; the few that are moved by somebody one at a time.
// Where nobody is near (it then returns 0) the products with the planes are
// added up in another order.
constexpr uint32_t kAgainstPlanes = 0x114910, kPlane = 64, kRowsColumns = 0x30;
constexpr uint32_t kPlayersLine = 0x50E3B8, kOthersLine = 0x50E3F8;  // an end, the other, how thick
constexpr uint32_t kMostPoints = 0x7FFF;                              // (counted in 16 bits there)
thread_local Lent<1> t_planes;
thread_local uint32_t t_planes_cloth = 0;

float times_and(float a, float b, float c) {  // a * b + c, as mulss and addss
    return std::bit_cast<float>(rt::addss(rt::mulss(std::bit_cast<uint32_t>(a), std::bit_cast<uint32_t>(b)), std::bit_cast<uint32_t>(c)));
}

// D3DX's normalize in place (0x184F99), on the x87: a length of one is left
// as it is, and one of nearly nothing becomes nothing.
void normalize(Vec& v, uint32_t cw) {
    const uint32_t x = std::bit_cast<uint32_t>(v.x), y = std::bit_cast<uint32_t>(v.y), z = std::bit_cast<uint32_t>(v.z);
    const double dx = rt::fld32(x), dy = rt::fld32(y), dz = rt::fld32(z);
    const uint32_t squared = rt::fst32(cw, rt::fadd<3u>(cw, rt::fadd<3u>(cw, rt::fmul<3u>(cw, dx, dx), rt::fmul<3u>(cw, dy, dy)), rt::fmul<3u>(cw, dz, dz)));
    const double over = rt::fsub_m32<1u>(cw, rt::fld32(squared), std::bit_cast<uint32_t>(1.0f));
    if (over >= double(std::bit_cast<float>(0xB727C5ACu)) && over <= double(std::bit_cast<float>(0x3727C5ACu))) return;  // (1e-5)
    if (!(std::bit_cast<float>(squared) > std::bit_cast<float>(0x2EDBE6FEu))) {  // (1e-10)
        v = {0.0f, 0.0f, 0.0f};
        return;
    }
    const uint32_t length = rt::fst32(cw, rt::fsqrt<1u>(cw, rt::fld32(squared)));
    const double by = rt::fdiv_m32<1u>(cw, 1.0, length), by32 = rt::fld32(rt::fst32(cw, by));
    v = {std::bit_cast<float>(rt::fst32(cw, rt::fmul_m32<1u>(cw, by32, x))), std::bit_cast<float>(rt::fst32(cw, rt::fmul_m32<1u>(cw, by32, y))),
         std::bit_cast<float>(rt::fst32(cw, rt::fmul_m32<1u>(cw, by, z)))};
}

struct RoundedLine {
    Vec a, b, d;  // d: from b to a
    float thick, squared, length2, aa, ab, half;
    RoundedLine(const rt::Mem& m, uint32_t at)
        : a(vec(m, at)), b(vec(m, at + 12)), d{a.x - b.x, a.y - b.y, a.z - b.z}, thick(ldf(m, at + 24)), squared(thick * thick),
          length2(d.z * d.z + d.x * d.x + d.y * d.y), aa(a.x * a.x + a.y * a.y + a.z * a.z), ab(a.x * b.x + b.z * a.z + b.y * a.y), half(ldf(m, kHalf)) {}

    // Of four points, those inside it (0x1025E0 as far as its last test).
    uint32_t inside(const Places& p, Four one) const {
        if (length2 == 0) return 0;
        const Four none = four(0.0f);
        const Four along = (four(aa) - (p.z * four(d.z) + p.y * four(d.y) + p.x * four(d.x)) - four(ab)) / four(length2), back = none - along;
        const Four x = four(a.x) + four(d.x) * back - p.x, y = four(a.y) + four(d.y) * back - p.y, z = four(d.z) * back + four(a.z) - p.z;
        // (0 <= along <= 1; one that is no number is no distance either)
        return bits(four(squared) > z * z + y * y + x * x) & ~bits((none > along) | (along > one));
    }
    // One of those: straight away from the line's nearest point to its
    // surface, or by less past the end that is nearer.
    void out_of(Vec& p, uint32_t cw) const {
        const float along = (aa - (p.z * d.z + p.y * d.y + p.x * d.x) - ab) / length2, back = 0.0f - along;
        const Vec at{a.x + d.x * back, a.y + d.y * back, d.z * back + a.z}, &end = along > half ? a : b;
        const Vec to{end.x - at.x, end.y - at.y, end.z - at.z};
        // How deep: 0x146CE0, on the x87.
        const auto apart = [&](float c, float q) { return rt::fsub_m32<1u>(cw, rt::fld32(std::bit_cast<uint32_t>(c)), std::bit_cast<uint32_t>(q)); };
        const double x = apart(at.x, p.x), y = apart(at.y, p.y), z = apart(at.z, p.z);
        const double away = rt::fsqrt<1u>(cw, rt::fadd<3u>(cw, rt::fadd<3u>(cw, rt::fmul<3u>(cw, z, z), rt::fmul<3u>(cw, x, x)), rt::fmul<3u>(cw, y, y)));
        const float deep = std::bit_cast<float>(rt::fst32(cw, rt::fsubr_m32<1u>(cw, away, std::bit_cast<uint32_t>(thick))));
        if (deep * deep > to.z * to.z + to.y * to.y + to.x * to.x) {
            p = {p.x + to.x, p.y + to.y, p.z + to.z};
            return;
        }
        Vec n{p.x - at.x, p.y - at.y, p.z - at.z};
        normalize(n, cw);
        p = {times_and(n.x, thick, at.x), times_and(n.y, thick, at.y), times_and(n.z, thick, at.z)};
    }
    // The ball at b (0x102860). A point right in its middle ends up at
    // nought, the game's own way.
    uint32_t inside_ball(const Places& p) const {
        const Four x = p.x - four(b.x), y = p.y - four(b.y), z = p.z - four(b.z);
        return bits(four(squared) > x * x + y * y + z * z);
    }
    void out_of_ball(Vec& p, uint32_t cw) const {
        p = {p.x - b.x, p.y - b.y, p.z - b.z};
        if (p.x == 0 && p.y == 0 && p.z == 0) return;
        normalize(p, cw);
        p = {times_and(p.x, thick, b.x), times_and(p.y, thick, b.y), times_and(p.z, thick, b.z)};
    }
};

void planes_begin(const rt::Mem& m, uint32_t cloth) {
    if (t_planes.n) return;
    const uint32_t planes = rt::ld32(m, cloth + 0x150, 0), count = uint32_t(rt::ld16(m, cloth + kRowsColumns, 0)) * rt::ld16(m, cloth + kRowsColumns + 2, 0);
    if (!count || count > kMostPoints || !in_memory(m, rt::ld32(m, cloth + 4, 0), uint64_t(count) * kPoint)) return;
    if (planes) {
        const uint32_t from = rt::ld32(m, planes + 4, 0), to = rt::ld32(m, planes + 8, 0);
        if (from < to && !in_memory(m, from, to - from)) return;
    }
    t_planes_cloth = cloth;
    t_planes.lend(m, cloth + kRowsColumns, 0);  // no rows and no columns
}

void planes_end(const rt::Mem& m, const rt::Context& c) {
    if (!t_planes.n) return;
    t_planes.give_back(m);
    // Who is near it leaves on its stack: the player in its argument's place,
    // the other below.
    const bool someone_near = c.eax != 0, player = someone_near && rt::ld32(m, c.esp, 0), other = someone_near && rt::ld32(m, c.esp - 0x20, 0);
    const uint32_t cloth = t_planes_cloth, planes = rt::ld32(m, cloth + 0x150, 0);
    const uint32_t from = planes ? rt::ld32(m, planes + 4, 0) : 0, to = planes ? rt::ld32(m, planes + 8, 0) : 0;
    if (!someone_near && from >= to) return;
    const uint32_t count = uint32_t(rt::ld16(m, cloth + kRowsColumns, 0)) * rt::ld16(m, cloth + kRowsColumns + 2, 0), points = rt::ld32(m, cloth + 4, 0);
    const RoundedLine players(m, kPlayersLine), others(m, kOthersLine);
    const Four none = four(0.0f), one = four(ldf(m, kOne));
    for (uint32_t k = 0; k < count;) {
        // The next four that aren't held (fewer at the end: one of them again, not kept).
        uint32_t at[4], n = 0;
        for (; k < count && n < 4; ++k)
            if (const uint32_t p = points + k * kPoint; !rt::ld8(m, p + kHeld, 0)) at[n++] = p;
        if (!n) break;
        const uint32_t kept = (1u << n) - 1;
        for (uint32_t i = n; i < 4; ++i) at[i] = at[0];
        float raw[4][4];
        for (uint32_t i = 0; i < 4; ++i) std::memcpy(raw[i], m.base + at[i], 16);
        Places p = places({raw[0], raw[1], raw[2], raw[3]});
        uint32_t moved = 0;
        const auto out = [&](uint32_t which, auto&& move) {
            if (!(which &= kept)) return;
            moved |= which;
            for (; which; which &= which - 1) {
                float* const to_move = raw[std::countr_zero(which)];
                Vec v{to_move[0], to_move[1], to_move[2]};
                move(v);
                to_move[0] = v.x, to_move[1] = v.y, to_move[2] = v.z;
            }
            p = places({raw[0], raw[1], raw[2], raw[3]});
        };
        if (other) out(others.inside(p, one), [&](Vec& v) { others.out_of(v, c.fpcw); });
        if (player) {
            out(players.inside(p, one), [&](Vec& v) { players.out_of(v, c.fpcw); });
            out(players.inside_ball(p), [&](Vec& v) { players.out_of_ball(v, c.fpcw); });
        }
        for (uint32_t plane = from; plane < to; plane += kPlane) {
            const Four nx = four(ldf(m, plane)), ny = four(ldf(m, plane + 4)), nz = four(ldf(m, plane + 8)), d = four(ldf(m, plane + 12));
            const Four x = p.x * nx, y = p.y * ny, z = p.z * nz;
            const Four above = (someone_near ? y + z + x : x + y + z) + d;
            const FourMask behind = none > above;
            const uint32_t which = bits(behind);
            if (!which) continue;
            moved |= which;
            const Four by = none - above;
            p.x = choose(behind, by * nx + p.x, p.x), p.y = choose(behind, by * ny + p.y, p.y), p.z = choose(behind, by * nz + p.z, p.z);
        }
        if (!moved) continue;
        transpose(p.x, p.y, p.z, p.rest);
        const Four rows[4] = {p.x, p.y, p.z, p.rest};
        for (uint32_t i = 0; i < n; ++i) {
            if (!(moved >> i & 1)) continue;
            store_four(raw[i], rows[i]);
            std::memcpy(m.base + at[i], raw[i], 12);
        }
    }
}

// ---- Its normals and how light it is (0x4B800, ebx the cloth)

// For each point but the last row's and column's: the normal of the corner it
// makes with the next one in its row and the one below, kept at [cloth +
// 0x28] (12 bytes each), and a grey for how it faces the light (+0x3C), at
// [cloth + 0x2C]. The last of a row and the last row have their neighbour's.
constexpr uint32_t kNormals = 0x4B800;
thread_local Lent<1> t_normals;

uint32_t grey_of(float light, float full, bool single) {
    double v = double(light) * double(full);  // (exact in the x87's 53 or 64 bits)
    if (single) v = double(float(v));
    const uint32_t grey = std::abs(v) < 0x1p62 ? uint32_t(uint64_t(int64_t(v))) & 0xFF : 0;  // 0x1673D8, towards zero
    return 0xFF000000u | grey << 16 | grey << 8 | grey;
}

void normals(const rt::Mem& m, uint32_t cloth, uint32_t fpcw) {
    const uint32_t rows = rt::ld16(m, cloth + 0x30, 0), columns = rt::ld16(m, cloth + 0x32, 0);
    const uint32_t points = rt::ld32(m, cloth + 4, 0), out = rt::ld32(m, cloth + 0x28, 0), greys = rt::ld32(m, cloth + 0x2C, 0);
    const uint64_t count = uint64_t(rows) * columns;
    if (t_normals.n || rows < 2 || columns < 2) return;
    if (!in_memory(m, points, count * kPoint) || !in_memory(m, out, count * 12) || !in_memory(m, greys, count * 4)) return;
    const float size = ldf(m, cloth + 0x38) * ldf(m, cloth + 0x34);
    const Four squared = four(size * size), twice = four(size * ldf(m, kTwo));
    const Four lx = four(ldf(m, cloth + 0x3C)), ly = four(ldf(m, cloth + 0x40)), lz = four(ldf(m, cloth + 0x44));
    const float half = ldf(m, kHalf), full = ldf(m, 0x32B158);
    const Four range = four(rt::ld8(m, cloth + 0x1E9, 0) ? ldf(m, 0x32B1C4) : half), middle = four(half);
    const bool single = (fpcw >> 8 & 3) == 0;
    const auto place = [&](uint32_t row, uint32_t column, const float* (&p)[4], uint32_t down, uint32_t along) {
        for (uint32_t i = 0; i < 4; ++i)  // (past the row's end: the last one again, not kept)
            p[i] = reinterpret_cast<const float*>(m.base + points + ((row + down) * size_t(columns) + std::min(column + i, columns - 2) + along) * kPoint);
        return places({p[0], p[1], p[2], p[3]});
    };
    for (uint32_t row = 0; row + 1 < rows; ++row) {
        const uint32_t first = row * columns;
        for (uint32_t column = 0; column + 1 < columns; column += 4) {
            const float* at[4];
            const Places p = place(row, column, at, 0, 0), next = place(row, column, at, 0, 1), below = place(row, column, at, 1, 0);
            const Four ax = next.x - p.x, ay = next.y - p.y, az = next.z - p.z, bx = below.x - p.x, by = below.y - p.y, bz = below.z - p.z;
            Four nx = bz * ay - by * az, ny = bx * az - bz * ax, nz = by * ax - bx * ay;
            const Four by_length = twice / (nx * nx + ny * ny + nz * nz + squared);
            nx = nx * by_length, ny = by_length * ny, nz = by_length * nz;
            float light[4], normal[4][4];
            store_four(light, (lx * nx + nz * lz + ny * ly) * range + middle);
            Four w = four(0.0f);
            transpose(nx, ny, nz, w);
            store_four(normal[0], nx), store_four(normal[1], ny), store_four(normal[2], nz), store_four(normal[3], w);
            for (uint32_t i = 0; i < std::min(4u, columns - 1 - column); ++i) {
                std::memcpy(m.base + out + size_t(first + column + i) * 12, normal[i], 12);
                rt::st32(m, greys + (first + column + i) * 4, grey_of(light[i], full, single), 0);
            }
        }
        rt::st32(m, greys + (first + columns - 1) * 4, rt::ld32(m, greys + (first + columns - 2) * 4, 0), 0);
    }
    const size_t row = size_t(columns) * 4;
    std::memcpy(m.base + greys + (rows - 1) * row, m.base + greys + (rows - 2) * row, row);
    t_normals.lend(m, cloth + kRowsColumns, 0);  // no rows and no columns
}

bool ours() {
    const auto* settings = d3d_config().settings;
    return settings && settings->frame_rate != platform::Settings::FrameRate::Original && (!clock::is_virtual() || self_playing());  // (--play: many seconds in few, the same bits)
}

}  // namespace

bool cloth_begin(rt::Context& c, uint32_t fn) {
    const rt::Mem m{c.mem, c.mem_size};
    switch (fn) {
        case kSprings: if (ours()) springs(m, c.edi); return true;
        case kAgainstRoom: if (ours()) against_room(m, c.esp, c.esi); return true;
        case kAgainstPlanes: if (ours()) planes_begin(m, rt::ld32(m, c.esp + 4, 0)); return true;
        case kNormals: if (ours()) normals(m, c.ebx, c.fpcw); return true;
        default: return false;
    }
}

bool cloth_end(rt::Context& c, uint32_t fn) {
    const rt::Mem m{c.mem, c.mem_size};
    switch (fn) {
        case kSprings: t_springs.give_back(m); return true;
        case kAgainstRoom:
            if (t_against.n) c.eax = t_met;
            t_against.give_back(m);
            return true;
        case kAgainstPlanes: planes_end(m, c); return true;
        case kNormals: t_normals.give_back(m); return true;
        default: return false;
    }
}

}  // namespace qilin::host
