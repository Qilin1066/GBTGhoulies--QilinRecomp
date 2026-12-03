// The audio engine's exponentials, logarithms and cosines, with the same
// bits on every platform (docs/audio.md, "The same sound on every device").
//
// The C library's exp, pow, log2 and cos differ between the MSVC runtime,
// glibc and Apple's libm (and between Apple's x86-64 and ARM64 builds) in
// the last bit, and a last bit that reaches a sample changes the sound.
// These use only IEEE addition, subtraction, multiplication and division
// (no fused multiply-add: qilin_audio is built without contraction), which
// every processor rounds alike, or the runtime's x87_math.hpp, which is
// built the same way. Defined in audio_math.cpp, so whoever calls them gets
// that file's bits whatever its own compiler flags.
#pragma once

#include <cstdint>

namespace qilin::audio::math {

// 2^x, within 0.513 ulp (a 64-entry table of 2^(j/64) to 107 bits and a
// degree-6 polynomial for |r| <= 1/128). 0 below -1000, +infinity from 1024,
// NaN for NaN.
double exp2(double x);
// 2^(hi + lo), for an exponent carried as two parts (|lo| far below |hi|'s ulp
// times 2^30 or so): the same bound, without rounding hi + lo first.
double exp2(double hi, double lo);
// e^x rounded to float: the correctly rounded value except where e^x lies
// within 0.51 double ulp of a halfway point between floats (none of the
// 2.2 billion floats in [-104, 88.7] differs from the double exp rounded to
// float: docs/audio.md).
float exp(float x);
// 10^x for a float x, to float (likewise correctly rounded).
float pow10(float x);
// 10^(millibels / 2000): a level in hundredths of a decibel as an
// amplitude, within 0.51 ulp (exact exponent for |millibels| < 2^15).
double pow10_millibels(int32_t millibels);
// y · log2(x), correctly rounded, for finite y and x > 0 (x87_math.hpp's yl2x).
double ylog2(double y, double x);
// cos(x), correctly rounded, for finite x (x87_math.hpp's).
double cos(double x);

}  // namespace qilin::audio::math
