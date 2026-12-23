// Four floats at once, for loops done in place of the game's own (cloth.cpp):
// each lane is what the x86's scalar SSE instruction gives, bit for bit but
// for which NaN comes out of two. Plain loops where the host's vectors aren't
// known here.
#pragma once

#include <bit>
#include <cstdint>

#if defined(__x86_64__) || defined(_M_X64)
#define QILIN_FOUR_SSE2 1
#include <emmintrin.h>
#elif defined(__aarch64__) || defined(_M_ARM64)
#define QILIN_FOUR_NEON 1
#include <arm_neon.h>
#endif

namespace qilin::host {

#if defined(QILIN_FOUR_SSE2)
struct Four {
    __m128 v;
};
struct FourMask {
    __m128 v;
};
inline Four four(float x) { return {_mm_set1_ps(x)}; }
inline Four load_four(const float* p) { return {_mm_loadu_ps(p)}; }
inline void store_four(float* p, Four a) { _mm_storeu_ps(p, a.v); }
inline Four operator+(Four a, Four b) { return {_mm_add_ps(a.v, b.v)}; }
inline Four operator-(Four a, Four b) { return {_mm_sub_ps(a.v, b.v)}; }
inline Four operator*(Four a, Four b) { return {_mm_mul_ps(a.v, b.v)}; }
inline Four operator/(Four a, Four b) { return {_mm_div_ps(a.v, b.v)}; }
inline FourMask operator>(Four a, Four b) { return {_mm_cmpgt_ps(a.v, b.v)}; }
inline FourMask operator|(FourMask a, FourMask b) { return {_mm_or_ps(a.v, b.v)}; }
inline Four choose(FourMask m, Four a, Four b) { return {_mm_or_ps(_mm_and_ps(m.v, a.v), _mm_andnot_ps(m.v, b.v))}; }
inline uint32_t bits(FourMask m) { return uint32_t(_mm_movemask_ps(m.v)); }  // bit n: lane n
inline void transpose(Four& a, Four& b, Four& c, Four& d) { _MM_TRANSPOSE4_PS(a.v, b.v, c.v, d.v); }
#elif defined(QILIN_FOUR_NEON)
struct Four {
    float32x4_t v;
};
struct FourMask {
    uint32x4_t v;
};
inline Four four(float x) { return {vdupq_n_f32(x)}; }
inline Four load_four(const float* p) { return {vld1q_f32(p)}; }
inline void store_four(float* p, Four a) { vst1q_f32(p, a.v); }
inline Four operator+(Four a, Four b) { return {vaddq_f32(a.v, b.v)}; }
inline Four operator-(Four a, Four b) { return {vsubq_f32(a.v, b.v)}; }
inline Four operator*(Four a, Four b) { return {vmulq_f32(a.v, b.v)}; }
inline Four operator/(Four a, Four b) { return {vdivq_f32(a.v, b.v)}; }
inline FourMask operator>(Four a, Four b) { return {vcgtq_f32(a.v, b.v)}; }
inline FourMask operator|(FourMask a, FourMask b) { return {vorrq_u32(a.v, b.v)}; }
inline Four choose(FourMask m, Four a, Four b) { return {vbslq_f32(m.v, a.v, b.v)}; }
inline uint32_t bits(FourMask m) {
    const uint32x4_t each = {1, 2, 4, 8};
    return vaddvq_u32(vandq_u32(m.v, each));
}
inline void transpose(Four& a, Four& b, Four& c, Four& d) {
    const float32x4_t ac0 = vzip1q_f32(a.v, c.v), ac1 = vzip2q_f32(a.v, c.v), bd0 = vzip1q_f32(b.v, d.v), bd1 = vzip2q_f32(b.v, d.v);
    a.v = vzip1q_f32(ac0, bd0), b.v = vzip2q_f32(ac0, bd0), c.v = vzip1q_f32(ac1, bd1), d.v = vzip2q_f32(ac1, bd1);
}
#else
struct Four {
    float v[4];
};
struct FourMask {
    bool v[4];
};
template <typename R, typename F>
inline R each_of_four(F f) {
    R r;
    for (int n = 0; n < 4; ++n) r.v[n] = f(n);
    return r;
}
inline Four four(float x) { return {{x, x, x, x}}; }
inline Four load_four(const float* p) { return {{p[0], p[1], p[2], p[3]}}; }
inline void store_four(float* p, Four a) {
    for (int n = 0; n < 4; ++n) p[n] = a.v[n];
}
inline Four operator+(Four a, Four b) { return each_of_four<Four>([&](int n) { return a.v[n] + b.v[n]; }); }
inline Four operator-(Four a, Four b) { return each_of_four<Four>([&](int n) { return a.v[n] - b.v[n]; }); }
inline Four operator*(Four a, Four b) { return each_of_four<Four>([&](int n) { return a.v[n] * b.v[n]; }); }
inline Four operator/(Four a, Four b) { return each_of_four<Four>([&](int n) { return a.v[n] / b.v[n]; }); }
inline FourMask operator>(Four a, Four b) { return each_of_four<FourMask>([&](int n) { return a.v[n] > b.v[n]; }); }
inline FourMask operator|(FourMask a, FourMask b) { return each_of_four<FourMask>([&](int n) { return a.v[n] || b.v[n]; }); }
inline Four choose(FourMask m, Four a, Four b) { return each_of_four<Four>([&](int n) { return m.v[n] ? a.v[n] : b.v[n]; }); }
inline uint32_t bits(FourMask m) { return uint32_t(m.v[0]) | uint32_t(m.v[1]) << 1 | uint32_t(m.v[2]) << 2 | uint32_t(m.v[3]) << 3; }
inline void transpose(Four& a, Four& b, Four& c, Four& d) {
    const Four w = a, x = b, y = c, z = d;
    a = {{w.v[0], x.v[0], y.v[0], z.v[0]}}, b = {{w.v[1], x.v[1], y.v[1], z.v[1]}};
    c = {{w.v[2], x.v[2], y.v[2], z.v[2]}}, d = {{w.v[3], x.v[3], y.v[3], z.v[3]}};
}
#endif

}  // namespace qilin::host
