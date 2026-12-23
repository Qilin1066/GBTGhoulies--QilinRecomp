// Help for hands that tremble, tire or can't hold on (Settings' [controls]):
// what each port remembers for it, and the sums. No devices: tested alone.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>

namespace qilin::platform {

// Presses that count, of those that are held (one bit each, 25 at most): one
// held for less than `shortest` ms doesn't, nor does one that comes less than
// `again` ms after the same button was let go. 0 and 0: all count.
class SteadyPresses {
    static constexpr uint32_t kButtons = 25;  // (held_bits: 16 buttons, 8 analog ones, and the fighting button)
public:
    uint32_t taken(uint32_t held, uint64_t now, uint32_t shortest, uint32_t again) {
        for (uint32_t i = 0; i < kButtons; ++i) {
            const uint32_t bit = 1u << i;
            Button& b = buttons_[i];
            if (!(held & bit)) {
                if (taken_ & bit) b.let_go = now + 1;  // (+1: 0 is never)
                taken_ &= ~bit, held_ &= ~bit, refused_ &= ~bit;
                continue;
            }
            if (!(held_ & bit)) {
                held_ |= bit, b.pressed = now;
                if (b.let_go && now + 1 < b.let_go + again) refused_ |= bit;
            }
            if (!(refused_ & bit) && now >= b.pressed + shortest) taken_ |= bit;
        }
        return taken_;
    }

private:
    struct Button {
        uint64_t pressed = 0, let_go = 0;
    };
    std::array<Button, kButtons> buttons_{};
    uint32_t held_ = 0, taken_ = 0, refused_ = 0;
};

// A stick that follows the hand slowly, so a tremble evens out: `percent` 0
// (as it is) to 100 (a third of a second behind). x and y in -1..1.
class SteadyStick {
public:
    void follow(float* x, float* y, uint64_t now, uint32_t percent) {
        const float behind = 3.3f * float(std::min(percent, 100u));  // ms
        const float part = !at_ || behind <= 0 ? 1.0f : 1.0f - std::exp(-float(now - at_) / behind);
        at_ = std::max<uint64_t>(now, 1);
        x_ += (*x - x_) * part, y_ += (*y - y_) * part;
        // (Let go, it comes to rest rather than nearly so.)
        if (*x == 0 && *y == 0 && std::fabs(x_) < 0.02f && std::fabs(y_) < 0.02f) x_ = y_ = 0;
        *x = x_, *y = y_;
    }

private:
    float x_ = 0, y_ = 0;
    uint64_t at_ = 0;
};

// The left stick's push kept after it's let go. A press of the button keeps
// the push there is (none: straight ahead); another push, most of the way,
// turns it; the button again ends it.
class KeptPush {
public:
    void apply(bool button, int16_t* x, int16_t* y) {
        const float px = float(*x) / 32767.0f, py = float(*y) / 32767.0f, length = std::sqrt(px * px + py * py);
        if (button && !down_) {
            on_ = !on_;
            if (on_) x_ = length >= 0.3f ? *x : int16_t(0), y_ = length >= 0.3f ? *y : int16_t(32767);
        }
        down_ = button;
        if (!on_) return;
        if (length >= 0.75f) x_ = *x, y_ = *y;
        *x = x_, *y = y_;
    }
    bool on() const { return on_; }

private:
    bool on_ = false, down_ = false;
    int16_t x_ = 0, y_ = 0;
};

// A held button's work done by one press: on at the first, off at the next.
class Latch {
public:
    bool apply(bool button) {
        if (button && !down_) on_ = !on_;
        down_ = button;
        return on_;
    }

private:
    bool on_ = false, down_ = false;
};

struct SteadyHands {
    SteadyPresses presses;
    SteadyStick left, right;
    KeptPush push;
    Latch shift;
};

}  // namespace qilin::platform
