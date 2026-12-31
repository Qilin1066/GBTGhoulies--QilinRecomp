// What a playback device of a low rate can't play, taken out of the sound
// before SDL makes the device's rate of it. SDL's resampler has no filter for
// that: on a Bluetooth headset whose microphone is in use (16 or 24 kHz,
// "hands-free") or a television of 32 kHz, everything above half the device's
// rate came back mirrored, as loud as it was: a harsh hiss and whistling.
//
// Eight poles at 0.42 of the device's rate. Nothing is done for devices of
// 40 kHz and more (what is mirrored there lies above 17 kHz): they get the
// samples as they are.
//
// The same file in the Qilin recomps with a sound output of their own.
// Runtime code: no std::format.
#pragma once

#include <SDL3/SDL.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <type_traits>
#include <utility>

namespace qilin {

class AudioBandLimit {
public:
    // The sound's rate and the device's (0: not known, nothing is done).
    void set(unsigned rate, unsigned device_rate) {
        if (!device_rate || device_rate >= 40000 || uint64_t{device_rate} * 100 >= uint64_t{rate} * 95) device_rate = 0;
        if (rate == rate_ && device_rate == device_rate_) return;
        rate_ = rate, device_rate_ = device_rate;
        state_ = {};
        if (idle()) return;
        const double w = 2 * std::numbers::pi * 0.42 * double(device_rate) / double(rate), c = std::cos(w);
        for (size_t s = 0; s < kSections; ++s) {
            const double q = 1 / (2 * std::cos(std::numbers::pi * double(2 * s + 1) / double(4 * kSections)));
            const double alpha = std::sin(w) / (2 * q), a0 = 1 + alpha;
            sections_[s] = {(1 - c) / 2 / a0, -2 * c / a0, (1 - alpha) / a0};
        }
    }
    // Before each block for `stream`: the rate of the device it plays on now, read again every
    // second (a headset changes it when its microphone is taken into use, and SDL carries the
    // stream over to a new default device by itself).
    void follow(SDL_AudioStream* stream, unsigned rate) {
        const Uint64 now = SDL_GetTicks();
        if (stream != stream_ || now >= next_look_) {
            stream_ = stream, next_look_ = now + 1000;
            SDL_AudioSpec device{};
            // (What SDL turns the stream into, the device's own. Asked of the device it waits for as long as SDL holds that,
            // seconds while a new default one is opened.)
            const bool known = SDL_GetAudioStreamFormat(stream, nullptr, &device) && device.freq > 0;
            const unsigned as_if = pretend_device_rate.load(std::memory_order_relaxed);
            seen_rate_ = as_if ? as_if : known ? unsigned(device.freq) : 0;
        }
        set(rate, seen_rate_);
    }
    // The sound begins anew, from silence or on another device: nothing of the one before in it.
    void restart() {
        state_ = {};
        next_look_ = 0;
    }
    bool idle() const { return device_rate_ == 0; }
    // Interleaved samples, in place; 16-bit ones are rounded, and kept within their range.
    template <class T>
    void process(T* data, size_t frames, unsigned channels) {
        static_assert(std::is_same_v<T, float> || std::is_same_v<T, int16_t>);
        if (idle()) return;
        const size_t used = std::min<size_t>(channels, kChannels);
        for (size_t c = 0; c < used; ++c) {
            auto& state = state_[c];
            for (size_t i = 0; i < frames; ++i) {
                T& sample = data[i * channels + c];
                double x = double(sample);
                for (size_t s = 0; s < kSections; ++s) {
                    const Section& f = sections_[s];
                    auto& [z1, z2] = state[s];
                    const double y = f.b * x + z1;
                    z1 = 2 * f.b * x - f.a1 * y + z2;
                    z2 = f.b * x - f.a2 * y;
                    x = y;
                }
                if constexpr (std::is_same_v<T, float>) sample = float(x);
                else sample = int16_t(std::lround(std::clamp(x, -32768.0, 32767.0)));
            }
            // (Silence: not left to fade through numbers too small for the processor to be quick with.)
            for (auto& [z1, z2] : state) {
                if (std::fabs(z1) < 1e-15) z1 = 0;
                if (std::fabs(z2) < 1e-15) z2 = 0;
            }
        }
    }
    // For the tests: every device taken as one of this rate (0: as it is). SDL's own drivers
    // without a device open at 44.1 kHz at the least.
    static inline std::atomic<unsigned> pretend_device_rate{0};

private:
    static constexpr size_t kSections = 4, kChannels = 8;
    struct Section {
        double b = 0, a1 = 0, a2 = 0;
    };
    unsigned rate_ = 0, device_rate_ = 0, seen_rate_ = 0;
    SDL_AudioStream* stream_ = nullptr;  // (only compared)
    Uint64 next_look_ = 0;
    std::array<Section, kSections> sections_{};
    std::array<std::array<std::pair<double, double>, kSections>, kChannels> state_{};
};

}  // namespace qilin
