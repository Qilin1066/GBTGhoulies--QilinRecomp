// The audio engine's transcendental functions, the same bits everywhere
// (audio_math.hpp). The constants are mpmath's, at 300 bits.
#include "audio_math.hpp"

#include <bit>
#include <cmath>
#include <cstdint>
#include <limits>

#include "x87_math.hpp"  // its pragmas hold contraction off for this whole file

namespace qilin::audio::math {

namespace {

// 2^(j/64) as hi + lo, j = 0 … 63.
struct Pair {
    double hi, lo;
};
constexpr Pair kExp2Table[64] = {
    {0x1.0000000000000p+0, 0x0.0p+0}, {0x1.02c9a3e778061p+0, -0x1.19083535b085dp-56},
    {0x1.059b0d3158574p+0, 0x1.d73e2a475b465p-55}, {0x1.0874518759bc8p+0, 0x1.186be4bb284ffp-57},
    {0x1.0b5586cf9890fp+0, 0x1.8a62e4adc610bp-54}, {0x1.0e3ec32d3d1a2p+0, 0x1.03a1727c57b53p-59},
    {0x1.11301d0125b51p+0, -0x1.6c51039449b3ap-54}, {0x1.1429aaea92de0p+0, -0x1.32fbf9af1369ep-54},
    {0x1.172b83c7d517bp+0, -0x1.19041b9d78a76p-55}, {0x1.1a35beb6fcb75p+0, 0x1.e5b4c7b4968e4p-55},
    {0x1.1d4873168b9aap+0, 0x1.e016e00a2643cp-54}, {0x1.2063b88628cd6p+0, 0x1.dc775814a8495p-55},
    {0x1.2387a6e756238p+0, 0x1.9b07eb6c70573p-54}, {0x1.26b4565e27cddp+0, 0x1.2bd339940e9d9p-55},
    {0x1.29e9df51fdee1p+0, 0x1.612e8afad1255p-55}, {0x1.2d285a6e4030bp+0, 0x1.0024754db41d5p-54},
    {0x1.306fe0a31b715p+0, 0x1.6f46ad23182e4p-55}, {0x1.33c08b26416ffp+0, 0x1.32721843659a6p-54},
    {0x1.371a7373aa9cbp+0, -0x1.63aeabf42eae2p-54}, {0x1.3a7db34e59ff7p+0, -0x1.5e436d661f5e3p-56},
    {0x1.3dea64c123422p+0, 0x1.ada0911f09ebcp-55}, {0x1.4160a21f72e2ap+0, -0x1.ef3691c309278p-58},
    {0x1.44e086061892dp+0, 0x1.89b7a04ef80d0p-59}, {0x1.486a2b5c13cd0p+0, 0x1.3c1a3b69062f0p-56},
    {0x1.4bfdad5362a27p+0, 0x1.d4397afec42e2p-56}, {0x1.4f9b2769d2ca7p+0, -0x1.4b309d25957e3p-54},
    {0x1.5342b569d4f82p+0, -0x1.07abe1db13cadp-55}, {0x1.56f4736b527dap+0, 0x1.9bb2c011d93adp-54},
    {0x1.5ab07dd485429p+0, 0x1.6324c054647adp-54}, {0x1.5e76f15ad2148p+0, 0x1.ba6f93080e65ep-54},
    {0x1.6247eb03a5585p+0, -0x1.383c17e40b497p-54}, {0x1.6623882552225p+0, -0x1.bb60987591c34p-54},
    {0x1.6a09e667f3bcdp+0, -0x1.bdd3413b26456p-54}, {0x1.6dfb23c651a2fp+0, -0x1.bbe3a683c88abp-57},
    {0x1.71f75e8ec5f74p+0, -0x1.16e4786887a99p-55}, {0x1.75feb564267c9p+0, -0x1.0245957316dd3p-54},
    {0x1.7a11473eb0187p+0, -0x1.41577ee04992fp-55}, {0x1.7e2f336cf4e62p+0, 0x1.05d02ba15797ep-56},
    {0x1.82589994cce13p+0, -0x1.d4c1dd41532d8p-54}, {0x1.868d99b4492edp+0, -0x1.fc6f89bd4f6bap-54},
    {0x1.8ace5422aa0dbp+0, 0x1.6e9f156864b27p-54}, {0x1.8f1ae99157736p+0, 0x1.5cc13a2e3976cp-55},
    {0x1.93737b0cdc5e5p+0, -0x1.75fc781b57ebcp-57}, {0x1.97d829fde4e50p+0, -0x1.d185b7c1b85d1p-54},
    {0x1.9c49182a3f090p+0, 0x1.c7c46b071f2bep-56}, {0x1.a0c667b5de565p+0, -0x1.359495d1cd533p-54},
    {0x1.a5503b23e255dp+0, -0x1.d2f6edb8d41e1p-54}, {0x1.a9e6b5579fdbfp+0, 0x1.0fac90ef7fd31p-54},
    {0x1.ae89f995ad3adp+0, 0x1.7a1cd345dcc81p-54}, {0x1.b33a2b84f15fbp+0, -0x1.2805e3084d708p-57},
    {0x1.b7f76f2fb5e47p+0, -0x1.5584f7e54ac3bp-56}, {0x1.bcc1e904bc1d2p+0, 0x1.23dd07a2d9e84p-55},
    {0x1.c199bdd85529cp+0, 0x1.11065895048ddp-55}, {0x1.c67f12e57d14bp+0, 0x1.2884dff483cadp-54},
    {0x1.cb720dcef9069p+0, 0x1.503cbd1e949dbp-56}, {0x1.d072d4a07897cp+0, -0x1.cbc3743797a9cp-54},
    {0x1.d5818dcfba487p+0, 0x1.2ed02d75b3707p-55}, {0x1.da9e603db3285p+0, 0x1.c2300696db532p-54},
    {0x1.dfc97337b9b5fp+0, -0x1.1a5cd4f184b5cp-54}, {0x1.e502ee78b3ff6p+0, 0x1.39e8980a9cc8fp-55},
    {0x1.ea4afa2a490dap+0, -0x1.e9c23179c2893p-54}, {0x1.efa1bee615a27p+0, 0x1.dc7f486a4b6b0p-54},
    {0x1.f50765b6e4540p+0, 0x1.9d3e12dd8a18bp-54}, {0x1.fa7c1819e90d8p+0, 0x1.74853f3a5931ep-55},
};
// (ln 2)^k / k!: 2^r - 1 = c1 r + … + c6 r^6 to 2^-64 for |r| <= 1/128.
constexpr double kC1 = 0x1.62e42fefa39efp-1, kC2 = 0x1.ebfbdff82c58fp-3, kC3 = 0x1.c6b08d704a0c0p-5,
                 kC4 = 0x1.3b2ab6fba4e77p-7, kC5 = 0x1.5d87fe78a6731p-10, kC6 = 0x1.430912f86c787p-13;
// Multipliers split so a float (24 bits) times hi, or an integer below 2^15
// times hi, is exact: log2(e) and log2(10) with 29-bit highs, log2(10)/2000
// with a 38-bit high.
constexpr double kLog2eHi = 0x1.7154765000000p+0, kLog2eLo = 0x1.5c17f0bbbe880p-31;
constexpr double kLog2TenHi = 0x1.a934f09000000p+1, kLog2TenLo = 0x1.e68dc57f24960p-29;
constexpr double kLog2TenMbHi = 0x1.b369690df0000p-10, kLog2TenMbLo = -0x1.1b178f113b6d9p-49;

// 2^(hi + lo). hi = (k + t) / 64 with k the integer nearest hi · 64 (ties
// to even) and |t| <= 1/2: k comes from adding 1.5 · 2^52, which leaves it
// in the low bits (no floor call: MSVC's x86-64 floor is a library call),
// and hi · 64 and t are exact (|hi · 64| < 2^16, and t is the difference of
// two doubles within a factor of two of each other, or hi · 64 itself).
inline double exp2_core(double hi, double lo) {
    if (!(hi < 1024.0) && !(hi == 1024.0 && lo < 0.0))
        return hi != hi ? hi : std::numeric_limits<double>::infinity();
    if (hi < -1000.0) return 0.0;
    constexpr double kShift = 0x1.8p52;
    const double h64 = hi * 64.0, shifted = h64 + kShift;
    const double k = shifted - kShift;
    const int32_t ki = int32_t(uint32_t(std::bit_cast<uint64_t>(shifted)));  // k, two's complement
    const double r = (h64 - k) / 64.0 + lo;  // |r| <= 1/128 + |lo|
    const Pair& t = kExp2Table[ki & 63];
    const double r2 = r * r;  // 2^r - 1, in pairs (Estrin's scheme: a shorter chain than Horner's)
    const double q = r * (kC1 + r * kC2) + r2 * (r * (kC3 + r * kC4) + r2 * (r * (kC5 + r * kC6)));
    // 2^(j/64) · 2^r = hi + (lo + hi · q), then 2^(k >> 6) exactly (the
    // result is normal: at least 2^-1001).
    const double significand = t.hi + (t.lo + t.hi * q);
    const int scale = ki >> 6;
    if (scale == 1024) return (significand * 2.0) * rt::xm::pow2(1023);
    return significand * rt::xm::pow2(scale);
}

}  // namespace

double exp2(double hi, double lo) { return exp2_core(hi, lo); }

double exp2(double x) { return exp2_core(x, 0.0); }

float exp(float x) { return float(exp2_core(double(x) * kLog2eHi, double(x) * kLog2eLo)); }

float pow10(float x) { return float(exp2_core(double(x) * kLog2TenHi, double(x) * kLog2TenLo)); }

double pow10_millibels(int32_t millibels) {
    const double mb = double(millibels);
    return exp2_core(mb * kLog2TenMbHi, mb * kLog2TenMbLo);
}

double ylog2(double y, double x) {
    if (y == 0 || x == 1.0) return 0.0 * y;
    return rt::xm::yl2x(y, x);
}

double cos(double x) { return x == 0 ? 1.0 : rt::xm::cos(x); }

}  // namespace qilin::audio::math
