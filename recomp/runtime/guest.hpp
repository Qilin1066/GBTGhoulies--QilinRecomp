// Runtime support for lifted (recompiled) game code.
//
// Generated functions take a Context, copy the guest registers into host
// locals, run, and store back the registers they modified at every exit.
// Guest memory is flat: guest address A lives at mem + A (the runtime
// reserves the 4 GB guest space). All helpers are small inline functions so
// the host compiler can keep guest registers in host registers and fold
// everything.
//
// Build switches (for test builds; off in release):
//   QILIN_CHECKED_MEMORY  bounds-check every access against mem_size
//   QILIN_TRACE_WRITES    call trace_write() on every store
//   QILIN_TEST_HOOKS      every lifted function opens a Frame (enter_frame /
//                         leave_frame) and every backward branch ticks, so a
//                         test harness can stop runaway recursion or loops;
//                         tail calls are marked (tail_call): the frame records
//                         its entry esp, where the function's own return
//                         address is (a tail-called callee returns there)
#pragma once

// Every lifted file includes this one, so what is included here is compiled
// some 60 to 150 times on the player's own computer or phone, where the
// system's headers were a quarter to a half of a file's compile time. So a
// lifted file has next to none of them:
//  - `qilin lift` defines QILIN_LIFTED_SCALAR in a file that uses neither MMX
//    (mmx) nor packed SSE (addps and the like), which is nearly every one;
//    both are left out there.
//  - QILIN_SLIM: in such a file Clang, the compiler of every download, needs
//    neither the vector intrinsics nor <cmath> and <limits>. What is used of
//    them it has as builtins (hm in x87_math.hpp, host_sqrt, cvt_sd_i32 ...).
//  - <atomic> only where the compiler hasn't the operations built in (Relaxed).
// Measure before including anything more.
#if defined(QILIN_LIFTED_SCALAR) && defined(__clang__) && !defined(_MSC_VER)
#if __has_builtin(__builtin_elementwise_sqrt)
#if defined(__aarch64__)
#define QILIN_SLIM 1
#elif defined(__x86_64__)
#if __has_builtin(__builtin_ia32_cvtss2si) && __has_builtin(__builtin_ia32_cvttss2si) && __has_builtin(__builtin_ia32_cvtsd2si) && \
    __has_builtin(__builtin_ia32_cvttsd2si) && __has_builtin(__builtin_ia32_cvtsd2si64) && __has_builtin(__builtin_ia32_cvttsd2si64) && \
    __has_builtin(__builtin_ia32_minss) && __has_builtin(__builtin_ia32_maxss)
#define QILIN_SLIM 1
#endif
#endif
#endif
#endif
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#if !defined(QILIN_SLIM)
#include <cmath>
#include <limits>
#include <type_traits>
#endif
#if !defined(__GNUC__)
#include <atomic>
#endif

// The host's vector instructions for MMX's operations (mmx, below).
#if defined(__x86_64__) || defined(_M_X64)
#define QILIN_MMX_SSE2 1
#if !defined(QILIN_SLIM)
#include <emmintrin.h>
#endif
#elif defined(__aarch64__) || defined(_M_ARM64)
#define QILIN_MMX_NEON 1
#if !defined(QILIN_SLIM)
#include <arm_neon.h>
#endif
#endif

#include "x87_math.hpp"

// ---- Floating point must be bit-exact IEEE single/double: no contraction into
// fused multiply-add, no fast-math. Clang and MSVC take pragmas; GCC needs
// -ffp-contract=off on the command line (the qilin_runtime CMake target adds it).
#if defined(__FAST_MATH__)
#error "lifted code must not be built with -ffast-math: SSE results would no longer be bit-exact"
#endif
#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#elif defined(_MSC_VER)
#pragma fp_contract(off)
#pragma float_control(precise, on)
#endif

// The small helpers lifted code calls at nearly every instruction are
// always inlined: in a function of thousands of lines MSVC's inliner runs
// out of budget and calls even a three-instruction helper. Their rare cases
// are kept out of line instead (QILIN_COLD).
#if defined(_MSC_VER) && !defined(__clang__)
#define QILIN_HOT __forceinline
#define QILIN_COLD __declspec(noinline)
#else
#define QILIN_HOT [[gnu::always_inline]] inline
#define QILIN_COLD [[gnu::noinline, gnu::cold]]
#endif

// The value of v, a float in a floating-point register, that the compiler can
// know nothing about: an empty asm. In the rare case of an SSE operation
// (sse_result) it keeps the operands' bits from being asked for as integers:
// asked for that way there, Clang loaded and kept them in general registers on
// the common path too, moving each across for the operation. (MSVC has no
// inline asm for x64.)
#if defined(__GNUC__) && defined(__x86_64__)
#define QILIN_FLOAT_OPAQUE(v) __asm__("" : "+x"(v))
#elif defined(__GNUC__) && defined(__aarch64__)
#define QILIN_FLOAT_OPAQUE(v) __asm__("" : "+w"(v))
#else
#define QILIN_FLOAT_OPAQUE(v) ((void)0)
#endif

static_assert(std::endian::native == std::endian::little, "guest memory access assumes a little-endian host");

namespace qilin::rt {

struct Xmm {
    uint32_t u[4];
};

struct Context {
    uint32_t eax, ecx, edx, ebx, esp, ebp, esi, edi;
    uint32_t eflags;  // not modelled across calls yet; reserved
    uint32_t ret_to;  // return address popped by the last `ret` (callers check it)
    uint32_t fs_base; // guest address of the thread's TIB: fs:[0] heads its exception-registration chain
    Xmm xmm[8];
    // x87 (slice 3). Registers are doubles, in physical order: ST(i) is
    // st[(ftop + i) & 7]. See the x87 section below for why doubles are exact.
    double st[8];
    uint32_t ftop;  // TOP
    // Tags relative to TOP: bit i set, ST(i) (register (ftop + i) & 7) holds a
    // value. Relative, so that the lifted code keeping the stack in locals,
    // whose tags are relative to its own base, moves them at a call or a
    // return by a shift known at lift time (tag_rotl), not by TOP.
    uint32_t ftag;
    uint32_t fpcw;  // control word: precision control in bits 8-9, rounding in 10-11
    uint32_t fpsw;  // status word except TOP: condition codes C0-C3, sticky exception bits
    uint8_t* mem;
    uint64_t mem_size;
    // MMX registers. On the hardware they alias the x87 registers' mantissas;
    // here they're separate (the x87 registers are doubles), and MMX
    // instructions set the x87 state as the hardware does: TOP 0 and every
    // register in use, then emms marks them all empty. XGraphics' swizzler
    // uses them between an x87-free entry and its emms.
    uint64_t mm[8];
};

// Fail loudly: unknown jump-table index, divide error, int3, bad access...
[[noreturn]] void trap(uint32_t guest_addr, const char* why);
void before_entry(Context& c, uint32_t fn);
void after_return(Context& c, uint32_t fn);
bool instead_of(Context& c, uint32_t fn);  // whether native code did the whole function, its return with it

// ---------------------------------------------------------------- calls
// A lifted function ends with its guest `ret`, which pops the return address
// into c.ret_to. Direct calls are plain C++ calls (fn_XXXXXXXX(c)); after one
// returns, the caller checks it came back to the call site.
QILIN_HOT void check_return(const Context& c, uint32_t expect, uint32_t at) {
    if (c.ret_to != expect) [[unlikely]]
        trap(at, "callee returned somewhere other than its call site");
}
// The same after a small leaf run inline (il_XXXXXXXX), which hands back the
// return address its `ret` popped instead of leaving it in c.ret_to.
QILIN_HOT void check_return(uint32_t back, uint32_t expect, uint32_t at) {
    if (back != expect) [[unlikely]]
        trap(at, "callee returned somewhere other than its call site");
}

// Indirect call or jump to a guest address (call [eax+0x14], jmp eax): the
// lifted function at `target` from the generated table, else call_unlifted.
// Defined in dispatch.cpp.
void call(Context& c, uint32_t target);

// One word (a flag, a pointer) that threads read and write whole, in no order
// against anything else: std::atomic's relaxed operations, without <atomic>
// where the compiler has them built in.
template <typename T>
class Relaxed {
public:
    constexpr Relaxed(T v = T()) : v_(v) {}
    Relaxed(const Relaxed&) = delete;
    Relaxed& operator=(const Relaxed&) = delete;
#if defined(__GNUC__)
    QILIN_HOT T load() const { return __atomic_load_n(&v_, __ATOMIC_RELAXED); }
    QILIN_HOT void store(T v) { __atomic_store_n(&v_, v, __ATOMIC_RELAXED); }

private:
    T v_;
#else
    QILIN_HOT T load() const { return v_.load(std::memory_order_relaxed); }
    QILIN_HOT void store(T v) { v_.store(v, std::memory_order_relaxed); }

private:
    std::atomic<T> v_;
#endif
};

// Code with no lifted body: library code that is replaced by native
// implementations (HLE), or game code that doesn't lift yet. Entered like
// the guest function: the return address is on the guest stack, and it must
// leave the Context as that function's `ret` would (esp popped, c.ret_to
// set). Provided by whatever links the generated code: the runtime, or the
// differential test, which runs the original bytes.
void call_unlifted(Context& c, uint32_t target);
// The same from a direct call's stub (stubs.cpp), which always has the one
// target: the runtime keeps what it found for it in `known`, so the next call
// looks nothing up. What it points at is the runtime's own affair.
struct UnliftedSite {
    uint32_t target;
    Relaxed<const void*> known{nullptr};
};
void call_unlifted(Context& c, UnliftedSite& site);
// Whether target has a lifted body in the generated table.
bool is_lifted(uint32_t target);

// Device registers: a load or store at a constant address in the Xbox's
// register space (kMmioLo..kMmioHi: the NV2A at 0xFD000000, the APU at
// 0xFE800000 …) is lifted to these, which the runtime implements.
inline constexpr uint32_t kMmioLo = 0xFD000000u, kMmioHi = 0xFF000000u;
uint32_t mmio_read32(uint32_t addr, uint32_t at);
void mmio_write32(uint32_t addr, uint32_t value, uint32_t at);

// rdtsc: the time-stamp counter, which the runtime keeps at the Xbox's
// 733 MHz on the host's clock (the same count QueryPerformanceCounter gives).
uint64_t rdtsc(uint32_t at);

// ---- MMX: 64-bit registers as 8, 4 or 2 lanes, each operation as the CPU's.
// mmx::scalar is the definition, lane by lane in plain C++. On x86-64 and
// ARM64 the operations lifted code calls (mmx::paddw and the rest) are the
// host's own vector instructions for them (SSE2's on the low half of a
// register; NEON's 64-bit vectors), which give the same bits: the tests
// check each against the definition. The game's video decoder (Bink)
// converts every frame's colours with these, a few million a frame.
#if !defined(QILIN_LIFTED_SCALAR)
namespace mmx {
namespace scalar {
template <typename L, typename F>
inline uint64_t lanes(uint64_t a, uint64_t b, F f) {
    constexpr int bits = int(sizeof(L) * 8);
    constexpr uint64_t mask = bits == 64 ? ~0ull : (1ull << (bits & 63)) - 1;  // (& 63: MSVC warns about the branch not taken)
    uint64_t r = 0;
    for (int k = 0; k < 64; k += bits) r |= (uint64_t(f(L((a >> k) & mask), L((b >> k) & mask))) & mask) << k;
    return r;
}
inline uint64_t paddw(uint64_t a, uint64_t b) { return lanes<uint16_t>(a, b, [](uint16_t x, uint16_t y) { return uint16_t(x + y); }); }
inline uint64_t paddsw(uint64_t a, uint64_t b) {
    return lanes<uint16_t>(a, b, [](uint16_t x, uint16_t y) {
        const int32_t v = int32_t(int16_t(x)) + int32_t(int16_t(y));
        return uint16_t(int16_t(v < -32768 ? -32768 : v > 32767 ? 32767 : v));
    });
}
inline uint64_t psubusw(uint64_t a, uint64_t b) { return lanes<uint16_t>(a, b, [](uint16_t x, uint16_t y) { return uint16_t(x > y ? x - y : 0); }); }
inline uint64_t pmullw(uint64_t a, uint64_t b) {
    return lanes<uint16_t>(a, b, [](uint16_t x, uint16_t y) { return uint16_t(uint32_t(int32_t(int16_t(x)) * int32_t(int16_t(y)))); });
}
inline uint64_t pmulhw(uint64_t a, uint64_t b) {
    return lanes<uint16_t>(a, b, [](uint16_t x, uint16_t y) { return uint16_t(uint32_t(int32_t(int16_t(x)) * int32_t(int16_t(y))) >> 16); });
}
// Shifts by a count from a register, memory or an immediate: past the lane's width, 0.
template <typename L>
inline uint64_t shl(uint64_t a, uint64_t n) {
    if (n >= sizeof(L) * 8) return 0;
    return lanes<L>(a, 0, [n](L x, L) { return L(x << n); });
}
template <typename L>
inline uint64_t shr(uint64_t a, uint64_t n) {
    if (n >= sizeof(L) * 8) return 0;
    return lanes<L>(a, 0, [n](L x, L) { return L(x >> n); });
}
template <typename L>
inline uint64_t add(uint64_t a, uint64_t b) { return lanes<L>(a, b, [](L x, L y) { return L(x + y); }); }
template <typename L>
inline uint64_t sub(uint64_t a, uint64_t b) { return lanes<L>(a, b, [](L x, L y) { return L(x - y); }); }
inline uint64_t psubsw(uint64_t a, uint64_t b) {
    return lanes<uint16_t>(a, b, [](uint16_t x, uint16_t y) {
        const int32_t v = int32_t(int16_t(x)) - int32_t(int16_t(y));
        return uint16_t(int16_t(v < -32768 ? -32768 : v > 32767 ? 32767 : v));
    });
}
// Packs with saturation: a's lanes to the low half, b's to the high.
inline uint64_t packssdw(uint64_t a, uint64_t b) {
    auto sat = [](uint32_t v) { const int32_t x = int32_t(v); return uint64_t(uint16_t(int16_t(x < -32768 ? -32768 : x > 32767 ? 32767 : x))); };
    return sat(uint32_t(a)) | sat(uint32_t(a >> 32)) << 16 | sat(uint32_t(b)) << 32 | sat(uint32_t(b >> 32)) << 48;
}
inline uint64_t packsswb(uint64_t a, uint64_t b) {
    uint64_t r = 0;
    for (int k = 0; k < 8; ++k) {
        const int32_t x = int16_t(uint16_t((k < 4 ? a : b) >> (16 * (k & 3))));
        r |= uint64_t(uint8_t(int8_t(x < -128 ? -128 : x > 127 ? 127 : x))) << (8 * k);
    }
    return r;
}
inline uint64_t packuswb(uint64_t a, uint64_t b) {
    uint64_t r = 0;
    for (int k = 0; k < 8; ++k) {
        const int32_t x = int16_t(uint16_t((k < 4 ? a : b) >> (16 * (k & 3))));
        r |= uint64_t(uint8_t(x < 0 ? 0 : x > 255 ? 255 : x)) << (8 * k);
    }
    return r;
}
// pmaddwd: each pair of signed 16-bit products summed into a 32-bit lane.
inline uint64_t pmaddwd(uint64_t a, uint64_t b) {
    auto w = [](uint64_t v, int k) { return int32_t(int16_t(uint16_t(v >> (16 * k)))); };
    const uint32_t lo = uint32_t(w(a, 0) * w(b, 0)) + uint32_t(w(a, 1) * w(b, 1));  // unsigned: 0x8000 * 0x8000 twice wraps, as the CPU's
    const uint32_t hi = uint32_t(w(a, 2) * w(b, 2)) + uint32_t(w(a, 3) * w(b, 3));
    return uint64_t(lo) | uint64_t(hi) << 32;
}
// Arithmetic shifts: past the lane's width, every bit the sign.
template <typename L>
inline uint64_t sar(uint64_t a, uint64_t n) {
    using U = std::make_unsigned_t<L>;
    const int k = n >= sizeof(L) * 8 ? int(sizeof(L) * 8 - 1) : int(n);
    return lanes<U>(a, 0, [k](U x, U) { return U(L(x) >> k); });
}
// Comparisons: each lane all ones where it holds, else 0. pcmpgt is signed.
template <typename L>
inline uint64_t cmpeq(uint64_t a, uint64_t b) { return lanes<L>(a, b, [](L x, L y) { return L(x == y ? ~L(0) : L(0)); }); }
template <typename S>
inline uint64_t cmpgt(uint64_t a, uint64_t b) {
    using U = std::make_unsigned_t<S>;
    return lanes<U>(a, b, [](U x, U y) { return U(S(x) > S(y) ? ~U(0) : U(0)); });
}
// pavgb / pavgw: (a + b + 1) >> 1, unsigned, without overflow.
template <typename L>
inline uint64_t avg(uint64_t a, uint64_t b) { return lanes<L>(a, b, [](L x, L y) { return L((uint32_t(x) + uint32_t(y) + 1u) >> 1); }); }
// pminub, pmaxub (unsigned bytes), pminsw, pmaxsw (signed words).
template <typename S>
inline uint64_t min(uint64_t a, uint64_t b) {
    using U = std::make_unsigned_t<S>;
    return lanes<U>(a, b, [](U x, U y) { return S(x) < S(y) ? x : y; });
}
template <typename S>
inline uint64_t max(uint64_t a, uint64_t b) {
    using U = std::make_unsigned_t<S>;
    return lanes<U>(a, b, [](U x, U y) { return S(x) > S(y) ? x : y; });
}
// Saturating add and subtract, signed or unsigned by the lane type.
template <typename S>
inline uint64_t addsat(uint64_t a, uint64_t b) {
    using U = std::make_unsigned_t<S>;
    return lanes<U>(a, b, [](U x, U y) {
        const int32_t v = int32_t(S(x)) + int32_t(S(y));
        const int32_t lo = int32_t(std::numeric_limits<S>::min()), hi = int32_t(std::numeric_limits<S>::max());
        return U(S(v < lo ? lo : v > hi ? hi : v));
    });
}
template <typename S>
inline uint64_t subsat(uint64_t a, uint64_t b) {
    using U = std::make_unsigned_t<S>;
    return lanes<U>(a, b, [](U x, U y) {
        const int32_t v = int32_t(S(x)) - int32_t(S(y));
        const int32_t lo = int32_t(std::numeric_limits<S>::min()), hi = int32_t(std::numeric_limits<S>::max());
        return U(S(v < lo ? lo : v > hi ? hi : v));
    });
}
inline uint64_t pmulhuw(uint64_t a, uint64_t b) {
    return lanes<uint16_t>(a, b, [](uint16_t x, uint16_t y) { return uint16_t((uint32_t(x) * uint32_t(y)) >> 16); });
}
// Unpacks: the low (or high) halves of a and b, interleaved a, b, a, b.
template <typename L>
inline uint64_t unpack(uint64_t a, uint64_t b, bool high) {
    constexpr int bits = int(sizeof(L) * 8);
    constexpr uint64_t mask = bits == 64 ? ~0ull : (1ull << (bits & 63)) - 1;  // (& 63: MSVC warns about the branch not taken)
    if (high) a >>= 32, b >>= 32;
    uint64_t r = 0;
    for (int k = 0; k < 32 / bits; ++k) {
        r |= ((a >> (k * bits)) & mask) << (2 * k * bits);
        r |= ((b >> (k * bits)) & mask) << ((2 * k + 1) * bits);
    }
    return r;
}
}  // namespace scalar

#if defined(QILIN_MMX_SSE2)
namespace simd {
inline __m128i v(uint64_t a) { return _mm_cvtsi64_si128(static_cast<long long>(a)); }
inline uint64_t u(__m128i x) { return uint64_t(_mm_cvtsi128_si64(x)); }
inline __m128i count(uint64_t n) { return _mm_cvtsi32_si128(int(n)); }
}  // namespace simd
inline uint64_t paddw(uint64_t a, uint64_t b) { return simd::u(_mm_add_epi16(simd::v(a), simd::v(b))); }
inline uint64_t paddsw(uint64_t a, uint64_t b) { return simd::u(_mm_adds_epi16(simd::v(a), simd::v(b))); }
inline uint64_t psubusw(uint64_t a, uint64_t b) { return simd::u(_mm_subs_epu16(simd::v(a), simd::v(b))); }
inline uint64_t psubsw(uint64_t a, uint64_t b) { return simd::u(_mm_subs_epi16(simd::v(a), simd::v(b))); }
inline uint64_t pmullw(uint64_t a, uint64_t b) { return simd::u(_mm_mullo_epi16(simd::v(a), simd::v(b))); }
inline uint64_t pmulhw(uint64_t a, uint64_t b) { return simd::u(_mm_mulhi_epi16(simd::v(a), simd::v(b))); }
inline uint64_t pmulhuw(uint64_t a, uint64_t b) { return simd::u(_mm_mulhi_epu16(simd::v(a), simd::v(b))); }
inline uint64_t pmaddwd(uint64_t a, uint64_t b) { return simd::u(_mm_madd_epi16(simd::v(a), simd::v(b))); }
template <typename L>
inline uint64_t shl(uint64_t a, uint64_t n) {
    if (n >= sizeof(L) * 8) return 0;
    if constexpr (sizeof(L) == 2) return simd::u(_mm_sll_epi16(simd::v(a), simd::count(n)));
    else if constexpr (sizeof(L) == 4) return simd::u(_mm_sll_epi32(simd::v(a), simd::count(n)));
    else if constexpr (sizeof(L) == 8) return a << n;
    else return scalar::shl<L>(a, n);
}
template <typename L>
inline uint64_t shr(uint64_t a, uint64_t n) {
    if (n >= sizeof(L) * 8) return 0;
    if constexpr (sizeof(L) == 2) return simd::u(_mm_srl_epi16(simd::v(a), simd::count(n)));
    else if constexpr (sizeof(L) == 4) return simd::u(_mm_srl_epi32(simd::v(a), simd::count(n)));
    else if constexpr (sizeof(L) == 8) return a >> n;
    else return scalar::shr<L>(a, n);
}
template <typename L>
inline uint64_t sar(uint64_t a, uint64_t n) {
    const uint64_t k = n >= sizeof(L) * 8 ? sizeof(L) * 8 - 1 : n;
    if constexpr (sizeof(L) == 2) return simd::u(_mm_sra_epi16(simd::v(a), simd::count(k)));
    else if constexpr (sizeof(L) == 4) return simd::u(_mm_sra_epi32(simd::v(a), simd::count(k)));
    else return scalar::sar<L>(a, n);
}
template <typename L>
inline uint64_t add(uint64_t a, uint64_t b) {
    if constexpr (sizeof(L) == 1) return simd::u(_mm_add_epi8(simd::v(a), simd::v(b)));
    else if constexpr (sizeof(L) == 2) return simd::u(_mm_add_epi16(simd::v(a), simd::v(b)));
    else if constexpr (sizeof(L) == 4) return simd::u(_mm_add_epi32(simd::v(a), simd::v(b)));
    else return a + b;
}
template <typename L>
inline uint64_t sub(uint64_t a, uint64_t b) {
    if constexpr (sizeof(L) == 1) return simd::u(_mm_sub_epi8(simd::v(a), simd::v(b)));
    else if constexpr (sizeof(L) == 2) return simd::u(_mm_sub_epi16(simd::v(a), simd::v(b)));
    else if constexpr (sizeof(L) == 4) return simd::u(_mm_sub_epi32(simd::v(a), simd::v(b)));
    else return a - b;
}
// The packs: a's lanes then b's, side by side in one register, packed with itself.
inline uint64_t packssdw(uint64_t a, uint64_t b) {
    const __m128i x = _mm_unpacklo_epi64(simd::v(a), simd::v(b));
    return simd::u(_mm_packs_epi32(x, x));
}
inline uint64_t packsswb(uint64_t a, uint64_t b) {
    const __m128i x = _mm_unpacklo_epi64(simd::v(a), simd::v(b));
    return simd::u(_mm_packs_epi16(x, x));
}
inline uint64_t packuswb(uint64_t a, uint64_t b) {
    const __m128i x = _mm_unpacklo_epi64(simd::v(a), simd::v(b));
    return simd::u(_mm_packus_epi16(x, x));
}
template <typename L>
inline uint64_t cmpeq(uint64_t a, uint64_t b) {
    if constexpr (sizeof(L) == 1) return simd::u(_mm_cmpeq_epi8(simd::v(a), simd::v(b)));
    else if constexpr (sizeof(L) == 2) return simd::u(_mm_cmpeq_epi16(simd::v(a), simd::v(b)));
    else if constexpr (sizeof(L) == 4) return simd::u(_mm_cmpeq_epi32(simd::v(a), simd::v(b)));
    else return scalar::cmpeq<L>(a, b);
}
template <typename S>
inline uint64_t cmpgt(uint64_t a, uint64_t b) {
    if constexpr (sizeof(S) == 1) return simd::u(_mm_cmpgt_epi8(simd::v(a), simd::v(b)));
    else if constexpr (sizeof(S) == 2) return simd::u(_mm_cmpgt_epi16(simd::v(a), simd::v(b)));
    else if constexpr (sizeof(S) == 4) return simd::u(_mm_cmpgt_epi32(simd::v(a), simd::v(b)));
    else return scalar::cmpgt<S>(a, b);
}
template <typename L>
inline uint64_t avg(uint64_t a, uint64_t b) {
    if constexpr (sizeof(L) == 1) return simd::u(_mm_avg_epu8(simd::v(a), simd::v(b)));
    else if constexpr (sizeof(L) == 2) return simd::u(_mm_avg_epu16(simd::v(a), simd::v(b)));
    else return scalar::avg<L>(a, b);
}
// SSE2 has the unsigned byte and the signed word minimum and maximum, the four MMX has.
template <typename S>
inline uint64_t min(uint64_t a, uint64_t b) {
    if constexpr (sizeof(S) == 1 && std::is_unsigned_v<S>) return simd::u(_mm_min_epu8(simd::v(a), simd::v(b)));
    else if constexpr (sizeof(S) == 2 && std::is_signed_v<S>) return simd::u(_mm_min_epi16(simd::v(a), simd::v(b)));
    else return scalar::min<S>(a, b);
}
template <typename S>
inline uint64_t max(uint64_t a, uint64_t b) {
    if constexpr (sizeof(S) == 1 && std::is_unsigned_v<S>) return simd::u(_mm_max_epu8(simd::v(a), simd::v(b)));
    else if constexpr (sizeof(S) == 2 && std::is_signed_v<S>) return simd::u(_mm_max_epi16(simd::v(a), simd::v(b)));
    else return scalar::max<S>(a, b);
}
template <typename S>
inline uint64_t addsat(uint64_t a, uint64_t b) {
    if constexpr (sizeof(S) == 1 && std::is_unsigned_v<S>) return simd::u(_mm_adds_epu8(simd::v(a), simd::v(b)));
    else if constexpr (sizeof(S) == 1) return simd::u(_mm_adds_epi8(simd::v(a), simd::v(b)));
    else if constexpr (sizeof(S) == 2 && std::is_unsigned_v<S>) return simd::u(_mm_adds_epu16(simd::v(a), simd::v(b)));
    else if constexpr (sizeof(S) == 2) return simd::u(_mm_adds_epi16(simd::v(a), simd::v(b)));
    else return scalar::addsat<S>(a, b);
}
template <typename S>
inline uint64_t subsat(uint64_t a, uint64_t b) {
    if constexpr (sizeof(S) == 1 && std::is_unsigned_v<S>) return simd::u(_mm_subs_epu8(simd::v(a), simd::v(b)));
    else if constexpr (sizeof(S) == 1) return simd::u(_mm_subs_epi8(simd::v(a), simd::v(b)));
    else if constexpr (sizeof(S) == 2 && std::is_unsigned_v<S>) return simd::u(_mm_subs_epu16(simd::v(a), simd::v(b)));
    else if constexpr (sizeof(S) == 2) return simd::u(_mm_subs_epi16(simd::v(a), simd::v(b)));
    else return scalar::subsat<S>(a, b);
}
// The unpacks: SSE2's low unpack of the two holds MMX's low unpack in its low half and its high one above.
template <typename L>
inline uint64_t unpack(uint64_t a, uint64_t b, bool high) {
    __m128i x;
    if constexpr (sizeof(L) == 1) x = _mm_unpacklo_epi8(simd::v(a), simd::v(b));
    else if constexpr (sizeof(L) == 2) x = _mm_unpacklo_epi16(simd::v(a), simd::v(b));
    else if constexpr (sizeof(L) == 4) x = _mm_unpacklo_epi32(simd::v(a), simd::v(b));
    else return scalar::unpack<L>(a, b, high);
    return simd::u(high ? _mm_srli_si128(x, 8) : x);
}
#elif defined(QILIN_MMX_NEON)
namespace simd {
inline uint64_t u(uint16x4_t x) { return vget_lane_u64(vreinterpret_u64_u16(x), 0); }
inline uint64_t u(int16x4_t x) { return vget_lane_u64(vreinterpret_u64_s16(x), 0); }
inline uint64_t u(uint32x2_t x) { return vget_lane_u64(vreinterpret_u64_u32(x), 0); }
inline uint64_t u(int32x2_t x) { return vget_lane_u64(vreinterpret_u64_s32(x), 0); }
inline uint64_t u(uint8x8_t x) { return vget_lane_u64(vreinterpret_u64_u8(x), 0); }
inline uint64_t u(int8x8_t x) { return vget_lane_u64(vreinterpret_u64_s8(x), 0); }
}  // namespace simd
inline uint64_t paddw(uint64_t a, uint64_t b) { return simd::u(vadd_u16(vcreate_u16(a), vcreate_u16(b))); }
inline uint64_t paddsw(uint64_t a, uint64_t b) { return simd::u(vqadd_s16(vcreate_s16(a), vcreate_s16(b))); }
inline uint64_t psubusw(uint64_t a, uint64_t b) { return simd::u(vqsub_u16(vcreate_u16(a), vcreate_u16(b))); }
inline uint64_t psubsw(uint64_t a, uint64_t b) { return simd::u(vqsub_s16(vcreate_s16(a), vcreate_s16(b))); }
inline uint64_t pmullw(uint64_t a, uint64_t b) { return simd::u(vmul_u16(vcreate_u16(a), vcreate_u16(b))); }
inline uint64_t pmulhw(uint64_t a, uint64_t b) { return simd::u(vshrn_n_s32(vmull_s16(vcreate_s16(a), vcreate_s16(b)), 16)); }
inline uint64_t pmulhuw(uint64_t a, uint64_t b) { return simd::u(vshrn_n_u32(vmull_u16(vcreate_u16(a), vcreate_u16(b)), 16)); }
inline uint64_t pmaddwd(uint64_t a, uint64_t b) {
    const int32x4_t p = vmull_s16(vcreate_s16(a), vcreate_s16(b));
    return simd::u(vpadd_s32(vget_low_s32(p), vget_high_s32(p)));
}
template <typename L>
inline uint64_t shl(uint64_t a, uint64_t n) {
    if (n >= sizeof(L) * 8) return 0;
    if constexpr (sizeof(L) == 2) return simd::u(vshl_u16(vcreate_u16(a), vdup_n_s16(int16_t(n))));
    else if constexpr (sizeof(L) == 4) return simd::u(vshl_u32(vcreate_u32(a), vdup_n_s32(int32_t(n))));
    else if constexpr (sizeof(L) == 8) return a << n;
    else return scalar::shl<L>(a, n);
}
template <typename L>
inline uint64_t shr(uint64_t a, uint64_t n) {
    if (n >= sizeof(L) * 8) return 0;
    if constexpr (sizeof(L) == 2) return simd::u(vshl_u16(vcreate_u16(a), vdup_n_s16(int16_t(-int(n)))));
    else if constexpr (sizeof(L) == 4) return simd::u(vshl_u32(vcreate_u32(a), vdup_n_s32(-int32_t(n))));
    else if constexpr (sizeof(L) == 8) return a >> n;
    else return scalar::shr<L>(a, n);
}
template <typename L>
inline uint64_t sar(uint64_t a, uint64_t n) {
    const int k = n >= sizeof(L) * 8 ? int(sizeof(L) * 8 - 1) : int(n);
    if constexpr (sizeof(L) == 2) return simd::u(vshl_s16(vcreate_s16(a), vdup_n_s16(int16_t(-k))));
    else if constexpr (sizeof(L) == 4) return simd::u(vshl_s32(vcreate_s32(a), vdup_n_s32(-k)));
    else return scalar::sar<L>(a, n);
}
template <typename L>
inline uint64_t add(uint64_t a, uint64_t b) {
    if constexpr (sizeof(L) == 1) return simd::u(vadd_u8(vcreate_u8(a), vcreate_u8(b)));
    else if constexpr (sizeof(L) == 2) return simd::u(vadd_u16(vcreate_u16(a), vcreate_u16(b)));
    else if constexpr (sizeof(L) == 4) return simd::u(vadd_u32(vcreate_u32(a), vcreate_u32(b)));
    else return a + b;
}
template <typename L>
inline uint64_t sub(uint64_t a, uint64_t b) {
    if constexpr (sizeof(L) == 1) return simd::u(vsub_u8(vcreate_u8(a), vcreate_u8(b)));
    else if constexpr (sizeof(L) == 2) return simd::u(vsub_u16(vcreate_u16(a), vcreate_u16(b)));
    else if constexpr (sizeof(L) == 4) return simd::u(vsub_u32(vcreate_u32(a), vcreate_u32(b)));
    else return a - b;
}
inline uint64_t packssdw(uint64_t a, uint64_t b) { return simd::u(vqmovn_s32(vcombine_s32(vcreate_s32(a), vcreate_s32(b)))); }
inline uint64_t packsswb(uint64_t a, uint64_t b) { return simd::u(vqmovn_s16(vcombine_s16(vcreate_s16(a), vcreate_s16(b)))); }
inline uint64_t packuswb(uint64_t a, uint64_t b) { return simd::u(vqmovun_s16(vcombine_s16(vcreate_s16(a), vcreate_s16(b)))); }
template <typename L>
inline uint64_t cmpeq(uint64_t a, uint64_t b) {
    if constexpr (sizeof(L) == 1) return simd::u(vceq_u8(vcreate_u8(a), vcreate_u8(b)));
    else if constexpr (sizeof(L) == 2) return simd::u(vceq_u16(vcreate_u16(a), vcreate_u16(b)));
    else if constexpr (sizeof(L) == 4) return simd::u(vceq_u32(vcreate_u32(a), vcreate_u32(b)));
    else return scalar::cmpeq<L>(a, b);
}
template <typename S>
inline uint64_t cmpgt(uint64_t a, uint64_t b) {
    if constexpr (sizeof(S) == 1) return simd::u(vcgt_s8(vcreate_s8(a), vcreate_s8(b)));
    else if constexpr (sizeof(S) == 2) return simd::u(vcgt_s16(vcreate_s16(a), vcreate_s16(b)));
    else if constexpr (sizeof(S) == 4) return simd::u(vcgt_s32(vcreate_s32(a), vcreate_s32(b)));
    else return scalar::cmpgt<S>(a, b);
}
template <typename L>
inline uint64_t avg(uint64_t a, uint64_t b) {
    if constexpr (sizeof(L) == 1) return simd::u(vrhadd_u8(vcreate_u8(a), vcreate_u8(b)));
    else if constexpr (sizeof(L) == 2) return simd::u(vrhadd_u16(vcreate_u16(a), vcreate_u16(b)));
    else return scalar::avg<L>(a, b);
}
template <typename S>
inline uint64_t min(uint64_t a, uint64_t b) {
    if constexpr (sizeof(S) == 1 && std::is_unsigned_v<S>) return simd::u(vmin_u8(vcreate_u8(a), vcreate_u8(b)));
    else if constexpr (sizeof(S) == 2 && std::is_signed_v<S>) return simd::u(vmin_s16(vcreate_s16(a), vcreate_s16(b)));
    else return scalar::min<S>(a, b);
}
template <typename S>
inline uint64_t max(uint64_t a, uint64_t b) {
    if constexpr (sizeof(S) == 1 && std::is_unsigned_v<S>) return simd::u(vmax_u8(vcreate_u8(a), vcreate_u8(b)));
    else if constexpr (sizeof(S) == 2 && std::is_signed_v<S>) return simd::u(vmax_s16(vcreate_s16(a), vcreate_s16(b)));
    else return scalar::max<S>(a, b);
}
template <typename S>
inline uint64_t addsat(uint64_t a, uint64_t b) {
    if constexpr (sizeof(S) == 1 && std::is_unsigned_v<S>) return simd::u(vqadd_u8(vcreate_u8(a), vcreate_u8(b)));
    else if constexpr (sizeof(S) == 1) return simd::u(vqadd_s8(vcreate_s8(a), vcreate_s8(b)));
    else if constexpr (sizeof(S) == 2 && std::is_unsigned_v<S>) return simd::u(vqadd_u16(vcreate_u16(a), vcreate_u16(b)));
    else if constexpr (sizeof(S) == 2) return simd::u(vqadd_s16(vcreate_s16(a), vcreate_s16(b)));
    else return scalar::addsat<S>(a, b);
}
template <typename S>
inline uint64_t subsat(uint64_t a, uint64_t b) {
    if constexpr (sizeof(S) == 1 && std::is_unsigned_v<S>) return simd::u(vqsub_u8(vcreate_u8(a), vcreate_u8(b)));
    else if constexpr (sizeof(S) == 1) return simd::u(vqsub_s8(vcreate_s8(a), vcreate_s8(b)));
    else if constexpr (sizeof(S) == 2 && std::is_unsigned_v<S>) return simd::u(vqsub_u16(vcreate_u16(a), vcreate_u16(b)));
    else if constexpr (sizeof(S) == 2) return simd::u(vqsub_s16(vcreate_s16(a), vcreate_s16(b)));
    else return scalar::subsat<S>(a, b);
}
template <typename L>
inline uint64_t unpack(uint64_t a, uint64_t b, bool high) {
    if constexpr (sizeof(L) == 1) return simd::u(high ? vzip2_u8(vcreate_u8(a), vcreate_u8(b)) : vzip1_u8(vcreate_u8(a), vcreate_u8(b)));
    else if constexpr (sizeof(L) == 2) return simd::u(high ? vzip2_u16(vcreate_u16(a), vcreate_u16(b)) : vzip1_u16(vcreate_u16(a), vcreate_u16(b)));
    else if constexpr (sizeof(L) == 4) return simd::u(high ? vzip2_u32(vcreate_u32(a), vcreate_u32(b)) : vzip1_u32(vcreate_u32(a), vcreate_u32(b)));
    else return scalar::unpack<L>(a, b, high);
}
#else
using namespace scalar;
#endif
}  // namespace mmx
#endif  // !QILIN_LIFTED_SCALAR

#if defined(QILIN_TRACE_WRITES)
void trace_write(uint32_t addr, uint32_t size);
#endif

// Preemption (host/sched.cpp): set when another guest thread should run or
// a DPC is queued; lifted code checks it at its backward branches.
inline Relaxed<bool> g_preempt{false};
void preempt();
#define QILIN_PREEMPT_POINT()                                                   \
    do {                                                                        \
        if (::qilin::rt::g_preempt.load()) [[unlikely]]                         \
            ::qilin::rt::preempt();                                             \
    } while (0)

#if defined(QILIN_TEST_HOOKS)
void enter_frame(uint32_t fn, uint32_t entry_esp);
void leave_frame();
struct Frame {
    Frame(uint32_t fn, uint32_t entry_esp) { enter_frame(fn, entry_esp); }
    ~Frame() { leave_frame(); }
    Frame(const Frame&) = delete;
    Frame& operator=(const Frame&) = delete;
};
void tick();
void tail_call();
#define QILIN_FRAME(fn, esp) const ::qilin::rt::Frame qilin_frame_(fn, esp)
#define QILIN_TICK()         \
    do {                     \
        ::qilin::rt::tick(); \
        QILIN_PREEMPT_POINT(); \
    } while (0)
#define QILIN_TAIL() ::qilin::rt::tail_call()
#else
#define QILIN_FRAME(fn, esp) ((void)0)
#define QILIN_TICK() QILIN_PREEMPT_POINT()
#define QILIN_TAIL() ((void)0)
#endif

// ---------------------------------------------------------------- memory
struct Mem {
    uint8_t* base;
    uint64_t size;
};

// RAM's two kernel windows (the runtime maps them over the same pages,
// host::map_guest_ram): contiguous memory as D3D hands it out, and the
// write-combined view its surface locks return. g_ram_aliases says they're
// mapped (not in tests that use a plain buffer).
inline constexpr uint32_t kRamCachedAlias = 0x80000000u, kRamWriteCombinedAlias = 0xF0000000u;
inline bool g_ram_aliases = false;
inline uint32_t g_ram_size = 0;  // RAM's size, which is the windows' size when they're mapped
// From the end of RAM to here, the title's virtual memory (what
// NtAllocateVirtualMemory hands out), whose pages are only accessible
// once committed: guest memory is [0, kVirtualLimit) in one piece.
inline constexpr uint32_t kVirtualLimit = 0x7FFF0000u;

constexpr uint64_t lesser(uint64_t a, uint64_t b) { return a < b ? a : b; }

inline void check(const Mem& m, uint32_t a, uint64_t n, uint32_t at) {
#if defined(QILIN_CHECKED_MEMORY)
    auto inside = [&](uint32_t lo, uint64_t limit) { return a >= lo && uint64_t(a - lo) + n <= lesser(g_ram_size, limit); };
    if (uint64_t(a) + n > m.size &&
        !(g_ram_aliases && (inside(kRamCachedAlias, kMmioLo - kRamCachedAlias) ||
                            inside(kRamWriteCombinedAlias, kMmioLo - kRamWriteCombinedAlias))))
        trap(at, "guest memory access out of bounds");
#else
    (void)m; (void)a; (void)n; (void)at;
#endif
}

inline void traced(uint32_t a, uint64_t n) {
#if defined(QILIN_TRACE_WRITES)
    if (n) trace_write(a, uint32_t(n));
#else
    (void)a; (void)n;
#endif
}

inline uint8_t ld8(const Mem& m, uint32_t a, uint32_t at) { check(m, a, 1, at); return m.base[a]; }
inline uint16_t ld16(const Mem& m, uint32_t a, uint32_t at) { check(m, a, 2, at); uint16_t v; std::memcpy(&v, m.base + a, 2); return v; }
inline uint32_t ld32(const Mem& m, uint32_t a, uint32_t at) { check(m, a, 4, at); uint32_t v; std::memcpy(&v, m.base + a, 4); return v; }

uint32_t camera_far_limit(const Mem& m, uint32_t address, uint32_t pc);
uint32_t shadow_cell_edge(const Mem& m, uint32_t address, uint32_t pc);

inline void st8(const Mem& m, uint32_t a, uint8_t v, uint32_t at) { check(m, a, 1, at); traced(a, 1); m.base[a] = v; }
inline uint64_t ld64(const Mem& m, uint32_t a, uint32_t at) { check(m, a, 8, at); uint64_t v; std::memcpy(&v, m.base + a, 8); return v; }
inline void st64(const Mem& m, uint32_t a, uint64_t v, uint32_t at) { check(m, a, 8, at); traced(a, 8); std::memcpy(m.base + a, &v, 8); }
inline void st16(const Mem& m, uint32_t a, uint16_t v, uint32_t at) { check(m, a, 2, at); traced(a, 2); std::memcpy(m.base + a, &v, 2); }
inline void st32(const Mem& m, uint32_t a, uint32_t v, uint32_t at) { check(m, a, 4, at); traced(a, 4); std::memcpy(m.base + a, &v, 4); }

// The same with the address as a register and a small constant displacement
// (0 <= d < kDispMax), added in 64 bits rather than 32: the host folds d
// into the access ([x, #d] on AArch64, [base + r + d] on x86-64) and shares
// base + r between the accesses through one register. Where a + d passes
// 4 GB, the x86 wraps to the bottom of memory; the host's 64-bit sum lands
// at base + 4 GB, where the runtime maps RAM's first 64 KB once more
// (host/guest_ram.cpp, the wrap view), so the access reaches the same bytes
// as the x86's. (Only random register values do that, such as the
// difftest's with a pointer near 4 GB.) Checked builds wrap the sum
// themselves, as tests' plain buffers have no wrap view.
inline constexpr uint32_t kDispMax = 0x8000u;
QILIN_HOT uint8_t* disp(const Mem& m, uint32_t a, uint32_t d, uint64_t n, uint32_t at) {
#if defined(QILIN_CHECKED_MEMORY)
    check(m, a + d, n, at);
    return m.base + uint32_t(a + d);
#else
    (void)n; (void)at;
    return m.base + a + size_t(d);
#endif
}
inline uint8_t ld8(const Mem& m, uint32_t a, uint32_t d, uint32_t at) { return *disp(m, a, d, 1, at); }
inline uint16_t ld16(const Mem& m, uint32_t a, uint32_t d, uint32_t at) { uint16_t v; std::memcpy(&v, disp(m, a, d, 2, at), 2); return v; }
inline uint32_t ld32(const Mem& m, uint32_t a, uint32_t d, uint32_t at) { uint32_t v; std::memcpy(&v, disp(m, a, d, 4, at), 4); return v; }
inline uint64_t ld64(const Mem& m, uint32_t a, uint32_t d, uint32_t at) { uint64_t v; std::memcpy(&v, disp(m, a, d, 8, at), 8); return v; }
inline void st8(const Mem& m, uint32_t a, uint32_t d, uint8_t v, uint32_t at) { uint8_t* p = disp(m, a, d, 1, at); traced(a + d, 1); *p = v; }
inline void st16(const Mem& m, uint32_t a, uint32_t d, uint16_t v, uint32_t at) { uint8_t* p = disp(m, a, d, 2, at); traced(a + d, 2); std::memcpy(p, &v, 2); }
inline void st32(const Mem& m, uint32_t a, uint32_t d, uint32_t v, uint32_t at) { uint8_t* p = disp(m, a, d, 4, at); traced(a + d, 4); std::memcpy(p, &v, 4); }
inline void st64(const Mem& m, uint32_t a, uint32_t d, uint64_t v, uint32_t at) { uint8_t* p = disp(m, a, d, 8, at); traced(a + d, 8); std::memcpy(p, &v, 8); }

inline Xmm ld128(const Mem& m, uint32_t a, bool aligned, uint32_t at) {
    if (aligned && (a & 15)) trap(at, "misaligned 16-byte SSE access (#GP)");
    check(m, a, 16, at);
    Xmm x;
    std::memcpy(x.u, m.base + a, 16);
    return x;
}
inline void st128(const Mem& m, uint32_t a, const Xmm& x, bool aligned, uint32_t at) {
    if (aligned && (a & 15)) trap(at, "misaligned 16-byte SSE access (#GP)");
    check(m, a, 16, at);
    traced(a, 16);
    std::memcpy(m.base + a, x.u, 16);
}

// ---------------------------------------------------------------- string ops (DF = 0)
// Whole-run versions of rep stos/movs: same final registers and memory as the
// element-by-element loop, but bulk memset/memmove where that is equivalent.

inline void rep_guard(uint32_t a, uint64_t bytes, uint32_t at) {
    if (uint64_t(a) + bytes > 0x100000000ull) trap(at, "rep string operation wraps the 4 GB address space");
}

// An early-out scan may be given a count far beyond the accessible string.
// Keep each bulk read inside one page of the main memory view.
inline uint32_t rep_scan_chunk(const Mem& m, uint32_t address, uint32_t count) {
    const uint64_t limit = lesser(m.size, kVirtualLimit);
    if (address >= limit) return 0;
    return uint32_t(lesser(lesser(count, 0x1000u - (address & 0xFFFu)), limit - address));
}

// How many bytes are alike from the start: count if all are.
inline uint32_t alike_bytes(const uint8_t* a, const uint8_t* b, uint32_t count) {
    uint32_t i = 0;
    for (; count - i >= 8; i += 8) {
        uint64_t x, y;
        std::memcpy(&x, a + i, 8);
        std::memcpy(&y, b + i, 8);
        if (x != y) return i + uint32_t(std::countr_zero(x ^ y)) / 8;
    }
    while (i < count && a[i] == b[i]) ++i;
    return i;
}

inline uint8_t rep_scan8_tail(const Mem& m, uint32_t& edi, uint32_t& ecx, uint8_t needle, uint8_t last, uint32_t at) {
    while (ecx) {
        const uint32_t count = ecx >= 16 ? rep_scan_chunk(m, edi, ecx) : 0;
        if (count >= 16) {
            const uint8_t* const start = m.base + edi;
            if (const auto* hit = static_cast<const uint8_t*>(std::memchr(start, needle, count))) {
                const uint32_t consumed = uint32_t(hit - start) + 1;
                edi += consumed;
                ecx -= consumed;
                return needle;
            }
            last = start[count - 1];
            edi += count;
            ecx -= count;
            continue;
        }
        last = ld8(m, edi, at);
        ++edi;
        --ecx;
        if (last == needle) break;
    }
    return last;
}

// Forward REPNE SCASB. Return the last byte examined for the guest flags.
QILIN_HOT uint8_t rep_scan8(const Mem& m, uint32_t& edi, uint32_t& ecx, uint8_t needle, uint32_t at) {
    if (!ecx) return 0;
    const uint8_t first = ld8(m, edi, at);
    ++edi;
    --ecx;
    if (first == needle || !ecx) return first;
    return rep_scan8_tail(m, edi, ecx, needle, first, at);
}

// Forward REPE CMPSB. Keep both last operands for the guest subtraction.
QILIN_HOT void rep_compare8(const Mem& m, uint32_t& esi, uint32_t& edi, uint32_t& ecx, uint32_t& lhs,
                           uint32_t& rhs, uint32_t at) {
    while (ecx) {
        lhs = ld8(m, esi, at);
        rhs = ld8(m, edi, at);
        ++esi;
        ++edi;
        --ecx;
        if (lhs != rhs) return;
        if (ecx < 16) continue;
        const uint32_t count = uint32_t(lesser(rep_scan_chunk(m, esi, ecx), rep_scan_chunk(m, edi, ecx)));
        if (count < 16) continue;
        const uint8_t* const source = m.base + esi;
        const uint8_t* const destination = m.base + edi;
        uint32_t consumed = count;
        if (std::memcmp(source, destination, count) != 0) {
            const uint32_t alike = alike_bytes(source, destination, count);
            if (alike != count) consumed = alike + 1;
        }
        lhs = source[consumed - 1];
        rhs = destination[consumed - 1];
        esi += consumed;
        edi += consumed;
        ecx -= consumed;
        if (lhs != rhs) return;
    }
}

inline void rep_stos8(const Mem& m, uint32_t& edi, uint32_t& ecx, uint32_t eax, uint32_t at) {
    const uint64_t n = ecx;
    if (!n) return;
    rep_guard(edi, n, at);
    check(m, edi, n, at);
    traced(edi, n);
    std::memset(m.base + edi, int(eax & 0xFF), size_t(n));
    edi += uint32_t(n);
    ecx = 0;
}

inline void rep_stos32(const Mem& m, uint32_t& edi, uint32_t& ecx, uint32_t eax, uint32_t at) {
    const uint64_t n = ecx;
    if (!n) return;
    rep_guard(edi, n * 4, at);
    check(m, edi, n * 4, at);
    traced(edi, n * 4);
    uint8_t* p = m.base + edi;
    if ((eax & 0xFF) * 0x01010101u == eax) {
        std::memset(p, int(eax & 0xFF), size_t(n * 4));  // byte-uniform pattern (0, -1, ...)
    } else {
        for (uint64_t k = 0; k < n; ++k) std::memcpy(p + 4 * k, &eax, 4);
    }
    edi += uint32_t(n * 4);
    ecx = 0;
}

inline void rep_stos16(const Mem& m, uint32_t& edi, uint32_t& ecx, uint32_t eax, uint32_t at) {
    const uint64_t n = ecx;
    if (!n) return;
    rep_guard(edi, n * 2, at);
    check(m, edi, n * 2, at);
    traced(edi, n * 2);
    const uint16_t v = uint16_t(eax);
    for (uint64_t k = 0; k < n; ++k) std::memcpy(m.base + edi + 2 * k, &v, 2);
    edi += uint32_t(n * 2);
    ecx = 0;
}

// A backwards fill covers the same contiguous range, but leaves EDI below it.
inline void rep_stos_back(const Mem& m, uint32_t& edi, uint32_t& ecx, uint32_t eax, uint32_t size, uint32_t at) {
    if (!ecx) return;
    const uint64_t bytes = uint64_t(ecx) * size;
    const uint64_t span = bytes - size;
    if (edi < span) trap(at, "rep string operation wraps the 4 GB address space");
    uint32_t first = uint32_t(edi - span);
    if (size == 1) rep_stos8(m, first, ecx, eax, at);
    else if (size == 2) rep_stos16(m, first, ecx, eax, at);
    else rep_stos32(m, first, ecx, eax, at);
    edi -= uint32_t(bytes);
}

// n elements copied one at a time, each `step` bytes on from the one before,
// for runs that overlap so that a copy replicates what earlier ones wrote.
// Each is read whole before it is written (it may overlap itself), as a load
// and a store of its size: with the size known only at run time, memmove was
// a call for every element.
template <typename E>
inline void overlap_copy(uint8_t* d, const uint8_t* s, int64_t step, uint64_t n) {
    for (; n; --n, d += step, s += step) {
        E v;
        std::memcpy(&v, s, sizeof v);
        std::memcpy(d, &v, sizeof v);
    }
}
inline void overlap_copy(uint8_t* d, const uint8_t* s, int64_t step, uint64_t n, uint32_t size) {
    if (size == 1) overlap_copy<uint8_t>(d, s, step, n);
    else if (size == 2) overlap_copy<uint16_t>(d, s, step, n);
    else overlap_copy<uint32_t>(d, s, step, n);
}

// Element-wise forward copy. When the destination starts inside the source
// run (dst > src, overlapping) this replicates the pattern exactly as the CPU
// does; otherwise it is an ordinary memmove.
inline void rep_movs(const Mem& m, uint32_t& esi, uint32_t& edi, uint32_t& ecx, uint32_t size, uint32_t at) {
    const uint64_t n = ecx;
    if (!n) return;
    const uint64_t bytes = n * size;
    rep_guard(esi, bytes, at);
    rep_guard(edi, bytes, at);
    check(m, esi, bytes, at);
    check(m, edi, bytes, at);
    traced(edi, bytes);
    uint8_t* d = m.base + edi;
    const uint8_t* s = m.base + esi;
    if (edi <= esi || uint64_t(edi) >= uint64_t(esi) + bytes) {
        std::memmove(d, s, size_t(bytes));
    } else {
        overlap_copy(d, s, int64_t(size), n, size);
    }
    esi += uint32_t(bytes);
    edi += uint32_t(bytes);
    ecx = 0;
}

// rep movs with DF = 1 (std ... cld): elements are copied from the highest
// address down, starting at esi/edi. Equivalent to memmove unless the
// destination starts inside the source run below it (then the CPU's
// element-by-element order replicates a pattern, reproduced here).
inline void rep_movs_back(const Mem& m, uint32_t& esi, uint32_t& edi, uint32_t& ecx, uint32_t size, uint32_t at) {
    const uint64_t n = ecx;
    if (!n) return;
    const uint64_t bytes = n * size;
    const uint64_t span = bytes - size;  // from the lowest element to the first
    if (esi < span || edi < span) trap(at, "rep string operation wraps the 4 GB address space");
    const uint32_t s0 = uint32_t(esi - span), d0 = uint32_t(edi - span);  // lowest elements
    rep_guard(s0, bytes, at);
    rep_guard(d0, bytes, at);
    check(m, s0, bytes, at);
    check(m, d0, bytes, at);
    traced(d0, bytes);
    if (d0 >= s0 || uint64_t(d0) + bytes <= s0) {
        std::memmove(m.base + d0, m.base + s0, size_t(bytes));
    } else {
        overlap_copy(m.base + edi, m.base + esi, -int64_t(size), n, size);  // overlapping, destination below: highest element first
    }
    esi -= uint32_t(bytes);
    edi -= uint32_t(bytes);
    ecx = 0;
}

// ---------------------------------------------------------------- registers
// Clang's x86-64 backend (22.1 at least; its X86FixupBWInsts pass) can
// miscompile the byte or word load that fills a register's low part when
// that register is also the load's address: "mov al, [rdx + rax]" (eax's
// upper bits kept) is rewritten to "movzx eax, byte [rdx + rax]", which
// zeroes them. An empty asm on the value read keeps the merge explicit
// (movzx, and, or), where it can't be rewritten. Constants are left alone.
#if defined(__clang__) && defined(__x86_64__)
#define QILIN_MERGE_OPAQUE(v) do { if (!__builtin_constant_p(v)) __asm__("" : "+r"(v)); } while (0)
#else
#define QILIN_MERGE_OPAQUE(v) do { } while (0)
#endif
inline void set_lo8(uint32_t& r, uint32_t v) { v &= 0xFFu; QILIN_MERGE_OPAQUE(v); r = (r & 0xFFFFFF00u) | v; }
inline void set_hi8(uint32_t& r, uint32_t v) { r = (r & 0xFFFF00FFu) | ((v & 0xFFu) << 8); }
inline void set_lo16(uint32_t& r, uint32_t v) { v &= 0xFFFFu; QILIN_MERGE_OPAQUE(v); r = (r & 0xFFFF0000u) | v; }

// ---------------------------------------------------------------- flags
// x86 PF: set when the low byte of the result has an even number of 1 bits.
QILIN_HOT bool parity8(uint32_t v) { return (std::popcount(v & 0xFFu) & 1) == 0; }

// ---------------------------------------------------------------- divide
// div and idiv r/m32: edx:eax by dv, trapping as the CPU does (#DE) on a zero
// divisor and a quotient past 32 bits. Compilers extend eax into edx first
// (cdq, or xor edx, edx), and then a 32-bit division gives the same quotient
// and remainder, sooner on many hosts than a 64-bit one.
// Where the extension stands beside the division, the host compiler sees
// that the first test holds and leaves the 64-bit form out.
QILIN_HOT void div32(uint32_t& eax, uint32_t& edx, uint32_t dv, uint32_t at) {
    if (dv == 0) [[unlikely]] trap(at, "divide by zero (#DE)");
    if (edx == 0u) {
        const uint32_t n = eax;
        eax = n / dv;
        edx = n % dv;
        return;
    }
    if (edx >= dv) [[unlikely]] trap(at, "divide overflow (#DE)");
    const uint64_t n = (uint64_t(edx) << 32) | eax;
    eax = uint32_t(n / dv);
    edx = uint32_t(n % dv);
}
QILIN_HOT void idiv32(uint32_t& eax, uint32_t& edx, uint32_t dv, uint32_t at) {
    if (dv == 0) [[unlikely]] trap(at, "divide by zero (#DE)");
    if (edx == uint32_t(int32_t(eax) >> 31)) {
        if (eax == 0x80000000u && dv == 0xFFFFFFFFu) [[unlikely]] trap(at, "divide overflow (#DE)");
        const int32_t n = int32_t(eax), sd = int32_t(dv);
        eax = uint32_t(n / sd);
        edx = uint32_t(n % sd);
        return;
    }
    const int64_t n = int64_t((uint64_t(edx) << 32) | eax);
    const int64_t sd = int32_t(dv);
    if (n == INT64_MIN && sd == -1) [[unlikely]] trap(at, "divide overflow (#DE)");
    const int64_t q = n / sd;
    if (q > INT32_MAX || q < INT32_MIN) [[unlikely]]
        trap(at, "divide overflow (#DE)");
    eax = uint32_t(q);
    edx = uint32_t(n % sd);
}

// ---------------------------------------------------------------- floats
QILIN_HOT float f32(uint32_t u) { return std::bit_cast<float>(u); }
QILIN_HOT uint32_t u32(float f) { return std::bit_cast<uint32_t>(f); }

// The host's conversions to an integer, as the instructions do them: to
// nearest (cvt) and towards zero (cvtt).
#if defined(QILIN_MMX_SSE2) && defined(QILIN_SLIM)
using HostPs = float __attribute__((vector_size(16)));  // __m128 and __m128d
using HostPd = double __attribute__((vector_size(16)));
QILIN_HOT int32_t cvt_ss_i32(float f) { return __builtin_ia32_cvtss2si(HostPs{f, 0, 0, 0}); }
QILIN_HOT int32_t cvtt_ss_i32(float f) { return __builtin_ia32_cvttss2si(HostPs{f, 0, 0, 0}); }
QILIN_HOT int32_t cvt_sd_i32(double d) { return __builtin_ia32_cvtsd2si(HostPd{d, 0}); }
QILIN_HOT int32_t cvtt_sd_i32(double d) { return __builtin_ia32_cvttsd2si(HostPd{d, 0}); }
QILIN_HOT int64_t cvt_sd_i64(double d) { return __builtin_ia32_cvtsd2si64(HostPd{d, 0}); }
QILIN_HOT int64_t cvtt_sd_i64(double d) { return __builtin_ia32_cvttsd2si64(HostPd{d, 0}); }
#elif defined(QILIN_MMX_SSE2)
QILIN_HOT int32_t cvt_ss_i32(float f) { return _mm_cvtss_si32(_mm_set_ss(f)); }
QILIN_HOT int32_t cvtt_ss_i32(float f) { return _mm_cvttss_si32(_mm_set_ss(f)); }
QILIN_HOT int32_t cvt_sd_i32(double d) { return _mm_cvtsd_si32(_mm_set_sd(d)); }
QILIN_HOT int32_t cvtt_sd_i32(double d) { return _mm_cvttsd_si32(_mm_set_sd(d)); }
QILIN_HOT int64_t cvt_sd_i64(double d) { return _mm_cvtsd_si64(_mm_set_sd(d)); }
QILIN_HOT int64_t cvtt_sd_i64(double d) { return _mm_cvttsd_si64(_mm_set_sd(d)); }
#endif

// cvttss2si: truncate; NaN or out of range gives the "integer indefinite" 0x80000000.
// (On x86-64 the host's own instruction, which has the same rule; elsewhere
// the range is tested first. GCC 14 works a constant's conversion out itself,
// by C++'s rule and not the instruction's: it is given the instruction.)
#if defined(QILIN_MMX_SSE2)
#if defined(__GNUC__) && !defined(__clang__)
QILIN_HOT uint32_t cvtt_f32_i32(float f) {
    uint32_t r;
    __asm__("%vcvttss2si %1, %0" : "=r"(r) : "x"(f));
    return r;
}
#else
QILIN_HOT uint32_t cvtt_f32_i32(float f) { return uint32_t(cvtt_ss_i32(f)); }
#endif
QILIN_HOT uint32_t cvt_f32_i32(float f) { return uint32_t(cvt_ss_i32(f)); }  // the host's mode is nearest
#else
inline uint32_t cvtt_f32_i32(float f) {
    if (!(f > -2147483904.0f && f < 2147483648.0f)) return 0x80000000u;
    return uint32_t(int32_t(f));
}
// cvtss2si: round to nearest even (MXCSR default), same overflow rule.
inline uint32_t cvt_f32_i32(float f) {
    if (!(f >= -2147483648.0f && f < 2147483648.0f)) return 0x80000000u;
    return uint32_t(int32_t(hm::nearbyint(f)));
}
#endif
// The host's square root instruction: std::sqrt, where the C library sets
// errno, also tests its operand and calls the library for a negative one.
#if defined(QILIN_SLIM)
QILIN_HOT float host_sqrt(float f) { return __builtin_elementwise_sqrt(f); }
QILIN_HOT double host_sqrt(double d) { return __builtin_elementwise_sqrt(d); }
#elif defined(QILIN_MMX_SSE2)
QILIN_HOT float host_sqrt(float f) { return _mm_cvtss_f32(_mm_sqrt_ss(_mm_set_ss(f))); }
QILIN_HOT double host_sqrt(double d) { const __m128d v = _mm_set_sd(d); return _mm_cvtsd_f64(_mm_sqrt_sd(v, v)); }
#elif defined(QILIN_MMX_NEON)
QILIN_HOT float host_sqrt(float f) { return vget_lane_f32(vsqrt_f32(vdup_n_f32(f)), 0); }
QILIN_HOT double host_sqrt(double d) { return vget_lane_f64(vsqrt_f64(vdup_n_f64(d)), 0); }
#else
inline float host_sqrt(float f) { return hm::sqrt(f); }
inline double host_sqrt(double d) { return hm::sqrt(d); }
#endif
// Scalar SSE arithmetic with x86's NaN results, whatever the host CPU or the
// compiler's operand order: a NaN operand propagates, quietened (the first
// operand's if both are NaN); an invalid operation on non-NaN operands
// (inf - inf, 0 * inf, 0 / 0, sqrt of a negative) gives the default NaN
// 0xFFC00000. ARM hosts would otherwise give 0x7FC00000 and pick NaNs by
// their own rules. One compare on the result: NaN results are rare.
inline bool is_nan32(uint32_t a) { return (a & 0x7FFFFFFFu) > 0x7F800000u; }
inline uint32_t sse_nan(uint32_t a, uint32_t b) {
    return is_nan32(a) ? (a | 0x00400000u) : is_nan32(b) ? (b | 0x00400000u) : 0xFFC00000u;
}
// The result r of an operation on a and b (their bits). Both ways end in a
// float, so that a result the next operation reads stays in a floating-point
// register: ending in the bits, every operation of a chain moved its result to
// a general register and the next one moved it back, longer than most of the
// operations themselves take.
QILIN_HOT float sse_result(float r, float a, float b) {
    if (r != r) [[unlikely]] {
        QILIN_FLOAT_OPAQUE(a);
        QILIN_FLOAT_OPAQUE(b);
        r = f32(sse_nan(u32(a), u32(b)));
        QILIN_FLOAT_OPAQUE(r);
    }
    return r;
}
QILIN_HOT uint32_t addss(uint32_t a, uint32_t b) { return u32(sse_result(f32(a) + f32(b), f32(a), f32(b))); }
QILIN_HOT uint32_t subss(uint32_t a, uint32_t b) { return u32(sse_result(f32(a) - f32(b), f32(a), f32(b))); }
QILIN_HOT uint32_t mulss(uint32_t a, uint32_t b) { return u32(sse_result(f32(a) * f32(b), f32(a), f32(b))); }
// IEEE division: x / 0 is an infinity or a NaN by design (MSVC's C4723 would
// flag it wherever a constant zero divisor gets inlined).
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4723)
#endif
QILIN_HOT uint32_t divss(uint32_t a, uint32_t b) { return u32(sse_result(f32(a) / f32(b), f32(a), f32(b))); }
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
QILIN_HOT uint32_t sqrtss(uint32_t a) { return u32(sse_result(host_sqrt(f32(a)), f32(a), f32(a))); }

// ---------------------------------------------------------------- x87
// Registers hold doubles. That is exact for what the game does:
//  - It runs with precision control at 24 bits (_controlfp(_PC_24) at
//    startup), so every add, subtract, multiply, divide and square root rounds
//    its result to a 24-bit significand, while the exponent keeps the
//    register's range (unlike a C++ float). x87_round does that rounding.
//  - When both operands have at most 24 significant bits, computing in double
//    and rounding once to 24 bits gives the correctly rounded result (53 >=
//    2*24 + 2). When one is wider (a loaded double or integer, a constant, a
//    transcendental result), the double result is first made round-to-odd
//    using its exact error (fma / TwoSum), which makes the second rounding
//    exact too.
//  - With precision control at 53 bits (the C runtime's setting before the
//    game changes it), double arithmetic is the x87 arithmetic.
// Not exact: values wider than 53 bits (fild of a 64-bit integer above 2^53,
// the 64-bit constants such as fldpi, and transcendental results, which the
// x87 computes to 64 bits; these use the host's double maths), precision
// control at 64 bits, and exponents beyond double's range.
QILIN_HOT uint64_t dbits(double d) { return std::bit_cast<uint64_t>(d); }
QILIN_HOT double dfrom(uint64_t b) { return std::bit_cast<double>(b); }
inline bool is_nan64(uint64_t b) { return (b & 0x7FFFFFFFFFFFFFFFull) > 0x7FF0000000000000ull; }
inline bool is_snan64(uint64_t b) { return is_nan64(b) && !(b & (1ull << 51)); }
// std::numeric_limits<double>'s, without <limits>.
inline constexpr double kInfinity = std::bit_cast<double>(uint64_t(0x7FF0000000000000));
inline constexpr double kNaN = std::bit_cast<double>(uint64_t(0x7FF8000000000000));
constexpr uint64_t kX87Indefinite = 0xFFF8000000000000ull;  // the "real indefinite" QNaN
inline double quiet64(double a) { return dfrom(dbits(a) | (1ull << 51)); }

// x87 NaN results: a QNaN beats an SNaN; between two of the same kind the
// larger significand wins (the positive one on a tie); a single NaN operand
// propagates; an invalid operation on non-NaNs gives the indefinite.
inline double x87_nan(double a, double b) {
    const uint64_t A = dbits(a), B = dbits(b);
    const bool an = is_nan64(A), bn = is_nan64(B);
    if (an && bn) {
        const bool as = is_snan64(A), bs = is_snan64(B);
        if (as != bs) return quiet64(as ? b : a);
        const uint64_t ma = A & 0x000FFFFFFFFFFFFFull, mb = B & 0x000FFFFFFFFFFFFFull;
        if (ma != mb) return quiet64(ma > mb ? a : b);
        return quiet64((A >> 63) <= (B >> 63) ? a : b);
    }
    if (an) return quiet64(a);
    if (bn) return quiet64(b);
    return dfrom(kX87Indefinite);
}
inline double x87_nan1(double a) { return is_nan64(dbits(a)) ? quiet64(a) : dfrom(kX87Indefinite); }

// Memory operands. f32_raw/f64_raw keep an SNaN signalling (it matters for
// which NaN an arithmetic result propagates); fld quietens, as the x87 does.
QILIN_HOT double f32_nan(uint32_t u) { return dfrom(uint64_t(u >> 31) << 63 | 0x7FF0000000000000ull | uint64_t(u & 0x7FFFFFu) << 29); }
QILIN_HOT double f32_raw(uint32_t u) {
    if ((u & 0x7FFFFFFFu) > 0x7F800000u) return f32_nan(u);
    return double(f32(u));
}
QILIN_HOT double f64_raw(uint64_t u) { return dfrom(u); }
// A float operand of a compare (fcom m32): only whether it is a NaN, and its
// order, count, which the host's conversion keeps.
QILIN_HOT double f32_cmp(uint32_t u) { return double(f32(u)); }
// The float itself is passed on to the rare cases, not its bits: a copy keeps
// a NaN's bits, and the load can then go straight to a floating-point register.
QILIN_COLD inline double fld32_nan(float f) { return quiet64(f32_nan(u32(f))); }
// The host's conversion is exact for every float but a NaN, whose payload and
// signalling bit it may change: that one case is redone from the bits. Testing
// the converted value keeps the load in a floating-point register (AArch64
// otherwise loads into a general register, tests it and moves it across).
QILIN_HOT double fld32(uint32_t u) { const float f = f32(u); const double d = f; return d == d ? d : fld32_nan(f); }
QILIN_HOT double fld64(uint64_t u) { const double d = dfrom(u); return d == d ? d : quiet64(d); }
// fst m32: round to single precision and range (nearest); a NaN keeps the
// top of its payload.
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4756)  // overflow to infinity is intended (IEEE)
#endif
QILIN_COLD inline float fst32_nan(double d) {
    const uint64_t b = dbits(d);
    return f32(uint32_t(b >> 63) << 31 | 0x7FC00000u | uint32_t((b >> 29) & 0x3FFFFFu));
}
QILIN_HOT uint32_t fst32(double d) {  // (a float either way, as sse_result)
    const float f = float(d);  // for a NaN, redone from the bits
    return u32(d == d ? f : fst32_nan(d));
}
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

// The same by the control word's rounding mode. Nearest, which the game runs
// with, is the conversion itself; the other modes are out of line.
QILIN_COLD inline uint32_t fst32_directed(uint32_t cw, double d) {
    const uint32_t bits = fst32(d);
    const float rounded = f32(bits);
    const unsigned mode = (cw >> 10) & 3u;
    if ((mode == 1u || (mode == 3u && d > 0)) && double(rounded) > d)
        return u32(hm::nextafter(rounded, -float(kInfinity)));
    if ((mode == 2u || (mode == 3u && d < 0)) && double(rounded) < d)
        return u32(hm::nextafter(rounded, float(kInfinity)));
    return bits;
}
QILIN_HOT uint32_t fst32(uint32_t cw, double d) { return (cw & 0x0C00u) == 0u ? fst32(d) : fst32_directed(cw, d); }

// Round to a 24-bit significand, ties to even, keeping double's exponent range.
QILIN_HOT double round24(double x) {
    uint64_t b = dbits(x);
    if ((b & 0x7FF0000000000000ull) == 0x7FF0000000000000ull) return x;  // inf, NaN
    b += 0x0FFFFFFFull + ((b >> 29) & 1u);
    return dfrom(b & ~0x1FFFFFFFull);
}
// round24 of a value known to be finite.
QILIN_HOT double round24_finite(double x) {
    const uint64_t b = dbits(x);
    return dfrom((b + 0x0FFFFFFFull + ((b >> 29) & 1u)) & ~0x1FFFFFFFull);
}
QILIN_HOT bool narrow24(double x) { return (dbits(x) & 0x1FFFFFFFull) == 0; }
// round24(x) by the host's conversion to float and back, where that is the
// same rounding: x from 2^-126 (the smallest normal float) up to 2^127, so
// that the float is normal and can't overflow. There both round to a 24-bit
// significand, to nearest even, on the same steps (the host runs with
// round-to-nearest and without flush-to-zero, as fst32 also assumes). The
// value then stays in floating-point registers: on AArch64 moving it to a
// general register and back, as round24's bit arithmetic does, costs
// several cycles each way, and the test reads only the exponent, whose
// limits fit the instructions' immediates (no constants kept in registers).
QILIN_HOT bool float_rounds(double x) { return ((uint32_t(dbits(x) >> 52) & 0x7FFu) - 0x381u) <= 0x47Du - 0x381u; }
// Neither infinite nor NaN, by its bits: std::isfinite is a call into the C
// runtime under MSVC (_dclass), which cost every x87 operation one.
QILIN_HOT bool finite64(double x) { return (dbits(x) & 0x7FF0000000000000ull) != 0x7FF0000000000000ull; }
// r was rounded to nearest from r + e (e exact): make it round-to-odd.
inline double to_odd(double r, double e) {
    if (e == 0.0 || (dbits(r) & 1u)) return r;
    return hm::nextafter(r, e > 0.0 ? kInfinity : -kInfinity);
}
QILIN_HOT unsigned x87_pc(uint32_t cw) { return (cw >> 8) & 3u; }  // 0: 24 bits, 2: 53, 3: 64

// The precision-controlled operations, in two parts. The common cases are
// inline and small: precision control at 24 bits, both operands already
// 24-bit (anything loaded from a float, or the result of an earlier
// operation) and a finite result: then the double result rounded once is the
// x87's (see above); or precision control at 53 or 64 bits and no NaN: the
// double result. Everything else (other precisions, a wider
// operand needing the exact error, NaNs and infinities) is the whole
// computation, out of line: those are rare, and inlining them at each of the
// game's ten thousand x87 operations made compilers stop inlining anything
// (MSVC called even the common case, saving three registers each time).
QILIN_HOT bool x87_common(uint32_t cw, double a, double b, double r) {
    return x87_pc(cw) == 0u && narrow24(a) && narrow24(b) && finite64(r);
}
// At 53 or 64 bits (the C runtime's setting, and Direct3D's code), the double
// result as it is unless it is a NaN.
QILIN_HOT bool x87_plain(uint32_t cw, double r) { return x87_pc(cw) != 0u && r == r; }
// The whole of it: the result r = op(a, b) is given; err gives its exact error.
template <class Err>
inline double x87_arith(uint32_t cw, double a, double b, double r, Err err) {
    if (r != r) [[unlikely]] return x87_nan(a, b);
    if (x87_pc(cw) != 0u || !finite64(r)) return r;
    if (narrow24(a) && narrow24(b)) return round24(r);
    return round24(to_odd(r, err(a, b, r)));
}
QILIN_COLD inline double fadd_all(uint32_t cw, double a, double b, double r) {
    return x87_arith(cw, a, b, r, [](double x, double y, double s) { const double bb = s - x; return (x - (s - bb)) + (y - bb); });
}
QILIN_COLD inline double fsub_all(uint32_t cw, double a, double b, double r) {
    return x87_arith(cw, a, b, r, [](double x, double y, double s) { const double bb = s - x; return (x - (s - bb)) + (-y - bb); });
}
QILIN_COLD inline double fmul_all(uint32_t cw, double a, double b, double r) {
    return x87_arith(cw, a, b, r, [](double x, double y, double s) { return hm::fma(x, y, -s); });
}
QILIN_COLD inline double fdiv_all(uint32_t cw, double a, double b, double r) {
    return x87_arith(cw, a, b, r, [](double x, double y, double q) {
        if (!finite64(y)) return 0.0;  // x / infinity: q is the exact zero, and q*y no number
        const double rem = hm::fma(-q, y, x);  // x - q*y, exact
        // Exact; or the divisor is an infinity (0 times it is a NaN), whose
        // quotient is an exact zero: nudged off it, the zero lost its sign.
        if (!(rem < 0.0) && !(rem > 0.0)) return 0.0;
        return (rem < 0.0) != (y < 0.0) ? -1.0 : 1.0;  // sign of x/y - q
    });
}
// The four operations, by kind, for the templates below.
enum class X87Op { add, sub, mul, div };
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4723)  // IEEE division by zero is intended
#endif
template <X87Op O>
QILIN_HOT double x87_apply(double a, double b) {
    if constexpr (O == X87Op::add) return a + b;
    else if constexpr (O == X87Op::sub) return a - b;
    else if constexpr (O == X87Op::mul) return a * b;
    else return a / b;
}
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
template <X87Op O>
QILIN_HOT double x87_all(uint32_t cw, double a, double b, double r) {
    if constexpr (O == X87Op::add) return fadd_all(cw, a, b, r);
    else if constexpr (O == X87Op::sub) return fsub_all(cw, a, b, r);
    else if constexpr (O == X87Op::mul) return fmul_all(cw, a, b, r);
    else return fdiv_all(cw, a, b, r);
}
// a op b. N says what the lifter proved of the operands (kNarrowA, kNarrowB):
// with precision control at 24 bits, that operand is narrow24 or a NaN, so
// its test can go. A NaN operand makes the result a NaN, which fails the
// finite test the fast case keeps, so the result is the same either way:
// with N = 0 this is exactly x87_common / x87_plain / the whole computation.
inline constexpr unsigned kNarrowA = 1u, kNarrowB = 2u;
// Whether both operands are narrow24, testing only those not proven so.
template <unsigned N>
QILIN_HOT bool x87_narrow(double a, double b) {
    if constexpr ((N & (kNarrowA | kNarrowB)) == (kNarrowA | kNarrowB)) return true;
    else if constexpr ((N & kNarrowA) != 0) return narrow24(b);
    else if constexpr ((N & kNarrowB) != 0) return narrow24(a);
    else return ((dbits(a) | dbits(b)) & 0x1FFFFFFFull) == 0;
}
// The fast case's rounding at 24 bits, of a result r of narrow24 operands:
// a float's range above (float_rounds), a zero (round24 leaves it), and the
// rest out of line: round24 if r is finite, else the whole computation.
template <X87Op O>
QILIN_COLD double x87_rest(uint32_t cw, double a, double b, double r) {
    return finite64(r) ? round24_finite(r) : x87_all<O>(cw, a, b, r);
}
template <X87Op O, unsigned N>
QILIN_HOT double x87_binop(uint32_t cw, double a, double b) {
    const double r = x87_apply<O>(a, b);
    if (x87_pc(cw) == 0u) [[likely]] {
        if (x87_narrow<N>(a, b)) [[likely]] {
            if (float_rounds(r)) [[likely]] return double(float(r));
            if (r == 0) return r;
            return x87_rest<O>(cw, a, b, r);
        }
    } else if (r == r) {
        return r;
    }
    return x87_all<O>(cw, a, b, r);
}
template <unsigned N = 0>
QILIN_HOT double fadd(uint32_t cw, double a, double b) { return x87_binop<X87Op::add, N>(cw, a, b); }
template <unsigned N = 0>
QILIN_HOT double fsub(uint32_t cw, double a, double b) { return x87_binop<X87Op::sub, N>(cw, a, b); }
template <unsigned N = 0>
QILIN_HOT double fmul(uint32_t cw, double a, double b) { return x87_binop<X87Op::mul, N>(cw, a, b); }
template <unsigned N = 0>
QILIN_HOT double fdiv(uint32_t cw, double a, double b) { return x87_binop<X87Op::div, N>(cw, a, b); }
// With a 32-bit float from memory (u, its bits) as the operand: a op m32, or
// m32 op a reversed (fsubr, fdivr). The same as the above on f32_raw(u),
// with the host's conversion of u, which is exact for every float but a NaN
// and narrow24; a NaN makes the result a NaN, and the whole computation then
// starts again from f32_raw(u), as it always did.
template <X87Op O, bool R>
QILIN_COLD double x87_m32_all(uint32_t cw, double a, float f) {
    const double b = f32_raw(u32(f));
    return R ? x87_all<O>(cw, b, a, x87_apply<O>(b, a)) : x87_all<O>(cw, a, b, x87_apply<O>(a, b));
}
template <X87Op O, bool R>
QILIN_COLD double x87_m32_rest(uint32_t cw, double a, float f, double r) {
    return finite64(r) ? round24_finite(r) : x87_m32_all<O, R>(cw, a, f);  // finite: f wasn't a NaN
}
template <X87Op O, bool R, unsigned N>
QILIN_HOT double x87_m32(uint32_t cw, double a, uint32_t u) {
    const float f = f32(u);
    const double b = f;
    const double r = R ? x87_apply<O>(b, a) : x87_apply<O>(a, b);
    if (x87_pc(cw) == 0u) [[likely]] {
        if (x87_narrow<N | kNarrowB>(a, 0.0)) [[likely]] {
            if (float_rounds(r)) [[likely]] return double(float(r));
            if (r == 0) return r;
            return x87_m32_rest<O, R>(cw, a, f, r);
        }
    } else if (r == r) {
        return r;
    }
    return x87_m32_all<O, R>(cw, a, f);
}
template <unsigned N = 0>
QILIN_HOT double fadd_m32(uint32_t cw, double a, uint32_t u) { return x87_m32<X87Op::add, false, N>(cw, a, u); }
template <unsigned N = 0>
QILIN_HOT double fsub_m32(uint32_t cw, double a, uint32_t u) { return x87_m32<X87Op::sub, false, N>(cw, a, u); }
template <unsigned N = 0>
QILIN_HOT double fsubr_m32(uint32_t cw, double a, uint32_t u) { return x87_m32<X87Op::sub, true, N>(cw, a, u); }
template <unsigned N = 0>
QILIN_HOT double fmul_m32(uint32_t cw, double a, uint32_t u) { return x87_m32<X87Op::mul, false, N>(cw, a, u); }
template <unsigned N = 0>
QILIN_HOT double fdiv_m32(uint32_t cw, double a, uint32_t u) { return x87_m32<X87Op::div, false, N>(cw, a, u); }
template <unsigned N = 0>
QILIN_HOT double fdivr_m32(uint32_t cw, double a, uint32_t u) { return x87_m32<X87Op::div, true, N>(cw, a, u); }
QILIN_COLD inline double fsqrt_all(uint32_t cw, double a, double r) {
    if (r != r) [[unlikely]] return x87_nan1(a);
    if (x87_pc(cw) != 0u || !finite64(r)) return r;
    if (narrow24(a)) return round24(r);
    const double rem = hm::fma(-r, r, a);  // a - r*r, exact
    return round24(to_odd(r, rem));
}
template <unsigned N = 0>
QILIN_HOT double fsqrt(uint32_t cw, double a) {
    const double r = host_sqrt(a);
    if (x87_pc(cw) == 0u) [[likely]] {
        if (x87_narrow<N | kNarrowB>(a, 0.0)) [[likely]] {
            if (float_rounds(r)) [[likely]] return double(float(r));
            if (r == 0) return r;
            if (finite64(r)) return round24_finite(r);
        }
    } else if (r == r) {
        return r;
    }
    return fsqrt_all(cw, a, r);
}
// Transcendentals (precision control doesn't apply): x87_math.hpp, the same
// bits on every host. Special operands follow the x87 tables, which match
// C's for atan2 and IEEE's for y * log2(x).
inline double fsin(double a) {
    if (!finite64(a)) return x87_nan1(a);  // an infinity is invalid
    return a == 0 ? a : xm::sin(a);
}
inline double fcos(double a) {
    if (!finite64(a)) return x87_nan1(a);
    return a == 0 ? 1.0 : xm::cos(a);
}
// fsincos in range: fsin(a), and fcos(a) in c, sharing the reduction.
inline double fsincos(double a, double& c) {
    if (!finite64(a)) return c = x87_nan1(a), c;
    if (a == 0) return c = 1.0, a;
    return xm::sincos(a, c);
}
inline double ftan(double a) {
    if (!finite64(a)) return x87_nan1(a);
    return a == 0 ? a : xm::tan(a);
}
inline double fpatan(double y, double x) {  // atan2(y, x)
    if (y != y || x != x) return x87_nan(y, x);
    constexpr double pi = 0x1.921fb54442d18p+1, pi_2 = 0x1.921fb54442d18p+0, pi_4 = 0x1.921fb54442d18p-1,
                     pi3_4 = 0x1.2d97c7f3321d2p+1;
    if (y == 0) return x > 0 || (x == 0 && !hm::signbit(x)) ? y : hm::copysign(pi, y);
    if (hm::isinf(y)) return hm::copysign(hm::isinf(x) ? (x > 0 ? pi_4 : pi3_4) : pi_2, y);
    if (x == 0) return hm::copysign(pi_2, y);
    if (hm::isinf(x)) return hm::copysign(x > 0 ? 0.0 : pi, y);
    return xm::atan2(y, x);
}
inline double fyl2x(double y, double x) {  // y * log2(x)
    if (y != y || x != x) return x87_nan(y, x);
    if (finite64(y) && y != 0 && finite64(x) && x > 0 && x != 1.0) return xm::yl2x(y, x);
    // Special operands: IEEE y * log2(x), with log2 of 0, +inf and 1 being
    // -inf, +inf and 0, and of a negative number invalid. inf * 0 is invalid.
    const double inf = dfrom(0x7FF0000000000000ull);
    const double l = x < 0 ? dfrom(kX87Indefinite) : x == 0 ? -inf : x == inf ? inf : x == 1.0 ? 0.0 : x < 1.0 ? -1.0 : 1.0;
    const double r = y * l;
    return r == r ? r : x87_nan(y, x);
}
// fsin, fcos, fsincos and fptan leave a finite operand of magnitude 2^63 or
// more unchanged (C2 = 1). A NaN or an infinity is in range: an invalid
// operation, whose NaN results are written (and pushed) like any others.
QILIN_HOT bool x87_trig_in_range(double a) {
    const double m = hm::fabs(a);
    return !(m >= 0x1p63) || m == kInfinity;
}

// Round to an integer by the control word's rounding mode (fist, frndint).
inline double x87_round(uint32_t cw, double a) {
    switch ((cw >> 10) & 3u) {
        case 0: return hm::nearbyint(a);  // the host's mode is nearest
        case 1: return hm::floor(a);
        case 2: return hm::ceil(a);
        default: return hm::trunc(a);
    }
}
// fist/fistp: round by the control word's rounding mode; out of range (or
// NaN) gives the integer indefinite. Nearest and truncation (what a C++ cast
// to int sets) are one host instruction each on x86-64, with the same
// indefinite; elsewhere a truncation is the host's conversion once the range
// is tested. The two directed modes round first.
QILIN_COLD inline uint64_t fist64_directed(uint32_t cw, double a) {
    const double r = x87_round(cw, a);
    if (!(r >= -9223372036854775808.0 && r < 9223372036854775808.0)) return 0x8000000000000000ull;
    return uint64_t(int64_t(r));
}
QILIN_COLD inline uint32_t fist32_directed(uint32_t cw, double a) {
    const double r = x87_round(cw, a);
    if (!(r >= -2147483648.0 && r <= 2147483647.0)) return 0x80000000u;
    return uint32_t(int32_t(r));
}
#if defined(QILIN_MMX_SSE2)
#if defined(__GNUC__) && !defined(__clang__)  // (as cvtt_f32_i32)
QILIN_HOT uint32_t cvtt_f64_i32(double a) {
    uint32_t r;
    __asm__("%vcvttsd2si %1, %0" : "=r"(r) : "x"(a));
    return r;
}
QILIN_HOT uint64_t cvtt_f64_i64(double a) {
    uint64_t r;
    __asm__("%vcvttsd2si %1, %0" : "=r"(r) : "x"(a));
    return r;
}
#else
QILIN_HOT uint32_t cvtt_f64_i32(double a) { return uint32_t(cvtt_sd_i32(a)); }
QILIN_HOT uint64_t cvtt_f64_i64(double a) { return uint64_t(cvtt_sd_i64(a)); }
#endif
QILIN_HOT uint32_t cvt_f64_i32(double a) { return uint32_t(cvt_sd_i32(a)); }
QILIN_HOT uint64_t cvt_f64_i64(double a) { return uint64_t(cvt_sd_i64(a)); }
#else
QILIN_HOT uint32_t cvtt_f64_i32(double a) { return a > -2147483649.0 && a < 2147483648.0 ? uint32_t(int32_t(a)) : 0x80000000u; }
QILIN_HOT uint32_t cvt_f64_i32(double a) { return cvtt_f64_i32(hm::nearbyint(a)); }  // the host's mode is nearest
QILIN_HOT uint64_t cvtt_f64_i64(double a) {
    return a >= -9223372036854775808.0 && a < 9223372036854775808.0 ? uint64_t(int64_t(a)) : 0x8000000000000000ull;
}
QILIN_HOT uint64_t cvt_f64_i64(double a) { return cvtt_f64_i64(hm::nearbyint(a)); }
#endif
QILIN_HOT uint32_t fist32(uint32_t cw, double a) {
    const uint32_t mode = cw & 0x0C00u;
    return mode == 0x0C00u ? cvtt_f64_i32(a) : mode == 0u ? cvt_f64_i32(a) : fist32_directed(cw, a);
}
inline uint16_t fist16(uint32_t cw, double a) {
    const int32_t r = int32_t(fist32(cw, a));
    return r >= -32768 && r <= 32767 ? uint16_t(int16_t(r)) : uint16_t(0x8000u);
}
// fistp m64: the integer indefinite 0x8000000000000000 on overflow or NaN.
QILIN_HOT uint64_t fist64(uint32_t cw, double a) {
    const uint32_t mode = cw & 0x0C00u;
    return mode == 0x0C00u ? cvtt_f64_i64(a) : mode == 0u ? cvt_f64_i64(a) : fist64_directed(cw, a);
}
// frndint: NaNs quietened, infinities and zeros unchanged.
inline double frndint(uint32_t cw, double a) {
    if (a != a) return x87_nan1(a);
    return x87_round(cw, a);
}
// f2xm1: 2^ST0 - 1, correctly rounded (x87_math.hpp). The x87 defines it for
// |x| <= 1 only; this is 2^x - 1 everywhere, as the difftest's reference is.
inline double f2xm1(double a) {
    if (a != a) return x87_nan1(a);
    if (a == 0) return a;
    if (hm::isinf(a)) return a > 0 ? a : -1.0;
    return xm::exp2m1(a);
}
// fscale: ST0 * 2^trunc(ST1). Exact unless it leaves double's range.
inline double fscale(double a, double b) {
    if (a != a || b != b) return x87_nan(a, b);
    if (hm::isinf(b)) {
        if ((b > 0 && a == 0) || (b < 0 && hm::isinf(a))) return dfrom(kX87Indefinite);  // 0 * 2^inf, inf * 2^-inf
        return b > 0 ? (a == 0 ? a : hm::copysign(dfrom(0x7FF0000000000000ull), a)) : hm::copysign(0.0, a);
    }
    const double t = hm::trunc(b);
    const int n = t > 100000.0 ? 100000 : t < -100000.0 ? -100000 : int(t);
    return hm::ldexp(a, n);
}
// fxam: C3 C2 C0 classify ST0 (or an empty register), C1 is its sign.
inline uint32_t fxam_codes(uint32_t sw, bool empty, double a) {
    sw &= ~0x4700u;
    const uint64_t b = dbits(a);
    if (b >> 63) sw |= 0x0200u;  // C1
    if (empty) return sw | 0x4100u;                                        // C3 C0: empty
    if (a != a) return sw | 0x0100u;                                       // C0: NaN
    if (hm::isinf(a)) return sw | 0x0500u;                                // C2 C0: infinity
    if (a == 0) return sw | 0x4000u;                                       // C3: zero
    // C2: normal, a double's subnormals too: loaded into a register, whose
    // exponent has 15 bits, each is an ordinary number (never C3 C2, denormal).
    return sw | 0x0400u;
}
// fld m80: the nearest double (64-bit significands are rounded, like the x87's own constants).
inline double fld80(uint64_t mant, uint16_t se) {
    const bool neg = se >> 15;
    const int e = se & 0x7FFF;
    if (e == 0x7FFF) {
        if ((mant << 1) == 0) return neg ? -dfrom(0x7FF0000000000000ull) : dfrom(0x7FF0000000000000ull);
        return dfrom(uint64_t(neg) << 63 | 0x7FF8000000000000ull | ((mant >> 11) & 0x0007FFFFFFFFFFFFull));  // quietened
    }
    const uint64_t sign = uint64_t(neg) << 63;
    constexpr int bias_delta = 16383 - 1023;
    if (mant == 0) return dfrom(sign);
    if (e != 0 && mant < (1ull << 63)) {
        const double hi = double(mant >> 11) * 2048.0, lo = double(mant & 0x7FF);
        const double value = hm::ldexp(hi + lo, e - 16383 - 63);
        return neg ? -value : value;
    }
    if (e > bias_delta + 2046) return dfrom(sign | 0x7FF0000000000000ull);
    // Round the complete significand once. Double subnormals need more
    // discarded bits than normals because their spacing is fixed.
    const int exponent = e - bias_delta;
    const int shift = 11 + (exponent < 1 ? 1 - exponent : 0);
    if (shift > 64) return dfrom(sign);
    if (shift == 64) return dfrom(sign | uint64_t(mant > (1ull << 63)));
    const uint64_t half = 1ull << (shift - 1);
    const uint64_t remainder = mant & ((half << 1) - 1);
    uint64_t significand = mant >> shift;
    if (remainder > half || (remainder == half && (significand & 1u))) ++significand;
    // The explicit integer bit supplies one exponent step on normal outputs.
    const uint64_t base = exponent > 0 ? uint64_t(exponent - 1) << 52 : 0;
    return dfrom(sign | (base + significand));
}
// A register value as an 80-bit extended real (exact: every double is one).
inline void st80(const Mem& m, uint32_t a, double v, uint32_t at) {
    const uint64_t b = dbits(v);
    const uint16_t sign = uint16_t((b >> 63) << 15);
    const uint32_t e = uint32_t(b >> 52) & 0x7FF;
    const uint64_t frac = b & 0x000FFFFFFFFFFFFFull;
    uint64_t mant;
    uint32_t ex;
    if (e == 0x7FF) { ex = 0x7FFF; mant = 0x8000000000000000ull | (frac << 11); }
    else if (e != 0) { ex = e - 1023 + 16383; mant = 0x8000000000000000ull | (frac << 11); }
    else if (frac == 0) { ex = 0; mant = 0; }
    else {  // a double subnormal is a normal extended real
        const int sh = std::countl_zero(frac);
        mant = frac << sh;
        ex = uint32_t(15372 - sh);
    }
    st64(m, a, mant, at);
    st16(m, a + 8, uint16_t(sign | ex), at);
}
// The 8-bit tag word rotated by n (0-7): bit j to bit j + n, or j - n.
// Context::ftag is relative to TOP; code moving TOP at run time keeps the
// physical word (bit p: register p), ftag_phys and ftag_rel convert.
QILIN_HOT uint32_t tag_rotl(uint32_t t, uint32_t n) { return ((t << n) | (t >> (8u - n))) & 0xFFu; }
QILIN_HOT uint32_t tag_rotr(uint32_t t, uint32_t n) { return ((t >> n) | (t << (8u - n))) & 0xFFu; }
QILIN_HOT uint32_t ftag_phys(uint32_t rel, uint32_t top) { return tag_rotl(rel, top & 7u); }
QILIN_HOT uint32_t ftag_rel(uint32_t phys, uint32_t top) { return tag_rotr(phys, top & 7u); }
// Protected-mode environments have 14 or 28 bytes. The instruction and
// operand pointers are zero because the context does not track them.
inline uint32_t x87_tag2(bool full, double v) {
    if (!full) return 3;
    if (v == 0) return 1;
    return finite64(v) ? 0 : 2;
}
inline void fninit(uint32_t& top, uint32_t& tag, uint32_t& cw, uint32_t& sw) {
    cw = 0x037F;
    sw = 0;
    tag = 0;
    top = 0;
}
template <bool Short = false>
inline void store_x87_env(const Mem& m, uint32_t a, const double* st, uint32_t top, uint32_t tag, uint32_t cw, uint32_t sw, uint32_t at) {
    uint32_t tw = 0;
    for (uint32_t p = 0; p < 8; ++p) tw |= x87_tag2((tag >> p) & 1u, st[p]) << (2 * p);
    const uint16_t status = uint16_t((sw & ~0x3800u) | (top << 11));
    if constexpr (Short) {
        st16(m, a, uint16_t(cw), at);
        st16(m, a + 2, status, at);
        st16(m, a + 4, uint16_t(tw), at);
        for (uint32_t k = 6; k < 14; k += 2) st16(m, a + k, 0u, at);
    } else {
        st32(m, a, cw & 0xFFFFu, at);
        st32(m, a + 4, status, at);
        st32(m, a + 8, tw, at);
        for (uint32_t k = 12; k < 28; k += 4) st32(m, a + k, 0u, at);
    }
}
template <bool Short = false>
inline void fldenv(const Mem& m, uint32_t a, uint32_t& top, uint32_t& tag, uint32_t& cw, uint32_t& sw, uint32_t at) {
    cw = ld16(m, a, at);
    const uint32_t w = ld16(m, a + (Short ? 2 : 4), at);
    top = (w >> 11) & 7u;
    sw = w & ~0x3800u;
    const uint32_t tw = ld16(m, a + (Short ? 4 : 8), at);
    tag = 0;
    for (uint32_t p = 0; p < 8; ++p)
        if (((tw >> (2 * p)) & 3u) != 3u) tag |= 1u << p;
}
template <bool Short = false>
inline void fnstenv(const Mem& m, uint32_t a, const double* st, uint32_t top, uint32_t tag, uint32_t& cw, uint32_t sw, uint32_t at) {
    store_x87_env<Short>(m, a, st, top, tag, cw, sw, at);
    cw |= 0x003Fu;
}
template <bool Short = false>
inline void fnsave(const Mem& m, uint32_t a, double* st, uint32_t& top, uint32_t& tag, uint32_t& cw, uint32_t& sw, uint32_t at) {
    store_x87_env<Short>(m, a, st, top, tag, cw, sw, at);
    constexpr uint32_t env_size = Short ? 14 : 28;
    for (uint32_t i = 0; i < 8; ++i) st80(m, a + env_size + 10 * i, st[(top + i) & 7u], at);
    fninit(top, tag, cw, sw);
}
template <bool Short = false>
inline void frstor(const Mem& m, uint32_t a, double* st, uint32_t& top, uint32_t& tag, uint32_t& cw, uint32_t& sw, uint32_t at) {
    fldenv<Short>(m, a, top, tag, cw, sw, at);
    constexpr uint32_t env_size = Short ? 14 : 28;
    for (uint32_t i = 0; i < 8; ++i) st[(top + i) & 7u] = fld80(ld64(m, a + env_size + 10 * i, at), ld16(m, a + env_size + 8 + 10 * i, at));
}
// fcom/fucom/ftst condition codes in the status word: C3 C2 C0 = 111
// unordered, 000 greater, 001 less, 100 equal; C1 cleared.
QILIN_HOT uint32_t fcom_codes(uint32_t sw, double a, double b) {
    sw &= ~0x4700u;
    if (a != a || b != b) return sw | 0x4500u;
    if (a < b) return sw | 0x0100u;
    if (a == b) return sw | 0x4000u;
    return sw;
}

// fprem: a - q * b with q = a / b truncated, exactly (fmod), and the status
// word's C0 C3 C1 = q's bits 2 1 0. The x87 reduces at most 63 exponent bits
// a step and sets C2 while more remain; code loops on C2, so reducing fully
// with C2 clear leaves the same value and the same quotient bits.
inline double fprem(double a, double b, uint32_t& sw) {
    sw &= ~0x4700u;
    const double r = hm::fmod(a, b);
    // A NaN, an infinite dividend or a zero divisor: the x87's NaN, whatever
    // sign and payload the host's fmod gives its own.
    if (r != r) return x87_nan(a, b);
    // |a| mod 8|b| less |a| mod |b| is 0 to 7 times |b| (8|b| may overflow to infinity: then |a| < 8|b| itself).
    const double r8 = hm::fabs(hm::fmod(a, 8.0 * b));
    const uint32_t q = uint32_t(hm::llround((r8 - hm::fabs(r)) / hm::fabs(b))) & 7u;
    return sw |= ((q & 4u) ? 0x0100u : 0u) | ((q & 2u) ? 0x4000u : 0u) | ((q & 1u) ? 0x0200u : 0u), r;
}

// SSE comparison masks use ordered relations for predicates 0-2 and
// include unordered inputs in their negations, predicates 4-6.
template <unsigned Predicate>
inline uint32_t cmpss(uint32_t a, uint32_t b) {
    static_assert(Predicate < 8);
    if constexpr (Predicate == 3 || Predicate == 7) {
        const bool unordered = is_nan32(a) || is_nan32(b);
        return (Predicate == 3 ? unordered : !unordered) ? UINT32_MAX : 0u;
    } else {
        const float x = f32(a), y = f32(b);
        bool match;
        if constexpr ((Predicate & 3u) == 0) match = x == y;
        else if constexpr ((Predicate & 3u) == 1) match = x < y;
        else match = x <= y;
        if constexpr (Predicate >= 4) match = !match;
        return match ? UINT32_MAX : 0u;
    }
}
template <unsigned Predicate>
inline Xmm cmpps(Xmm a, Xmm b) {
    for (int i = 0; i < 4; ++i) a.u[i] = cmpss<Predicate>(a.u[i], b.u[i]);
    return a;
}
inline uint32_t movmskps(Xmm x) {
    return (x.u[0] >> 31) | ((x.u[1] >> 31) << 1) | ((x.u[2] >> 31) << 2) | ((x.u[3] >> 31) << 3);
}

// minss/maxss: return the second operand if either is NaN or both are zero,
// its bits as they are. (Chosen as a float, GCC and Apple's Clang quieten a
// signalling NaN on the way; and GCC takes _mm_min_ss's operands for
// exchangeable, which NaNs and the zeros aren't.)
#if defined(QILIN_MMX_SSE2) && defined(QILIN_SLIM)
QILIN_HOT uint32_t minss(uint32_t a, uint32_t b) { return u32(__builtin_ia32_minss(HostPs{f32(a), 0, 0, 0}, HostPs{f32(b), 0, 0, 0})[0]); }
QILIN_HOT uint32_t maxss(uint32_t a, uint32_t b) { return u32(__builtin_ia32_maxss(HostPs{f32(a), 0, 0, 0}, HostPs{f32(b), 0, 0, 0})[0]); }
#elif defined(QILIN_MMX_SSE2) && (defined(__clang__) || !defined(__GNUC__))
QILIN_HOT uint32_t minss(uint32_t a, uint32_t b) { return u32(_mm_cvtss_f32(_mm_min_ss(_mm_set_ss(f32(a)), _mm_set_ss(f32(b))))); }
QILIN_HOT uint32_t maxss(uint32_t a, uint32_t b) { return u32(_mm_cvtss_f32(_mm_max_ss(_mm_set_ss(f32(a)), _mm_set_ss(f32(b))))); }
#else
QILIN_HOT uint32_t minss(uint32_t a, uint32_t b) { return f32(a) < f32(b) ? a : b; }
QILIN_HOT uint32_t maxss(uint32_t a, uint32_t b) { return f32(a) > f32(b) ? a : b; }
#endif

#if !defined(QILIN_LIFTED_SCALAR)
// ---- packed SSE (addps, subps, mulps, divps, minps, maxps): each lane as
// the scalar operation above. On x86-64 and ARM64 the host's own instruction
// does the four lanes at once, its result taken unless a lane of it is a
// NaN (for min and max: unless an operand's is), where the scalar
// operations pick the NaN as the x86 does whatever order the compiler gave
// the operands. Other results are IEEE's exact ones, the same either way.
// (Lane by lane, each a branch on its NaN test, the game's matrix code ran
// four times the instructions.)
// Lanes: the four as the host's own vector type, in which the operations, the
// rare case and shufps hand them on. (By reference to Xmm, the rare case's
// call kept every register it could be given in memory: a store of four lanes
// one by one and a load of all four, which waits for the stores, at each
// operation of a matrix product.)
#if defined(QILIN_MMX_SSE2)
using Lanes = __m128;
QILIN_HOT Lanes xmm_ps(const Xmm& x) { return _mm_castsi128_ps(_mm_loadu_si128(reinterpret_cast<const __m128i*>(x.u))); }
QILIN_HOT Xmm ps_xmm(Lanes v) {
    Xmm x;
    _mm_storeu_si128(reinterpret_cast<__m128i*>(x.u), _mm_castps_si128(v));
    return x;
}
#elif defined(QILIN_MMX_NEON)
using Lanes = float32x4_t;
QILIN_HOT Lanes xmm_ps(const Xmm& x) { return vreinterpretq_f32_u32(vld1q_u32(x.u)); }
QILIN_HOT Xmm ps_xmm(Lanes v) {
    Xmm x;
    vst1q_u32(x.u, vreinterpretq_u32_f32(v));
    return x;
}
#else
using Lanes = Xmm;
QILIN_HOT Xmm xmm_ps(const Xmm& x) { return x; }
QILIN_HOT Xmm ps_xmm(const Xmm& x) { return x; }
#endif
// The four lanes by the scalar operation: the definition, and the rare case
// of a NaN, out of line so that each use is the vector instruction and a test.
#define QILIN_LANES(name, scalar)                                                                                     \
    QILIN_COLD inline Lanes name##_lanes(Lanes va, Lanes vb) {                                                        \
        const Xmm a = ps_xmm(va), b = ps_xmm(vb);                                                                     \
        return xmm_ps(                                                                                                \
            Xmm{{scalar(a.u[0], b.u[0]), scalar(a.u[1], b.u[1]), scalar(a.u[2], b.u[2]), scalar(a.u[3], b.u[3])}});   \
    }
QILIN_LANES(addps, addss)
QILIN_LANES(subps, subss)
QILIN_LANES(mulps, mulss)
QILIN_LANES(divps, divss)
QILIN_LANES(minps, minss)
QILIN_LANES(maxps, maxss)
#undef QILIN_LANES
#if defined(QILIN_MMX_SSE2)
#define QILIN_PACKED(name, host, neon, check_operands)                                                                \
    QILIN_HOT Xmm name(const Xmm& a, const Xmm& b) {                                                                  \
        const Lanes va = xmm_ps(a), vb = xmm_ps(b);                                                                   \
        Lanes r = host(va, vb);                                                                                       \
        if (_mm_movemask_ps((check_operands) ? _mm_cmpunord_ps(va, vb) : _mm_cmpunord_ps(r, r))) [[unlikely]]         \
            r = name##_lanes(va, vb);                                                                                 \
        return ps_xmm(r);                                                                                             \
    }
#elif defined(QILIN_MMX_NEON)
// NEON's minimum and maximum order the zeros, which minss and maxss don't:
// those two compare and select, as the scalar forms do (a NaN compares false).
QILIN_HOT float32x4_t neon_min(float32x4_t a, float32x4_t b) { return vbslq_f32(vcltq_f32(a, b), a, b); }
QILIN_HOT float32x4_t neon_max(float32x4_t a, float32x4_t b) { return vbslq_f32(vcgtq_f32(a, b), a, b); }
#define QILIN_PACKED(name, host, neon, check_operands)                                                                \
    QILIN_HOT Xmm name(const Xmm& a, const Xmm& b) {                                                                  \
        const Lanes va = xmm_ps(a), vb = xmm_ps(b);                                                                   \
        Lanes r = neon(va, vb);                                                                                       \
        if (!(check_operands) && vminvq_u32(vceqq_f32(r, r)) == 0u) [[unlikely]] r = name##_lanes(va, vb);            \
        return ps_xmm(r);                                                                                             \
    }
#else
#define QILIN_PACKED(name, host, neon, check_operands) \
    inline Xmm name(const Xmm& a, const Xmm& b) { return name##_lanes(a, b); }
#endif
QILIN_PACKED(addps, _mm_add_ps, vaddq_f32, false)
QILIN_PACKED(subps, _mm_sub_ps, vsubq_f32, false)
QILIN_PACKED(mulps, _mm_mul_ps, vmulq_f32, false)
QILIN_PACKED(divps, _mm_div_ps, vdivq_f32, false)
QILIN_PACKED(minps, _mm_min_ps, neon_min, true)
QILIN_PACKED(maxps, _mm_max_ps, neon_max, true)
#undef QILIN_PACKED

// shufps: lanes 0 and 1 from a, 2 and 3 from b, two bits of I choosing each.
template <unsigned I>
QILIN_HOT Xmm shufps(const Xmm& a, const Xmm& b) {
    static_assert(I < 256);
#if defined(QILIN_MMX_SSE2)
    return ps_xmm(_mm_shuffle_ps(xmm_ps(a), xmm_ps(b), I));
#else
    return Xmm{{a.u[I & 3u], a.u[(I >> 2) & 3u], b.u[(I >> 4) & 3u], b.u[I >> 6]}};
#endif
}
#endif  // !QILIN_LIFTED_SCALAR

}  // namespace qilin::rt

// The generated function table (table.cpp), sorted by address.
namespace qilin::gen {
struct Entry {
    uint32_t addr;
    void (*fn)(qilin::rt::Context&);
};
extern const Entry kFunctions[];  // terminated by {0, nullptr}
extern const size_t kFunctionCount;
// The lifted function at addr, or nullptr: the hash table beside kFunctions
// (table.cpp).
const Entry* lookup(uint32_t addr);
// An indirect call or jump's own cache (a static at each site in the lifted
// code): the table entry of the last target it went to. Most sites call one
// target, or one at a time, so the call is a load, a compare and the call;
// otherwise dispatch_miss (table.cpp) looks the target up and remembers it.
// An entry is in a constant table and the pointer is one word, so a site
// run by two threads at once reads one entry or the other.
using DispatchCache = qilin::rt::Relaxed<const Entry*>;
void dispatch_miss(qilin::rt::Context& c, uint32_t target, DispatchCache& cache);
QILIN_HOT void dispatch(qilin::rt::Context& c, uint32_t target, DispatchCache& cache) {
    const Entry* e = cache.load();
    if (e && e->addr == target) [[likely]] e->fn(c);
    else dispatch_miss(c, target, cache);
}

// What `qilin lift` found in the build it lifted (build.cpp): the XDK
// library symbols XbSymbolDatabase names there, the addresses the runtime
// hooks or calls by name (found by symbol or byte pattern, checked against
// the pinned build's), and .text's regions, for naming code in reports.
struct XdkSymbolEntry {
    uint32_t address;
    const char* library;
    const char* name;
};
extern const XdkSymbolEntry kXdkSymbols[];
extern const size_t kXdkSymbolCount;
struct BuildAddress {
    const char* name;
    uint32_t address;
};
extern const BuildAddress kBuildAddresses[];
extern const size_t kBuildAddressCount;
struct BuildRegion {
    const char* name;
    uint32_t lo, hi;
};
extern const BuildRegion kBuildRegions[];
extern const size_t kBuildRegionCount;
extern const char kBuildName[];  // the build description's name ("USA"), empty for --any-build
extern const char kBuildSha256[];  // the SHA-256 of the default.xbe lifted (lower-case hex): qilin_run runs that one
}  // namespace qilin::gen
