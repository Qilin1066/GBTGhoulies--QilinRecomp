// The heaviest loops of a scene's first frame, done here in place of the
// lifted ones with the same results (rt::before_entry, rt::after_return, which
// qilin lift hooks from game.hpp's kSceneStartHooks). Each hook does the work
// and leaves the lifted function a count of nothing to go through, so its
// registers and stack are its own as ever. With frame_rate = original, and in
// virtual time, which the lifted loops spend, they run as they are.
#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <cstring>
#include <numeric>
#include <utility>
#include <vector>

#include "clock.hpp"
#include "guest.hpp"
#include "host.hpp"
#include "settings.hpp"

namespace qilin::host {
namespace {

// ---- A room's connections sorted

// 0x166780 is the C runtime's qsort(base, n, size, compare). 0x102200 sorts a
// scene's 28-byte records with it by 0x1021A0: those of whose two surfaces
// (the first two words: places in the table at [0x5462E0] + 4, 48 bytes each)
// neither has the byte at +0x28 set go first. That comparison isn't an order
// (two such records are each "less" than the other), so which of them come
// first is the algorithm's own doing: the same one here, on a byte a record.
constexpr uint32_t kSort = 0x166780, kBySurface = 0x1021A0, kSurfaces = 0x5462E0;
constexpr uint32_t kRecord = 28, kSurface = 48, kMarked = 0x28, kFew = 8;

struct Sorted {
    std::vector<uint8_t> marked;
    std::vector<uint32_t> from;  // which record is at each place

    int compare(int64_t a, int64_t b) const { return !marked[size_t(a)] ? -1 : marked[size_t(b)] ? 0 : 1; }
    void swap(int64_t a, int64_t b) { std::swap(marked[size_t(a)], marked[size_t(b)]), std::swap(from[size_t(a)], from[size_t(b)]); }

    // 0x166710: the largest to the end, over and over.
    void few(int64_t low, int64_t high) {
        for (; high > low; --high) {
            int64_t most = low;
            for (int64_t at = low + 1; at <= high; ++at)
                if (compare(at, most) > 0) most = at;
            swap(most, high);
        }
    }
    void sort() {
        std::array<std::pair<int64_t, int64_t>, 64> left;  // the larger part waits, so 30 would do
        size_t waiting = 0;
        left[waiting++] = {0, int64_t(from.size()) - 1};
        while (waiting) {
            const auto [low, high] = left[--waiting];
            if (high - low + 1 <= int64_t(kFew)) {
                few(low, high);
                continue;
            }
            int64_t middle = low + (high - low + 1) / 2;
            if (compare(low, middle) > 0) swap(low, middle);
            if (compare(low, high) > 0) swap(low, high);
            if (compare(middle, high) > 0) swap(middle, high);
            int64_t up = low, down = high;
            for (;;) {
                if (middle > up) do ++up; while (up < middle && compare(up, middle) <= 0);
                if (middle <= up) do ++up; while (up <= high && compare(up, middle) <= 0);
                do --down; while (down > middle && compare(down, middle) > 0);
                if (down < up) break;
                swap(up, down);
                if (middle == down) middle = up;
            }
            ++down;
            if (middle < down) do --down; while (down > middle && compare(down, middle) == 0);
            if (middle >= down) do --down; while (down > low && compare(down, middle) == 0);
            // Which part goes first makes no difference to the other.
            const std::pair<int64_t, int64_t> below{low, down}, above{up, high};
            const bool more_below = down - low >= high - up;
            for (const auto& part : {more_below ? below : above, more_below ? above : below})
                if (part.first < part.second) left[waiting++] = part;
        }
    }
};

// `n` bytes of the game's memory, or null where they aren't all there.
uint8_t* bytes_at(const rt::Context& c, uint32_t at, uint64_t n) { return at && at + n <= c.mem_size ? c.mem + at : nullptr; }

void sort_records(rt::Context& c, const rt::Mem& m) {
    const uint32_t base = rt::ld32(m, c.esp + 4, 0), n = rt::ld32(m, c.esp + 8, 0);
    if (rt::ld32(m, c.esp + 16, 0) != kBySurface || rt::ld32(m, c.esp + 12, 0) != kRecord || n < 2) return;
    uint8_t* const records = bytes_at(c, base, uint64_t(n) * kRecord);
    if (!records) return;
    const uint32_t table = rt::ld32(m, rt::ld32(m, kSurfaces, 0) + 4, 0);
    const auto marked = [&](uint32_t k) {
        uint32_t pair[2];
        std::memcpy(pair, records + size_t(k) * kRecord, sizeof pair);
        return (rt::ld8(m, table + pair[0] * kSurface + kMarked, 0) | rt::ld8(m, table + pair[1] * kSurface + kMarked, 0)) != 0;
    };
    uint32_t none = 0;  // how many aren't, before the first that is
    while (none < n && !marked(none)) ++none;
    if (none == n) {
        // As every cloth's are when it is made (0x10B1F0). Each is then "less"
        // than any other: the algorithm takes the last off, n times over, and
        // moves nothing until it has few left, of which it puts the first last.
        std::array<uint8_t, kRecord> held;
        for (uint32_t high = std::min(n, kFew) - 1; high; --high) {
            std::memcpy(held.data(), records, kRecord);
            std::memcpy(records, records + size_t(high) * kRecord, kRecord);
            std::memcpy(records + size_t(high) * kRecord, held.data(), kRecord);
        }
        rt::st32(m, c.esp + 8, 0, 0);
        return;
    }
    Sorted s;
    s.marked.resize(n), s.from.resize(n);
    for (uint32_t k = none; k < n; ++k) s.marked[k] = marked(k);
    std::iota(s.from.begin(), s.from.end(), 0u);
    s.sort();
    const std::vector<uint8_t> before(records, records + size_t(n) * kRecord);
    for (uint32_t k = 0; k < n; ++k) std::memcpy(records + size_t(k) * kRecord, before.data() + size_t(s.from[k]) * kRecord, kRecord);
    rt::st32(m, c.esp + 8, 0, 0);  // (the function's own copy of n, which its caller only drops)
}

// ---- A light map recoloured

// 0x52660 ([esp + 4]: what to call; esi: the map, its columns at +0x24, rows
// at +0x28, three bytes a point from +0x2C) calls a function for each point.
// 0xFEFD0 has it find the darkest and the brightest (0xFEB70: a point's is its
// largest part), then change each point's saturation and spread the brightness
// over another range (0xFEBE0), by the numbers at 0x50D784 and on.
constexpr uint32_t kEachPoint = 0x52660, kExtremes = 0xFEB70, kRecolour = 0xFEBE0;
constexpr uint32_t kDarkest = 0x50D784, kBrightest = 0x50D788, kSaturation = 0x50D78C, kSpread = 0x50D790;
constexpr uint32_t kColumns = 0x24, kRows = 0x28, kPoints = 0x2C;
thread_local uint32_t t_map = 0;  // whose columns are taken away while the function runs
thread_local uint16_t t_columns = 0;

float number(const rt::Mem& m, uint32_t at) { return std::bit_cast<float>(rt::ld32(m, at, 0)); }

void extremes(const rt::Mem& m, const uint8_t* points, size_t n) {
    const float part = number(m, 0x32B154);  // 1/255
    uint8_t least = 255, most = 0;
    for (size_t k = 0; k < n; ++k, points += 3) {
        const uint8_t value = std::max({points[0], points[1], points[2]});
        least = std::min(least, value), most = std::max(most, value);
    }
    const float low = float(least) * part, high = float(most) * part;
    if (number(m, kDarkest) > low) rt::st32(m, kDarkest, std::bit_cast<uint32_t>(low), 0);
    if (high > number(m, kBrightest)) rt::st32(m, kBrightest, std::bit_cast<uint32_t>(high), 0);
}

struct Recolour {
    float part, two, four, sixty, circle, one, sector, full;  // 1/255, 2, 4, 60, 360, 1, 1/60, 255
    float darkest, brightest, saturation, from, to;
    uint32_t fpcw;

    uint8_t byte_of(float v) const {  // 0x1673D8, towards zero
        return uint8_t(uint64_t(int64_t(rt::fmul<3u>(fpcw, double(v), double(full)))));
    }
    void operator()(uint8_t* p) const {
        const float r = float(p[0]) * part, g = float(p[1]) * part, b = float(p[2]) * part;
        const float least = std::min({r, g, b}), most = std::max({r, g, b}), range = most - least;
        float hue = 0, saturated = 0;
        if (most != 0) {
            saturated = range / most;
            if (range != 0) {  // (a grey has none, and no saturation to use it with)
                hue = r == most ? (g - b) / range : g == most ? (b - r) / range + two : (r - g) / range + four;
                hue *= sixty;
                if (hue < 0) hue += circle;
            }
        }
        saturated = saturation * saturated;
        float value = to;
        if (brightest != darkest) {
            value = (most - darkest) / (brightest - darkest) * (to - from) + from;
            const float low = std::min(from, to), high = std::max(from, to);
            value = value > high ? high : value < low ? low : value;
        }
        if (value >= one) value = one;
        float to_r = value, to_g = value, to_b = value;
        if (saturated != 0) {
            hue *= sector;
            int32_t side = int32_t(hue);
            if (float(side) > hue) --side;
            const float along = hue - float(side);
            const float none = (one - saturated) * value, falling = (one - along * saturated) * value,
                        rising = (one - (one - along) * saturated) * value;
            switch (side) {
                case 0: to_g = rising, to_b = none; break;
                case 1: to_r = falling, to_b = none; break;
                case 2: to_r = none, to_b = rising; break;
                case 3: to_r = none, to_g = falling; break;
                case 4: to_r = rising, to_g = none; break;
                default: to_g = none, to_b = falling; break;
            }
        }
        p[0] = byte_of(to_r), p[1] = byte_of(to_g), p[2] = byte_of(to_b);
    }
};

void each_point(rt::Context& c, const rt::Mem& m) {
    const uint32_t what = rt::ld32(m, c.esp + 4, 0);
    if ((what != kExtremes && what != kRecolour) || t_map) return;
    const uint32_t columns = rt::ld16(m, c.esi + kColumns, 0), rows = rt::ld16(m, c.esi + kRows, 0);
    const size_t n = size_t(columns) * rows;
    uint8_t* const points = bytes_at(c, c.esi + kPoints, uint64_t(n) * 3);
    if (!n || !points) return;
    if (what == kExtremes) {
        extremes(m, points, n);
    } else {
        const Recolour change{number(m, 0x32B154), number(m, 0x32B110), number(m, 0x32B1B0), number(m, 0x32B28C), number(m, 0x32B1E4),
                              number(m, 0x32B0F8), number(m, 0x32B150), number(m, 0x32B158), number(m, kDarkest), number(m, kBrightest),
                              number(m, kSaturation), number(m, kSpread), number(m, kSpread + 4), c.fpcw};
        // A map has few colours for its points: each is worked out once, or
        // again where another has taken its place.
        struct Seen {
            uint32_t colour = ~0u;
            std::array<uint8_t, 3> made{};
        };
        std::vector<Seen> seen(size_t(1) << 12);
        for (size_t k = 0; k < n; ++k) {
            uint8_t* const p = points + k * 3;
            const uint32_t colour = uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16;
            Seen& s = seen[colour * 0x9E3779B1u >> 20];
            if (s.colour != colour) {
                change(p);
                s.colour = colour;
                std::memcpy(s.made.data(), p, 3);
            } else {
                std::memcpy(p, s.made.data(), 3);
            }
        }
    }
    t_map = c.esi, t_columns = uint16_t(columns);
    rt::st16(m, t_map + kColumns, 0, 0);
}

void give_columns_back(const rt::Mem& m) {
    if (const uint32_t map = std::exchange(t_map, 0)) rt::st16(m, map + kColumns, t_columns, 0);
}

bool ours() {
    const auto* settings = d3d_config().settings;
    return settings && settings->frame_rate != platform::Settings::FrameRate::Original && !clock::is_virtual();
}

}  // namespace

bool scene_start_begin(rt::Context& c, uint32_t fn) {
    const rt::Mem m{c.mem, c.mem_size};
    switch (fn) {
        case kSort: if (ours()) sort_records(c, m); return true;
        case kEachPoint: if (ours()) each_point(c, m); return true;
        default: return false;
    }
}

bool scene_start_end(rt::Context& c, uint32_t fn) {
    const rt::Mem m{c.mem, c.mem_size};
    switch (fn) {
        case kEachPoint: give_columns_back(m); return true;
        case kSort: return true;
        default: return false;
    }
}

}  // namespace qilin::host
