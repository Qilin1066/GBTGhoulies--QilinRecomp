// The playback device as its own thread last found it.
//
// Asked for the device's format, SDL waits for the device, and it holds that one for as long as it opens a new default
// (a headset connected: half a second, with Bluetooth more). Asked twice a second by the thread that feeds the sound, the
// game stood still for it. The device's own thread has the device already whenever it takes sound: it asks there
// (audio_out.cpp), and everyone else reads the answer here.
#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>

namespace qilin {

class PlayingDevice {
public:
    struct Format {
        int rate = 0, frames = 0, channels = 0;  // frames: what it takes at a time
        bool known() const { return rate > 0 && frames > 0; }
    };
    void set(const Format& f) {
        const auto bits = [](int value, unsigned width) { return uint64_t(std::clamp<int64_t>(value, 0, (int64_t{1} << width) - 1)); };
        packed_.store(bits(f.rate, 24) << 40 | bits(f.channels, 8) << 32 | bits(f.frames, 31), std::memory_order_release);
    }
    Format get() const {
        const uint64_t p = packed_.load(std::memory_order_acquire);
        return {int(p >> 40), int(p & 0x7FFFFFFF), int(p >> 32 & 0xFF)};
    }

private:
    std::atomic<uint64_t> packed_{0};
};

// How long a device may take nothing before it counts as stopped: one chosen by name a second; the system's default
// longer, as SDL moves its streams to a new default itself and takes nothing while that one opens.
inline constexpr uint64_t kStoppedMs = 1000, kStoppedOnDefaultMs = 3000;
// How long before it counts as held, and only the newest sound is kept for when it goes on.
inline constexpr uint64_t kHeldMs = 250;

}  // namespace qilin
