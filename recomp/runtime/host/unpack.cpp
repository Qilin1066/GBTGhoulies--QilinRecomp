// The game's scenes are packed (zlib 1.1.4), and unpacking one was most of the
// game's work while it is read: the two loops that do it, done here in place of
// the lifted ones with the same results (rt::before_entry, which qilin lift
// hooks from game.hpp's kUnpackHooks). Each hook does nearly all of the work and
// leaves the lifted function the little that is left, which then ends as it
// always did: its registers, its stack and what it says of an error are its own.
// With frame_rate = original, and in virtual time, which the lifted loops
// spend, they run as they are.
#include <algorithm>
#include <bit>
#include <cstdint>
#include <cstring>

#if defined(__x86_64__) || defined(_M_X64)
#include <emmintrin.h>
#endif

#include "clock.hpp"
#include "guest.hpp"
#include "host.hpp"
#include "settings.hpp"

namespace qilin::host {
namespace {

static_assert(std::endian::native == std::endian::little);

// `n` bytes of the game's memory, or null where they aren't all there.
uint8_t* bytes_at(const rt::Context& c, uint32_t at, uint64_t n) { return at && at + n <= c.mem_size ? c.mem + at : nullptr; }

// ---- inflate_fast

// 0x164EF0(bits a length code is looked up by, the same of a distance code,
// the lengths' table, the distances', the state, the stream) unpacks while
// there are 10 bytes to read and 258 to write, one code at a time.
constexpr uint32_t kInflate = 0x164EF0;
// The state: bits read and not used yet, how many, the window's start, its
// end, up to where it has been taken, and where the next byte goes.
constexpr uint32_t kBitCount = 0x1C, kBits = 0x20, kWindow = 0x28, kEnd = 0x2C, kTaken = 0x30, kNext = 0x34;
// The stream: the next byte in, how many there are, how many there were.
constexpr uint32_t kIn = 0, kLeft = 4, kTotal = 8;
constexpr uint32_t kLongest = 258;  // bytes a code can stand for
constexpr uint32_t kAgain = 5000;   // more than 32 bits can stand for: what they copy from this near ahead couldn't be copied twice
// A table's entry: what it is, the bits it takes, and a value in the second word.
constexpr uint8_t kValue = 16;  // (with 64 beside it, and its extra bits in the low four; 0: a byte as it is; under 16: another table)

// The bits read ahead.
struct Bits {
    uint64_t held;
    uint32_t count;

    uint32_t low(uint32_t n) const { return uint32_t(held) & ((1u << n) - 1); }
    void drop(uint32_t n) { held >>= n, count -= n; }
};

uint64_t load(const uint8_t* p) {
    uint64_t e;
    std::memcpy(&e, p, 8);
    return e;
}
// An entry's bytes: what it is, the bits it takes, two unused, and its value.
uint32_t value_of(uint64_t e) { return uint32_t(e >> 32); }
bool is_byte(uint64_t e) { return uint8_t(e) == 0; }

// One of the game's tables, with the bits a code is first looked up by.
struct Table {
    const uint8_t* at;
    uint64_t entries;  // how many there is memory for
    uint32_t bits;

    // The entry the next bits lead to, past what tables there are in between,
    // and its bits dropped (more than there are where a table is wrong: the
    // count is then over 63). False for the end of a block or a wrong code,
    // which are the game's to find.
    bool look_up(Bits& b, uint64_t& e) const {
        uint64_t k = b.low(bits);
        e = load(at + 8 * k);
        b.drop(uint32_t(e >> 8) & 63);
        for (int depth = 0; !is_byte(e) && !(e & kValue); ++depth) {
            const uint32_t more = uint8_t(e);
            if (more > 15 || depth == 3) return false;
            k += uint64_t(value_of(e)) + b.low(more);
            if (k >= entries) return false;
            e = load(at + 8 * k);
            b.drop(uint32_t(e >> 8) & 63);
        }
        return true;
    }
};

// `n` bytes, three or more, from `back` before `to`, the first of them again
// where they reach `to`. (Never a byte too many: those after it are the oldest
// unpacked, which a code can still ask for.)
constexpr uint8_t kKeep[32] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                               255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255};
inline void repeat(uint8_t* to, uint32_t back, uint32_t n) {
    const uint8_t* from = to - back;
    if (back >= 16 && n <= 16) {
        // Most are this short: sixteen at once, those too many as they were,
        // with nothing for the processor to guess at.
        const uint64_t a = load(from), z = load(from + 8), to_a = load(to), to_z = load(to + 8);
        const uint64_t keep_a = load(kKeep + 16 - n), keep_z = load(kKeep + 24 - n);
        const uint64_t now_a = (a & ~keep_a) | (to_a & keep_a), now_z = (z & ~keep_z) | (to_z & keep_z);
        std::memcpy(to, &now_a, 8), std::memcpy(to + 8, &now_z, 8);
    } else if (back >= 8 && n >= 8) {
        uint32_t k = 0;
        for (; k + 8 <= n; k += 8) std::memcpy(to + k, from + k, 8);
        if (k < n) std::memcpy(to + n - 8, from + n - 8, 8);
    } else if (back == 1) {
        std::memset(to, *from, n);
    } else {
        for (uint32_t k = 0; k < n; ++k) to[k] = from[k];
    }
}

void inflate(rt::Context& c, const rt::Mem& m) {
    const auto arg = [&](uint32_t k) { return rt::ld32(m, c.esp + 4 + 4 * k, 0); };
    const uint32_t state = arg(4), stream = arg(5);
    const auto table = [&](uint32_t bits, uint32_t at) {
        return Table{bits <= 15 ? bytes_at(c, at, 8ull << bits) : nullptr, (c.mem_size - uint64_t(at)) / 8, bits};
    };
    const Table lengths = table(arg(0), arg(2)), distances = table(arg(1), arg(3));
    if (!lengths.at || !distances.at) return;
    const uint32_t in_at = rt::ld32(m, stream + kIn, 0), in_size = rt::ld32(m, stream + kLeft, 0), count = rt::ld32(m, state + kBitCount, 0);
    const uint32_t window_at = rt::ld32(m, state + kWindow, 0), end = rt::ld32(m, state + kEnd, 0), taken = rt::ld32(m, state + kTaken, 0),
                   next = rt::ld32(m, state + kNext, 0);
    // (As the game counts the room. With 27 bits or fewer to begin with, what
    // it would hold further on is known from the place alone, below.)
    if (in_size < 64 || count > 27 || end < window_at || next < window_at || next > end || (next < taken && taken > end)) return;
    uint32_t room = next < taken ? taken - next - 1 : end - next;
    const uint8_t* const first = bytes_at(c, in_at, in_size);
    uint8_t* const window = bytes_at(c, window_at, end - window_at);
    if (room < 2 * kLongest || !first || !window) return;

    const uint8_t* in = first;
    const uint8_t* const last = first + in_size - 24;  // where eight bytes can still be read, and the game would go on after a code
    const uint32_t size = end - window_at;
    uint8_t* to = window + (next - window_at);
    Bits b{rt::ld32(m, state + kBits, 0) & ((1u << count) - 1), count};
    // The game looks at the room after a code, not before the first: it is
    // left one to do that it would have done, with the room for it.
    for (;;) {
        if (b.count < 48) {  // (a length and a distance, with all their bits)
            if (in > last) break;
            b.held |= load(in) << b.count;
            in += (63 - b.count) >> 3;
            b.count |= 56;
        }
        const Bits before = b;
        uint64_t e;
        if (!lengths.look_up(b, e)) {
            b = before;
            break;
        }
        if (is_byte(e)) {
            if (room <= kLongest || b.count > 63) {
                b = before;
                break;
            }
            *to++ = uint8_t(value_of(e)), --room;
            continue;
        }
        const uint32_t extra = uint32_t(e) & 15, length = value_of(e) + b.low(extra);
        b.drop(extra);
        uint64_t d;
        if (length < 3 || length > kLongest || room - length < kLongest || !distances.look_up(b, d) || is_byte(d)) {
            b = before;
            break;
        }
        const uint32_t more = uint32_t(d) & 15, back = value_of(d) + b.low(more), behind = uint32_t(to - window);
        b.drop(more);
        if (back == 0 || back > size || b.count > 63 || (back + kAgain > size && (in - first) * 8 - int64_t(before.count) < 32)) {
            b = before;
            break;
        }
        if (back <= behind) {
            repeat(to, back, length);
        } else {  // from the window's end, and on from its start
            const uint32_t there = std::min(back - behind, length);
            std::memmove(to, window + size - (back - behind), there);
            for (uint32_t k = there; k < length; ++k) to[k] = window[k - there];
        }
        to += length, room -= length;
    }
    // How far it went, for the game to go on from: with fewer than eight bits
    // held it reads the same bytes before the next code, so that it holds what
    // it would have held. (Once 32 bits are used, none of what was held at
    // first is left, the bits above the count among them.)
    const int64_t used = (in - first) * 8 - int64_t(b.count);  // of the bytes in
    if (used < 32) return;  // too little to say so: the game does them all, over what is written
    const uint32_t held = uint32_t(-used & 7), read = uint32_t((used + 7) >> 3);
    rt::st32(m, state + kBitCount, held, 0);
    rt::st32(m, state + kBits, held ? uint32_t(first[read - 1]) >> (8 - held) : 0, 0);
    rt::st32(m, state + kNext, window_at + uint32_t(to - window), 0);
    rt::st32(m, stream + kIn, in_at + read, 0);
    rt::st32(m, stream + kLeft, in_size - read, 0);
    rt::st32(m, stream + kTotal, rt::ld32(m, stream + kTotal, 0) + read, 0);
}

// ---- adler32

// 0x163DA0(the sum so far, the bytes, how many): the sum of what was unpacked,
// which the end of the file has too.
constexpr uint32_t kSum = 0x163DA0, kPrime = 65521, kAtOnce = 5552;  // (as many as fit before a remainder is due)

uint32_t adler(uint32_t sum, const uint8_t* p, uint32_t n) {
    uint32_t a = sum & 0xFFFF, b = sum >> 16;
    while (n) {
        uint32_t now = std::min(n, kAtOnce);
        n -= now;
        // Sixteen at a time: b grows by a before each byte, so by 16 of a, 16
        // of the first byte, 15 of the second and so on.
#if defined(__x86_64__) || defined(_M_X64)
        const __m128i zero = _mm_setzero_si128(), high = _mm_set_epi16(9, 10, 11, 12, 13, 14, 15, 16), low = _mm_set_epi16(1, 2, 3, 4, 5, 6, 7, 8);
        for (; now >= 16; now -= 16, p += 16) {
            const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(p));
            const __m128i all = _mm_sad_epu8(v, zero);
            __m128i part = _mm_add_epi32(_mm_madd_epi16(_mm_unpacklo_epi8(v, zero), high), _mm_madd_epi16(_mm_unpackhi_epi8(v, zero), low));
            part = _mm_add_epi32(part, _mm_shuffle_epi32(part, _MM_SHUFFLE(1, 0, 3, 2)));
            part = _mm_add_epi32(part, _mm_shuffle_epi32(part, _MM_SHUFFLE(2, 3, 0, 1)));
            b += 16 * a + uint32_t(_mm_cvtsi128_si32(part));
            a += uint32_t(_mm_cvtsi128_si32(all)) + uint32_t(_mm_extract_epi16(all, 4));
        }
#else
        for (; now >= 16; now -= 16, p += 16) {
            uint32_t all = 0, part = 0;
            for (uint32_t k = 0; k < 16; ++k) all += p[k], part += (16 - k) * p[k];
            b += 16 * a + part;
            a += all;
        }
#endif
        for (; now; --now) a += *p++, b += a;
        a %= kPrime, b %= kPrime;
    }
    return b << 16 | a;
}

void add_up(rt::Context& c, const rt::Mem& m) {
    const uint32_t n = rt::ld32(m, c.esp + 12, 0);
    const uint8_t* const p = bytes_at(c, rt::ld32(m, c.esp + 8, 0), n);
    if (!p || !n) return;
    // (The function's own copies, which its caller only drops: of no bytes
    // the sum is the one it was given.)
    rt::st32(m, c.esp + 4, adler(rt::ld32(m, c.esp + 4, 0), p, n), 0);
    rt::st32(m, c.esp + 12, 0, 0);
}

bool ours() {
    const auto* settings = d3d_config().settings;
    return settings && settings->frame_rate != platform::Settings::FrameRate::Original && !clock::is_virtual();
}

}  // namespace

bool unpack_begin(rt::Context& c, uint32_t fn) {
    const rt::Mem m{c.mem, c.mem_size};
    switch (fn) {
        case kInflate: if (ours()) inflate(c, m); return true;
        case kSum: if (ours()) add_up(c, m); return true;
        default: return false;
    }
}

bool unpack_end(rt::Context&, uint32_t fn) { return fn == kInflate || fn == kSum; }

}  // namespace qilin::host
