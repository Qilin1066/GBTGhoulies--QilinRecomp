// The I3DL2 reverb, natively: on the console the APU's DSP runs it from the
// game's effects image, driven by DSI3DL2LISTENER (docs/audio.md, "Effects").
// The model is I3DL2's own: the input through the room level and its
// high-frequency roll-off, early reflections after the reflections delay,
// and a late reverb after the reverb delay that decays by the decay time
// (faster at high frequencies, by the HF ratio), diffused by allpasses and
// made dense by eight feedback delay lines; four outputs, decorrelated, to
// the front and back speakers.
#include <algorithm>
#include <cmath>

#include "audio.hpp"
#include "audio_math.hpp"

#if defined(__x86_64__) || defined(_M_X64)
#include <emmintrin.h>
#elif defined(__aarch64__) || defined(_M_ARM64)
#include <arm_neon.h>
#endif

// (No multiply-add contraction, as in voice.cpp: the same samples everywhere.)
#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#endif

namespace qilin::audio {

namespace {

constexpr float kPi = 3.14159265358979f;
constexpr float kRate = float(kOutputRate);

// A one-pole low-pass y = (1 − a)·x + a·y[−1] whose gain at frequency f is g (≤ 1).
float one_pole_for(float g, float f) {
    g = std::clamp(g, 0.0001f, 1.0f);
    if (g >= 0.9999f) return 0.0f;
    const float c = float(math::cos(double(2.0f * kPi * std::min(f, kRate * 0.49f) / kRate)));
    const float g2 = g * g;
    const float b = 1.0f - g2 * c, d = 1.0f - g2;
    const float disc = std::max(0.0f, b * b - d * d);
    return std::clamp((b - std::sqrt(disc)) / d, 0.0f, 0.9999f);
}

uint32_t frames_for(float seconds) { return uint32_t(std::max(0.0f, seconds) * kRate + 0.5f); }

// A level decaying in the feedback below 2^-48 (-289 dB) is silence, and
// every value the reverb keeps is flushed there. A subnormal can then only
// come from a kept value times a tiny coefficient, and it either vanishes
// when added to a kept value (far below that one's last bit) or is flushed
// itself; the outputs (kept values times gains of at least 10^-5) are
// normal. So a processor that flushes subnormals to zero (some do, or are
// set to) gives the same samples as one that keeps them.
float flush(float x) { return std::fabs(x) < 0x1p-48f ? 0.0f : x; }

// Four floats at once, and one with the same operations for what four leave
// over. bits() gathers what isn't zero: sounding(), whether any was.
struct One {
    float v;
    static One load(const float* p) { return {*p}; }
    static One all(float x) { return {x}; }
    void store(float* p) const { *p = v; }
};
inline One operator+(One a, One b) { return {a.v + b.v}; }
inline One operator-(One a, One b) { return {a.v - b.v}; }
inline One operator*(One a, One b) { return {a.v * b.v}; }
inline One flush(One a) { return {flush(a.v)}; }
#if defined(__x86_64__) || defined(_M_X64)
struct Four {
    __m128 v;
    static Four load(const float* p) { return {_mm_loadu_ps(p)}; }
    static Four all(float x) { return {_mm_set1_ps(x)}; }
    void store(float* p) const { _mm_storeu_ps(p, v); }
};
inline Four operator+(Four a, Four b) { return {_mm_add_ps(a.v, b.v)}; }
inline Four operator-(Four a, Four b) { return {_mm_sub_ps(a.v, b.v)}; }
inline Four operator*(Four a, Four b) { return {_mm_mul_ps(a.v, b.v)}; }
inline Four flush(Four a) {
    const __m128 size = _mm_andnot_ps(_mm_set1_ps(-0.0f), a.v);
    return {_mm_and_ps(a.v, _mm_cmpnlt_ps(size, _mm_set1_ps(0x1p-48f)))};
}
inline void transpose(Four f[4]) { _MM_TRANSPOSE4_PS(f[0].v, f[1].v, f[2].v, f[3].v); }
struct Sounding {
    __m128 four = _mm_setzero_ps();
    bool one = false;
    void add(Four a) { four = _mm_or_ps(four, a.v); }
    void add(One a) { one |= a.v != 0.0f; }
    explicit operator bool() const {
        const __m128i size = _mm_slli_epi32(_mm_castps_si128(four), 1);  // (without the sign: -0 is silence)
        return one || _mm_movemask_epi8(_mm_cmpeq_epi32(size, _mm_setzero_si128())) != 0xFFFF;
    }
};
#elif defined(__aarch64__) || defined(_M_ARM64)
struct Four {
    float32x4_t v;
    static Four load(const float* p) { return {vld1q_f32(p)}; }
    static Four all(float x) { return {vdupq_n_f32(x)}; }
    void store(float* p) const { vst1q_f32(p, v); }
};
inline Four operator+(Four a, Four b) { return {vaddq_f32(a.v, b.v)}; }
inline Four operator-(Four a, Four b) { return {vsubq_f32(a.v, b.v)}; }
inline Four operator*(Four a, Four b) { return {vmulq_f32(a.v, b.v)}; }
inline Four flush(Four a) {
    const uint32x4_t small = vcltq_f32(vabsq_f32(a.v), vdupq_n_f32(0x1p-48f));
    return {vreinterpretq_f32_u32(vbicq_u32(vreinterpretq_u32_f32(a.v), small))};
}
inline void transpose(Four f[4]) {
    const float32x4x2_t a = vtrnq_f32(f[0].v, f[1].v), b = vtrnq_f32(f[2].v, f[3].v);
    f[0].v = vcombine_f32(vget_low_f32(a.val[0]), vget_low_f32(b.val[0])), f[1].v = vcombine_f32(vget_low_f32(a.val[1]), vget_low_f32(b.val[1]));
    f[2].v = vcombine_f32(vget_high_f32(a.val[0]), vget_high_f32(b.val[0])), f[3].v = vcombine_f32(vget_high_f32(a.val[1]), vget_high_f32(b.val[1]));
}
struct Sounding {
    uint32x4_t four = vdupq_n_u32(0);
    bool one = false;
    void add(Four a) { four = vorrq_u32(four, vreinterpretq_u32_f32(a.v)); }
    void add(One a) { one |= a.v != 0.0f; }
    explicit operator bool() const { return one || vmaxvq_u32(vshlq_n_u32(four, 1)) != 0; }
};
#else
struct Four {
    float v[4];
    static Four load(const float* p) { return {{p[0], p[1], p[2], p[3]}}; }
    static Four all(float x) { return {{x, x, x, x}}; }
    void store(float* p) const { std::copy_n(v, 4, p); }
};
template <class F>
inline Four each(F f) { return {{f(0), f(1), f(2), f(3)}}; }
inline Four operator+(Four a, Four b) { return each([&](int k) { return a.v[k] + b.v[k]; }); }
inline Four operator-(Four a, Four b) { return each([&](int k) { return a.v[k] - b.v[k]; }); }
inline Four operator*(Four a, Four b) { return each([&](int k) { return a.v[k] * b.v[k]; }); }
inline Four flush(Four a) { return each([&](int k) { return flush(a.v[k]); }); }
inline void transpose(Four f[4]) {
    for (int a = 0; a < 4; ++a)
        for (int b = 0; b < a; ++b) std::swap(f[a].v[b], f[b].v[a]);
}
struct Sounding {
    bool one = false;
    void add(Four a) { one |= a.v[0] != 0.0f || a.v[1] != 0.0f || a.v[2] != 0.0f || a.v[3] != 0.0f; }
    void add(One a) { one |= a.v != 0.0f; }
    explicit operator bool() const { return one; }
};
#endif
// step(j, One or Four) over 0 … count: four at a time, then the rest.
template <class F>
inline void over(uint32_t count, F&& step) {
    uint32_t j = 0;
    for (; j + 4 <= count; j += 4) step(j, Four{});
    for (; j < count; ++j) step(j, One{});
}

}  // namespace

float I3dl2Reverb::Allpass::run(float x, float g) {
    const float delayed = buf[pos];
    const float v = flush(x + g * delayed);
    buf[pos] = v;
    pos = pos + 1 == buf.size() ? 0 : pos + 1;
    return delayed - g * v;
}

I3dl2Reverb::I3dl2Reverb() {
    // Line lengths in milliseconds: mutually prime-ish, 30 to 70 ms.
    static constexpr float kLineMs[kLines] = {29.7f, 37.1f, 41.1f, 43.7f, 47.9f, 53.3f, 59.9f, 67.1f};
    for (uint32_t i = 0; i < kLines; ++i) lines_[i].buf.assign(frames_for(kLineMs[i] / 1000.0f * 1.0f), 0.0f);
    diffusers_[0].buf.assign(frames_for(0.0047f), 0.0f);
    diffusers_[1].buf.assign(frames_for(0.0113f), 0.0f);
    pre_.assign(frames_for(0.3f + 0.1f + 0.1f) + 1, 0.0f);  // the longest reflections delay and reverb delay, and the taps' spread
}

void I3dl2Reverb::clear() {
    in_lp_state_ = 0;
    pre_pos_ = 0;
    std::fill(pre_.begin(), pre_.end(), 0.0f);
    for (auto& diffuser : diffusers_) {
        diffuser.pos = 0;
        std::fill(diffuser.buf.begin(), diffuser.buf.end(), 0.0f);
    }
    for (auto& line : lines_) {
        line.pos = 0;
        line.state = 0;
        std::fill(line.buf.begin(), line.buf.end(), 0.0f);
    }
    on_ = closing_ = false;
    silent_ = uint32_t(pre_.size());
    fade_ = 0;
    next_.reset();
}

void I3dl2Reverb::set(const I3dl2Params& p) {
    const bool enabled = p.room > kVolumeMin;
    if (!enabled) {
        if (!on_) p_ = p;
        else if (!fade_) closing_ = true, fade_ = kFade;
        else if (!closing_) next_ = p;
        return;
    }
    // A disabled room must not replay its previous echo when it returns.
    if (closing_) clear();
    if (on_ && fade_) {  // (a sweep's steps: the latest once this one is in)
        next_ = p;
        return;
    }
    if (on_ && p == p_) return;
    if (on_) from_ = now_, fade_ = kFade;
    on_ = true;
    apply(p);
}

void I3dl2Reverb::apply(const I3dl2Params& p) {
    p_ = p;
    now_.in_gain = gain(p.room);
    in_lp_ = one_pole_for(gain(std::min(p.room_hf, 0)), p.hf_reference);
    // Reflections to +10 dB and reverb to +20 dB, as I3DL2 allows.
    now_.reflections_gain = p.reflections <= kVolumeMin ? 0.0f : float(math::pow10_millibels(std::min(p.reflections, 1000)));
    now_.late_gain = p.reverb <= kVolumeMin ? 0.0f : float(math::pow10_millibels(std::min(p.reverb, 2000)));
    // The reflections: four taps spread over 1-10 ms after the delay
    // (wider with less density); the late reverb from the delay after them.
    const float spread = 0.001f + 0.009f * (1.0f - std::clamp(p.density, 0.0f, 100.0f) / 100.0f * 0.5f);
    const float r0 = std::clamp(p.reflections_delay, 0.0f, 0.3f);
    for (uint32_t t = 0; t < 4; ++t) now_.reflection_taps[t] = frames_for(r0 + spread * float(t) / 3.0f);
    now_.late_delay = frames_for(r0 + std::clamp(p.reverb_delay, 0.0f, 0.1f));
    now_.diffusion = 0.7f * std::clamp(p.diffusion, 0.0f, 100.0f) / 100.0f;
    // Each line's feedback: −60 dB over the decay time at low frequencies,
    // over decay time × HF ratio at the HF reference.
    const float t60 = std::clamp(p.decay_time, 0.1f, 20.0f), t60_hf = t60 * std::clamp(p.decay_hf_ratio, 0.1f, 2.0f);
    for (uint32_t k = 0; k < kLines; ++k) {
        Line& l = lines_[k];
        const float seconds = float(l.buf.size()) / kRate;
        now_.line_gain[k] = math::pow10(-3.0f * seconds / t60);
        const float hf = math::pow10(-3.0f * seconds / t60_hf);
        l.lp = hf < now_.line_gain[k] ? one_pole_for(hf / now_.line_gain[k], p.hf_reference) : 0.0f;
    }
}

void I3dl2Reverb::process(Bins& bins) {
    if (!on_) return;
    const uint32_t n = bins.frames;
    const float* in = bins.bin(kI3dl2);
    float* out[4] = {bins.bin(kFrontLeft), bins.bin(kFrontRight), bins.bin(kBackLeft), bins.bin(kBackRight)};
    const uint32_t size = uint32_t(pre_.size());
    auto tap = [&](uint32_t back) {
        const uint32_t at = pre_pos_ + size - std::min(back, size - 1);
        return pre_[at >= size ? at - size : at];
    };
    // Silence in, and every delay line silent all along: silence out, with
    // nothing to work out. (The tail does reach zero: flush.)
    const bool silent_in = std::all_of(in, in + n, [](float x) { return x == 0.0f; });
    if (silent_in && silent_ >= size && !fade_) return;
    silent_ = silent_in ? std::min(silent_, size) : 0;
    for (uint32_t i = 0; i < n; ++i) {
        if (!fade_) return steady(in, out, i, n);
        // The old parameters' share while a change comes in.
        const float old = float(fade_) / float(kFade);
        const bool changing = !closing_;
        const auto mix = [&](float to, float from) { return changing ? to + (from - to) * old : to; };
        // The room: level, then the high frequencies' roll-off.
        in_lp_state_ = flush((1.0f - in_lp_) * in[i] * mix(now_.in_gain, from_.in_gain) + in_lp_ * in_lp_state_);
        pre_[pre_pos_] = in_lp_state_;
        // Early reflections, one tap to each output.
        float o[4];
        for (uint32_t t = 0; t < 4; ++t) o[t] = tap(now_.reflection_taps[t]) * now_.reflections_gain;
        float into = tap(now_.late_delay);
        if (changing) {
            for (uint32_t t = 0; t < 4; ++t) o[t] = mix(o[t], tap(from_.reflection_taps[t]) * from_.reflections_gain);
            into = mix(into, tap(from_.late_delay));
        }
        // Late reverb: diffused, into the feedback network (a Householder
        // mix: each line takes its own output less a quarter of the sum).
        const float g = mix(now_.diffusion, from_.diffusion);
        const float x = diffusers_[1].run(diffusers_[0].run(into, g), g);
        bool sounding = in_lp_state_ != 0.0f || into != 0.0f || x != 0.0f;
        float y[kLines], sum = 0.0f;
        for (uint32_t k = 0; k < kLines; ++k) y[k] = lines_[k].buf[lines_[k].pos], sum += y[k];
        for (uint32_t k = 0; k < kLines; ++k) {
            Line& l = lines_[k];
            float v = (y[k] - sum * (2.0f / kLines)) * mix(now_.line_gain[k], from_.line_gain[k]);
            l.state = flush((1.0f - l.lp) * v + l.lp * l.state);  // the high frequencies decay faster
            l.buf[l.pos] = flush(l.state + x);
            l.pos = l.pos + 1 == l.buf.size() ? 0 : l.pos + 1;
            sounding |= y[k] != 0.0f || l.state != 0.0f;
        }
        silent_ = sounding ? 0 : silent_ + 1;
        // The late reverb's level: the lines' sum carries about √8 of the input.
        const float late = mix(now_.late_gain, from_.late_gain) * 0.35f;
        o[0] += (y[0] + y[4]) * late;
        o[1] += (y[1] + y[5]) * late;
        o[2] += (y[2] + y[6]) * late;
        o[3] += (y[3] + y[7]) * late;
        for (uint32_t t = 0; t < 4; ++t) out[t][i] += closing_ ? o[t] * old : o[t];
        pre_pos_ = pre_pos_ + 1 == size ? 0 : pre_pos_ + 1;
        if (--fade_) continue;
        if (closing_) return clear();
        if (next_ && next_->room <= kVolumeMin) {
            closing_ = true, fade_ = kFade;
        } else if (next_ && *next_ != p_) {
            from_ = now_, fade_ = kFade;
            apply(*next_);
        }
        next_.reset();
    }
}

// The same sums as process has them for each frame, in the same order, but a
// step of them for many frames before the next step, four frames at a time.
// That gives the same samples because no delay line hears itself within such
// a run: a run ends where any line starts over, so it's no longer than the
// shortest (4.7 ms), and what it reads was all there before it. Only the
// two kinds of low-pass go frame by frame (the lines' eight, four at a time).
void I3dl2Reverb::steady(const float* in, float* const out[4], uint32_t i, uint32_t n) {
    constexpr uint32_t kRun = 256;
    const uint32_t size = uint32_t(pre_.size());
    float into[kRun], x[kRun], sum[kRun];
    while (i < n) {
        uint32_t m = std::min(n - i, kRun);
        m = std::min(m, size - pre_pos_);
        // Where in the input's line `back` frames ago is, the run not passing
        // that line's end, nor what it writes reaching what it has yet to read.
        const auto tap = [&](uint32_t back) {
            back = std::min(back, size - 1);
            const uint32_t at = pre_pos_ >= back ? pre_pos_ - back : pre_pos_ + size - back;
            m = std::min({m, size - at, size - back});
            return pre_.data() + at;
        };
        const float* taps[4];
        for (uint32_t t = 0; t < 4; ++t) taps[t] = tap(now_.reflection_taps[t]);
        const float* const late_tap = tap(now_.late_delay);
        for (const Allpass& a : diffusers_) m = std::min(m, uint32_t(a.buf.size()) - a.pos);
        for (const Line& l : lines_) m = std::min(m, uint32_t(l.buf.size()) - l.pos);
        Sounding sounding;
        // The room: level, then the high frequencies' roll-off.
        float* const pre = &pre_[pre_pos_];
        const float in_new = 1.0f - in_lp_;
        for (uint32_t j = 0; j < m; ++j) pre[j] = in_lp_state_ = flush(in_new * in[i + j] * now_.in_gain + in_lp_ * in_lp_state_);
        // Into the feedback network, diffused.
        const float g = now_.diffusion;
        over(m, [&]<class V>(uint32_t j, V) {
            V a = V::load(late_tap + j);
            a.store(into + j), sounding.add(a), sounding.add(V::load(pre + j));
        });
        const float* from = into;
        for (Allpass& a : diffusers_) {
            float* const buf = &a.buf[a.pos];
            over(m, [&]<class V>(uint32_t j, V) {
                const V delayed = V::load(buf + j), v = flush(V::load(from + j) + V::all(g) * delayed);
                v.store(buf + j);
                (delayed - V::all(g) * v).store(x + j);
            });
            from = x;
            a.pos = a.pos + m == a.buf.size() ? 0 : a.pos + m;
        }
        // The lines' own output, their sum, and the speakers'.
        float* y[kLines];
        for (uint32_t k = 0; k < kLines; ++k) y[k] = &lines_[k].buf[lines_[k].pos];
        const float late = now_.late_gain * 0.35f;
        over(m, [&]<class V>(uint32_t j, V) {
            V all = V::all(0.0f);
            for (const float* line : y) {
                const V v = V::load(line + j);
                sounding.add(v), all = all + v;
            }
            all.store(sum + j), sounding.add(V::load(x + j));
            for (uint32_t t = 0; t < 4; ++t) {
                const V o = V::load(taps[t] + j) * V::all(now_.reflections_gain) + (V::load(y[t] + j) + V::load(y[t + 4] + j)) * V::all(late);
                (V::load(out[t] + i + j) + o).store(out[t] + i + j);
            }
        });
        // Back into the lines: four of them, four frames, turned so that each
        // frame's four are together for the low-pass, and turned back.
        for (uint32_t k = 0; k < kLines; k += 4) {
            float state[4], lp[4], rest[4];
            for (uint32_t q = 0; q < 4; ++q) state[q] = lines_[k + q].state, lp[q] = lines_[k + q].lp, rest[q] = 1.0f - lp[q];
            const Four gain = Four::load(&now_.line_gain[k]), old_part = Four::load(lp), new_part = Four::load(rest), share = Four::all(2.0f / kLines);
            Four held = Four::load(state);
            uint32_t j = 0;
            for (; j + 4 <= m; j += 4) {
                Four f[4];
                for (uint32_t q = 0; q < 4; ++q) f[q] = Four::load(y[k + q] + j);
                transpose(f);
                for (uint32_t q = 0; q < 4; ++q) {
                    const Four v = (f[q] - Four::all(sum[j + q]) * share) * gain;
                    held = flush(new_part * v + old_part * held);
                    sounding.add(held);
                    f[q] = flush(held + Four::all(x[j + q]));
                }
                transpose(f);
                for (uint32_t q = 0; q < 4; ++q) f[q].store(y[k + q] + j);
            }
            held.store(state);
            for (uint32_t q = 0; q < 4; ++q) {
                Line& l = lines_[k + q];
                l.state = state[q];
                for (uint32_t rest_of = j; rest_of < m; ++rest_of) {
                    float& at = y[k + q][rest_of];
                    const float v = (at - sum[rest_of] * (2.0f / kLines)) * now_.line_gain[k + q];
                    l.state = flush((1.0f - l.lp) * v + l.lp * l.state);
                    sounding.add(One{l.state});
                    at = flush(l.state + x[rest_of]);
                }
                l.pos = l.pos + m == l.buf.size() ? 0 : l.pos + m;
            }
        }
        silent_ = sounding ? 0 : silent_ + m;  // (counted from the run's end: later than frame by frame, never sooner)
        pre_pos_ = pre_pos_ + m == size ? 0 : pre_pos_ + m;
        i += m;
    }
}

}  // namespace qilin::audio
