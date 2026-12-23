// Tests for unpack.cpp on made-up memory: the game's inflate_fast and adler32
// (0x164EF0 and 0x163DA0), step for step on the bytes, alone and after the
// hook has gone ahead of them. All they leave must be the same. No game files.
#include <algorithm>
#include <array>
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

constexpr uint32_t kRam = 0x100000, kInflate = 0x164EF0, kSum = 0x163DA0, kStack = 0x8000;
constexpr uint32_t kState = 0x9000, kStream = 0x9100, kLengths = 0x10000, kDistances = 0x20000, kWindow = 0x30000, kIn = 0x50000;
constexpr uint32_t kWindowSize = 0x8000;
std::unique_ptr<uint8_t[]> g_ram;
rt::Context g_c{};
platform::Settings g_s;
std::mt19937 g_random{12};

rt::Mem mem() { return {g_c.mem, g_c.mem_size}; }
uint32_t word(uint32_t a) { return rt::ld32(mem(), a, 0); }
void set(uint32_t a, uint32_t v) { rt::st32(mem(), a, v, 0); }
uint32_t below(uint32_t n) { return uint32_t(g_random() % n); }

// ---- Codes and their tables

struct Code {
    uint32_t bits = 0, length = 0;  // as it is sent, the first bit lowest
};
// Lengths that make a whole code of `n` symbols, none over 15 bits, some short.
std::vector<uint32_t> code_lengths(uint32_t n) {
    std::vector<uint32_t> lengths{0};
    while (lengths.size() < n) {
        const size_t k = below(3) ? below(uint32_t(lengths.size())) : lengths.size() - 1;
        if (lengths[k] >= 15) continue;
        const uint32_t longer = ++lengths[k];
        lengths.push_back(longer);
    }
    std::shuffle(lengths.begin(), lengths.end(), g_random);
    return lengths;
}
std::vector<Code> codes_of(const std::vector<uint32_t>& lengths) {
    std::vector<Code> codes(lengths.size());
    uint32_t next = 0;
    for (uint32_t length = 1; length <= 15; ++length, next <<= 1)
        for (size_t s = 0; s < lengths.size(); ++s)
            if (lengths[s] == length) {
                uint32_t turned = 0;
                for (uint32_t k = 0; k < length; ++k) turned |= (next >> k & 1) << (length - 1 - k);
                codes[s] = {turned, length};
                ++next;
            }
    return codes;
}
struct Meaning {
    uint8_t what;
    uint32_t value;
};
void put_entry(uint32_t at, uint8_t what, uint32_t bits, uint32_t value) {
    g_ram[at] = what, g_ram[at + 1] = uint8_t(bits);
    set(at + 4, value);
}
// The table at `at`, `by` bits first; longer codes go through one of 3 bits,
// and what is longer still through another of the rest.
void make_table(uint32_t at, uint32_t by, const std::vector<Code>& codes, const std::vector<Meaning>& means) {
    uint32_t used = 1u << by;
    std::memset(g_ram.get() + at, 0, 0x10000);
    const auto fill = [&](auto&& self, uint32_t table, uint32_t bits, uint32_t dropped, uint32_t prefix) -> void {
        for (uint32_t k = 0; k < 1u << bits; ++k) {
            const uint32_t entry = at + 8 * (table + k), all = prefix | k << dropped;
            uint32_t longest = 0;
            for (size_t s = 0; s < codes.size(); ++s) {
                if (!codes[s].length) continue;
                const uint32_t known = std::min(codes[s].length, dropped + bits);
                if ((all ^ codes[s].bits) & ((1u << known) - 1)) continue;
                if (codes[s].length <= dropped + bits) put_entry(entry, means[s].what, codes[s].length - dropped, means[s].value);
                else longest = std::max(longest, codes[s].length - dropped - bits);
            }
            if (!longest) continue;
            const uint32_t next = used, more = dropped + bits == by ? std::min(longest, 3u) : longest;
            used += 1u << more;
            put_entry(entry, uint8_t(more), bits, next - (table + k));  // (from the entry itself)
            self(self, next, more, dropped + bits, all);
        }
    };
    fill(fill, 0, by, 0, 0);
    CHECK(used <= 0x2000);
}

constexpr std::array<uint32_t, 29> kLengthBase = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
constexpr std::array<uint32_t, 29> kLengthExtra = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
constexpr uint32_t kEndOfBlock = 256;

struct Packed {
    std::vector<uint8_t> bytes;
    uint32_t at = 0;
    void put(uint32_t bits, uint32_t n) {
        for (uint32_t k = 0; k < n; ++k, ++at) {
            if (at / 8 == bytes.size()) bytes.push_back(0);
            bytes[at / 8] = uint8_t(bytes[at / 8] | (bits >> k & 1) << (at % 8));
        }
    }
};
struct Codes {
    std::vector<Code> lengths, distances;
    uint32_t length_bits = 9, distance_bits = 6;
};
uint32_t distance_base(uint32_t s) { return s < 4 ? s + 1 : ((2 + (s & 1)) << (s / 2 - 1)) + 1; }
uint32_t distance_extra(uint32_t s) { return s < 4 ? 0 : s / 2 - 1; }

Codes make_codes() {
    Codes c;
    c.lengths = codes_of(code_lengths(286)), c.distances = codes_of(code_lengths(30));
    c.length_bits = 7 + below(3), c.distance_bits = 4 + below(3);
    std::vector<Meaning> means(286);
    for (uint32_t s = 0; s < 286; ++s)
        means[s] = s < 256 ? Meaning{0, s} : s == kEndOfBlock ? Meaning{96, 0} : Meaning{uint8_t(80 + kLengthExtra[s - 257]), kLengthBase[s - 257]};
    make_table(kLengths, c.length_bits, c.lengths, means);
    means.resize(30);
    for (uint32_t s = 0; s < 30; ++s) means[s] = {uint8_t(80 + distance_extra(s)), distance_base(s)};
    make_table(kDistances, c.distance_bits, c.distances, means);
    return c;
}
void put_copy(Packed& p, const Codes& c, uint32_t s, uint32_t extra, uint32_t d, uint32_t more) {
    p.put(c.lengths[257 + s].bits, c.lengths[257 + s].length);
    p.put(extra, kLengthExtra[s]);
    p.put(c.distances[d].bits, c.distances[d].length);
    p.put(more, distance_extra(d));
}

// ---- The game's own

uint32_t g_codes = 0, g_all = 0;  // done by the reference: in one call, and in all where it was alone
uint32_t inflate_fast(uint32_t length_bits, uint32_t distance_bits, uint32_t lengths, uint32_t distances, uint32_t s, uint32_t z) {
    uint32_t p = word(z), n = word(z + 4), b = word(s + 0x20), k = word(s + 0x1C), q = word(s + 0x34);
    const uint32_t window = word(s + 0x28), end = word(s + 0x2C);
    uint32_t m = q < word(s + 0x30) ? word(s + 0x30) - q - 1 : end - q;
    const auto grab = [&](uint32_t bits) {
        while (k < bits) --n, b |= uint32_t(g_ram[p++]) << k, k += 8;
    };
    const auto low = [&](uint32_t bits) { return b & ((1u << bits) - 1); };
    const auto drop = [&](uint32_t bits) { b >>= bits, k -= bits; };
    uint32_t result = 0;
    do {
        ++g_codes;
        grab(20);
        uint32_t t = lengths + 8 * low(length_bits), e = g_ram[t];
        drop(g_ram[t + 1]);
        while (e && !(e & 16) && !(e & 64)) {
            t += 8 * (word(t + 4) + low(e)), e = g_ram[t];
            drop(g_ram[t + 1]);
        }
        if (!e) {
            g_ram[q++] = uint8_t(word(t + 4)), --m;
            continue;
        }
        if (!(e & 16)) {
            result = e & 32 ? 1 : uint32_t(-3);
            break;
        }
        e &= 15;
        uint32_t c = word(t + 4) + low(e);
        drop(e);
        grab(15);
        t = distances + 8 * low(distance_bits), e = g_ram[t];
        drop(g_ram[t + 1]);
        while (!(e & 16) && !(e & 64)) {
            t += 8 * (word(t + 4) + low(e)), e = g_ram[t];
            drop(g_ram[t + 1]);
        }
        if (!(e & 16)) {
            result = uint32_t(-3);
            break;
        }
        e &= 15;
        grab(e);
        const uint32_t d = word(t + 4) + low(e);
        drop(e);
        m -= c;
        uint32_t r = q - d;
        if (q - window < d) r += end - window;
        for (; c; --c) {
            g_ram[q++] = g_ram[r++];
            if (r == end) r = window;
        }
    } while (m >= 258 && n >= 10);
    const uint32_t back = std::min(word(z + 4) - n, k >> 3);
    n += back, p -= back, k -= back << 3;
    set(s + 0x20, b), set(s + 0x1C, k);
    set(z + 4, n), set(z + 8, word(z + 8) + p - word(z)), set(z, p);
    set(s + 0x34, q);
    return result;
}

using Ram = std::vector<uint8_t>;
Ram all() { return {g_ram.get(), g_ram.get() + kRam}; }
void put_back(const Ram& r) { std::copy(r.begin(), r.end(), g_ram.get()); }

// The packed bytes unpacked from `next` in the window, the game's own way and
// with the hook before it, a call after another until the end of the block.
// The block starts `skipped` bits into the first byte, and `first_bytes` are
// read already. How many codes the hook did.
uint32_t both(const Codes& c, const Packed& p, uint32_t next, uint32_t taken, uint32_t skipped, uint32_t first_bytes, const char* what) {
    std::copy(p.bytes.begin(), p.bytes.end(), g_ram.get() + kIn);
    for (uint32_t k = 0; k < kWindowSize; ++k) g_ram[kWindow + k] = uint8_t(g_random());
    for (uint32_t k = 0; k < 64; k += 4) set(kState + k, g_random()), set(kStream + k, g_random());
    // As inflate_codes calls it: some bits held, and above them what it gave back.
    set(kState + 0x1C, 8 * first_bytes - skipped), set(kState + 0x20, word(kIn) >> skipped);
    set(kState + 0x28, kWindow), set(kState + 0x2C, kWindow + kWindowSize);
    set(kState + 0x30, kWindow + taken), set(kState + 0x34, kWindow + next);
    set(kStream, kIn + first_bytes), set(kStream + 4, uint32_t(p.bytes.size()) - first_bytes);
    g_c.esp = kStack;
    const std::array<uint32_t, 6> args = {c.length_bits, c.distance_bits, kLengths, kDistances, kState, kStream};
    uint32_t hooked = 0;
    for (int call = 0; call < 400; ++call) {
        const uint32_t q = word(kState + 0x34), t = word(kState + 0x30);
        if (word(kStream + 4) < 10 || (q < t ? t - q - 1 : kWindow + kWindowSize - q) < 258) break;
        for (uint32_t k = 0; k < 6; ++k) set(kStack + 4 + 4 * k, args[k]);
        const Ram start = all();
        g_codes = 0;
        const uint32_t result = inflate_fast(c.length_bits, c.distance_bits, kLengths, kDistances, kState, kStream), codes = g_codes;
        const Ram right = all();
        put_back(start);
        CHECK(host::unpack_begin(g_c, kInflate));
        g_codes = 0;
        const uint32_t now = inflate_fast(c.length_bits, c.distance_bits, kLengths, kDistances, kState, kStream);
        hooked += codes - g_codes, g_all += codes;
        const Ram have = all();
        if (now != result || have != right) {
            size_t k = 0;
            while (k < kRam && have[k] == right[k]) ++k;
            std::fprintf(stderr, "%s, call %d: result %u, not %u; first difference at %zX\n", what, call, now, result, k);
            ++failures;
            return hooked;
        }
        if (result) break;
        // The window's bytes taken, or on from its start.
        const uint32_t at = word(kState + 0x34);
        set(kState + 0x30, at);
        if (at + 258 > kWindow + kWindowSize) set(kState + 0x34, kWindow), set(kState + 0x30, kWindow + kWindowSize - 1);
    }
    return hooked;
}

void unpacking() {
    uint32_t hooked = 0;
    for (int turn = 0; turn < 40; ++turn) {
        const Codes c = make_codes();
        Packed p;
        const uint32_t first = below(4), skipped = first ? below(8) : 0;
        p.put(0, skipped);
        const uint32_t n = turn < 30 ? 6000 : below(60);
        for (uint32_t k = 0; k < n; ++k) {
            const uint32_t kind = below(8);
            if (kind < 4) {
                const Code& one = c.lengths[below(256)];
                p.put(one.bits, one.length);
            } else {  // near ones, which reach what they write, and far ones
                put_copy(p, c, kind == 4 ? 28 : below(12), 0, kind < 6 ? below(8) : kind == 6 ? 29 : below(30), kind == 6 ? 8191 - below(600) : 0);
            }
        }
        p.put(c.lengths[kEndOfBlock].bits, c.lengths[kEndOfBlock].length);
        for (int k = 0; k < 40; ++k) p.put(g_random(), 8);
        const uint32_t next = below(kWindowSize - 300), taken = below(2) ? next : below(kWindowSize);
        hooked += both(c, p, next, taken, skipped, first, "a block");
    }
    CHECK(hooked > g_all / 2);  // (it did go ahead; not in a call that starts with a copy from a window's length back)
    std::printf("%u of %u codes by the hook\n", hooked, g_all);
}

// Copies from a window's length ahead, then the end at once: too few bits to go on from, so the game does them again.
void short_ones() {
    for (int turn = 0; turn < 60; ++turn) {
        std::vector<uint32_t> l(286, 0), d(30, 0);
        l[65] = 2, l[kEndOfBlock] = 2, l[257 + 28] = 1, d[29] = 1, d[0] = 1;
        Codes c;
        c.lengths = codes_of(l), c.distances = codes_of(d);
        std::vector<Meaning> means(286, Meaning{0, 65});
        means[kEndOfBlock] = {96, 0}, means[257 + 28] = {80, 258};
        make_table(kLengths, c.length_bits, c.lengths, means);
        means.assign(30, Meaning{80, 1}), means[29] = {80 + 13, 24577};
        make_table(kDistances, c.distance_bits, c.distances, means);
        Packed p;
        const uint32_t n = 1 + below(4);
        for (uint32_t k = 0; k < n; ++k) put_copy(p, c, 28, 0, below(3) ? 29 : 0, 8191 - below(500));
        p.put(c.lengths[kEndOfBlock].bits, c.lengths[kEndOfBlock].length);
        for (int k = 0; k < 90; ++k) p.put(g_random(), 8);
        const uint32_t next = below(20000);
        both(c, p, next, next, 0, turn % 4u, "a short block");
    }
}

// Any bytes at all, by tables that are wrong: the game's to find, and nothing out of place before it does.
void wrong_ones() {
    for (int turn = 0; turn < 40; ++turn) {
        Codes c = make_codes();
        for (int k = 0; k < 40; ++k) put_entry(kLengths + 8 * below(512), 192, 1, 0), put_entry(kDistances + 8 * below(64), 192, 1, 0);
        Packed p;
        for (int k = 0; k < 3000; ++k) p.put(g_random(), 8);
        const uint32_t next = below(kWindowSize - 300);
        both(c, p, next, next, 0, 0, "a wrong block");
    }
    // State that makes no sense is left alone.
    for (const uint32_t bad : {0u, 0xFFFFFFF0u}) {
        for (const uint32_t at : {kState + 0x28, kState + 0x2C, kState + 0x34, kStream, kStream + 4}) {
            if (!bad && at == kState + 0x34) continue;
            const Ram start = all();
            set(at, bad);
            const Ram with = all();
            host::unpack_begin(g_c, kInflate);
            CHECK(all() == with);
            put_back(start);
        }
    }
}

// ---- The sum

uint32_t adler32(uint32_t sum, uint32_t at, uint32_t n) {
    uint32_t a = sum & 0xFFFF, b = sum >> 16;
    while (n) {
        uint32_t k = std::min(n, 5552u);
        n -= k;
        while (k--) a += g_ram[at++], b += a;
        a %= 65521, b %= 65521;
    }
    return b << 16 | a;
}
uint32_t hooked_sum(uint32_t sum, uint32_t at, uint32_t n) {
    set(kStack + 4, sum), set(kStack + 8, at), set(kStack + 12, n);
    CHECK(host::unpack_begin(g_c, kSum) && host::unpack_end(g_c, kSum));
    return at ? adler32(word(kStack + 4), at, word(kStack + 12)) : 1;  // (of what it is left)
}
void sums() {
    for (uint32_t k = 0; k < 60000; ++k) g_ram[kIn + k] = uint8_t(g_random());
    for (const uint32_t n : {0u, 1u, 15u, 16u, 17u, 31u, 5551u, 5552u, 5553u, 5568u, 11104u, 32768u, 59990u}) {
        const uint32_t from = kIn + below(10), sum = uint32_t(g_random());
        CHECK(hooked_sum(sum, from, n) == adler32(sum, from, n));
        CHECK(word(kStack + 12) == 0);
    }
    std::memset(g_ram.get() + kIn, 0xFF, 60000);  // the most there can be
    for (const uint32_t n : {5552u, 40000u}) CHECK(hooked_sum(0xFFFFFFFF, kIn, n) == adler32(0xFFFFFFFF, kIn, n));
    CHECK(hooked_sum(1, 0, 100) == 1 && word(kStack + 12) == 100);            // no bytes: the function says so
    hooked_sum(1, kRam - 10, 0);
    set(kStack + 4, 1), set(kStack + 8, kRam - 10), set(kStack + 12, 100);    // past the memory's end
    host::unpack_begin(g_c, kSum);
    CHECK(word(kStack + 12) == 100);
}

// As on the console: nothing done.
void left_alone() {
    g_s.frame_rate = platform::Settings::FrameRate::Original;
    set(kStack + 4, 1), set(kStack + 8, kIn), set(kStack + 12, 100);
    const Ram before = all();
    CHECK(host::unpack_begin(g_c, kSum) && host::unpack_begin(g_c, kInflate) && all() == before);
    g_s.frame_rate = platform::Settings::FrameRate::Sixty;
}
}  // namespace

int main() {
    host::use_test_build_tables();
    g_ram = std::make_unique<uint8_t[]>(kRam);
    g_c.mem = g_ram.get(), g_c.mem_size = kRam, g_c.esp = kStack;
    g_s.frame_rate = platform::Settings::FrameRate::Sixty;
    host::D3dConfig config;
    config.settings = &g_s;
    host::register_d3d(config);
    unpacking();
    short_ones();
    wrong_ones();
    sums();
    left_alone();
    CHECK(!host::unpack_begin(g_c, 0x1234) && !host::unpack_end(g_c, 0x1234));
    if (failures) std::fprintf(stderr, "%d check(s) failed\n", failures);
    else std::puts("all unpack tests passed");
    return failures != 0;
}
