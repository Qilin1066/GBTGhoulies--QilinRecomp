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
        // The old parameters' share while a change comes in: 0 but then.
        const float old = fade_ ? float(fade_) / float(kFade) : 0.0f;
        const bool changing = fade_ && !closing_;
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
        if (!fade_ || --fade_) continue;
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

}  // namespace qilin::audio
