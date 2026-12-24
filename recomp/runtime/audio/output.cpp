// From the mix to the speakers: what the player asks for on top of the
// console's sound (docs/audio.md, "The player's options"). With every option
// as it starts, the samples pass unchanged.
#include <algorithm>
#include <cmath>
#include <utility>

#include "audio.hpp"
#include "audio_math.hpp"

#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF  // as voice.cpp
#endif

namespace qilin::audio {

void NightMode::process(float* io, uint32_t channels, uint32_t frames) {
    constexpr float kFall = 0.99833472f;  // a hop's part of 400 ms: e^(−32 / (0.4 · 48000))
    constexpr double kThreshold = -36.0, kSlope = 1.0 / 3.0, kUp = 12.0;
    if (waiting_.size() != size_t(kWait) * channels) waiting_.assign(size_t(kWait) * channels, 0.0f), wait_at_ = 0;
    for (uint32_t i = 0; i < frames; ++i) {
        float* frame = io + size_t(i) * channels;
        for (uint32_t c = 0; c < channels; ++c) peak_ = std::max(peak_, std::fabs(frame[c]));
        // What goes out came in two hops ago: the gain is on its way from what
        // that hop needed to what the one after it does.
        const float g = from_ + (to_ - from_) * (float(at_) / float(kHop));
        float* waiting = &waiting_[size_t(wait_at_) * channels];
        for (uint32_t c = 0; c < channels; ++c) frame[c] = std::exchange(waiting[c], frame[c]) * g;
        wait_at_ = (wait_at_ + 1) % kWait;
        if (++at_ < kHop) continue;
        at_ = 0;
        level_ = std::max(peak_, level_ * kFall);
        peak_ = 0;
        const double db = level_ > 1e-5f ? math::ylog2(6.020599913, double(level_)) : -100.0;
        const double over = std::max(0.0, db - kThreshold);
        const float next = float(math::exp2((kUp - (1.0 - kSlope) * over) / 6.020599913));
        from_ = std::exchange(first_, false) ? next : to_, to_ = next;
    }
}

std::vector<MixBinVolume> movie_bins(const std::vector<MixBinVolume>& bins, uint32_t speakers) {
    std::vector<MixBinVolume> to = bins;
    if (speakers < 6)
        std::erase_if(to, [&](const MixBinVolume& m) {
            return m.bin == kFrontCenter || m.bin == kLowFrequency || (speakers < 4 && (m.bin == kBackLeft || m.bin == kBackRight));
        });
    return to;
}

void HeadphoneRoom::process(const float* const speakers[5], float* stereo, uint32_t frames) {
    // The delay between the ears for a head's width at 30 and 110 degrees,
    // and one-pole low-passes: 1.1 kHz and 700 Hz to the far ear, 5 kHz for
    // the back pair to the near one (the ear's shell is in the way).
    constexpr uint32_t kFrontLag = 13, kBackLag = 29;
    constexpr float kFrontFar = 0.45f, kBackFar = 0.35f, kNear = 0.8f, kBackNear = 0.7f;
    constexpr float kFrontPole = 0.866f, kBackPole = 0.912f, kNearPole = 0.52f;
    static constexpr uint32_t kSource[4] = {0, 1, 3, 4};
    for (uint32_t i = 0; i < frames; ++i) {
        for (uint32_t s = 0; s < 4; ++s) {
            const bool back = s >= 2;
            const float x = speakers[kSource[s]][i];
            past_[s][at_] = x;
            const float late = past_[s][(at_ + kDelay - (back ? kBackLag : kFrontLag)) % kDelay];
            const float pole = back ? kBackPole : kFrontPole;
            far_[s] = (1.0f - pole) * late + pole * far_[s];
            if (std::fabs(far_[s]) < 0x1p-48f) far_[s] = 0.0f;  // (no subnormals, as the reverb's)
            float near = x;
            if (back) {
                near_[s - 2] = (1.0f - kNearPole) * x + kNearPole * near_[s - 2];
                if (std::fabs(near_[s - 2]) < 0x1p-48f) near_[s - 2] = 0.0f;
                near = near_[s - 2];
            }
            const uint32_t ear = s & 1;
            stereo[2 * i + ear] += near * (back ? kBackNear : kNear);
            stereo[2 * i + (ear ^ 1)] += far_[s] * (back ? kBackFar : kFrontFar);
        }
        const float centre = speakers[2][i] * 0.70710678f;
        stereo[2 * i] += centre, stereo[2 * i + 1] += centre;
        at_ = (at_ + 1) % kDelay;
    }
}

void Finish::process(float* io, uint32_t channels, uint32_t frames) {
    if (channels != 2 && channels != 4 && channels != 6) return;
    if (channels != channels_) {
        channels_ = channels;
        limiter_.reset(), limiting_ = false;
        cut_ = true;
    }
    if (want_.night) {
        if (!night_on_) night_ = NightMode{}, cut_ = true;
        night_.process(io, channels, frames);
    }
    night_on_ = want_.night;
    if (want_.mono) {
        // With more speakers the front pair plays what a stereo fold has in its middle, the others nothing.
        for (uint32_t i = 0; i < frames; ++i) {
            float* f = io + size_t(i) * channels;
            float x = 0.5f * (f[0] + f[1]);
            if (channels == 6) x += 0.70710678f * f[2], f[2] = f[3] = 0.0f;
            if (channels > 2) x += 0.5f * (f[channels - 2] + f[channels - 1]), f[channels - 2] = f[channels - 1] = 0.0f;
            f[0] = f[1] = x;
        }
    }
    const float level = std::clamp(want_.volume, 0.0f, 1.0f) * std::clamp(want_.boost, 1.0f, 4.0f);
    const float balance = std::clamp(want_.balance, -1.0f, 1.0f);
    const float sides[2] = {level * (1.0f - std::max(balance, 0.0f)), level * (1.0f + std::min(balance, 0.0f))};
    if (sides[0] != side_to_[0] || sides[1] != side_to_[1]) {
        const float done = 1.0f - float(ramp_) / float(kRamp);
        for (int s = 0; s < 2; ++s) side_from_[s] += (side_to_[s] - side_from_[s]) * done, side_to_[s] = sides[s];
        ramp_ = first_ ? 0 : kRamp;
    }
    first_ = false;
    if (ramp_ || side_to_[0] != 1.0f || side_to_[1] != 1.0f) {
        const float middle_to = std::max(side_to_[0], side_to_[1]);
        for (uint32_t i = 0; i < frames; ++i) {
            float g[2] = {side_to_[0], side_to_[1]}, middle = middle_to;
            if (ramp_) {
                const float left = float(ramp_) / float(kRamp);
                for (int s = 0; s < 2; ++s) g[s] += (side_from_[s] - side_to_[s]) * left;
                middle += (std::max(side_from_[0], side_from_[1]) - middle_to) * left;
                --ramp_;
            }
            float* f = io + size_t(i) * channels;
            f[0] *= g[0], f[1] *= g[1];
            if (channels == 6) f[2] *= middle, f[3] *= middle;
            if (channels > 2) f[channels - 2] *= g[0], f[channels - 1] *= g[1];
        }
    }
    // Louder than the console's, and more than two speakers in mono, can pass full scale.
    if (!limiting_ && (want_.boost > 1.0f || (want_.mono && channels > 2))) {
        limiting_ = cut_ = true;
        limiter_.emplace(channels);
    }
    if (limiting_) limiter_->process(io, frames);
    if (std::exchange(cut_, false)) {
        const uint32_t late = std::exchange(late_, 0) + (night_on_ ? NightMode::kWait : 0) + (limiting_ ? Limiter::kLookahead : 0);
        if (late) hush_ = late + kFade;
    }
    for (uint32_t i = 0; i < frames && hush_; ++i, --hush_)
        for (uint32_t c = 0; c < channels; ++c) io[size_t(i) * channels + c] *= hush_ > kFade ? 0.0f : 1.0f - float(hush_) / float(kFade);
}

}  // namespace qilin::audio
