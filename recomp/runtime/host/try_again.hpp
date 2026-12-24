// What the renderer goes on without for want of memory (gfx::g_left_out), and
// when each is tried again: one at a time, as nothing but a try tells whether
// there is room, and at ever longer intervals while there isn't, so that
// nothing comes and goes for ever. Times in seconds, of any clock.
#pragma once

#include <algorithm>
#include <bit>
#include <cstdint>
#include <utility>

namespace qilin::host {

class TryAgain {
public:
    static constexpr double kFirst = 10, kLongest = 300;
    static constexpr uint32_t kAnswer = 12;  // Swaps after which a try nothing was heard of has gone well

    // These were left out, for the first time or as they were tried again.
    void left_out(uint32_t bits, double now) {
        if (!bits) return;
        const bool failed = bits & trying_;
        const bool soon = rest_ > 0 && back_at_ > 0 && now - back_at_ < 2 * rest_;  // back only for a while
        if (failed || soon) rest_ = std::min(rest_ * 2, kLongest);
        else if (!out_) rest_ = kFirst;
        if (bits & ~(out_ | trying_) && back_at_ > 0 && now - back_at_ > kLongest) told_ &= ~bits;
        looked_ = failed || (looked_ && !(bits & ~out_));
        trying_ &= ~bits, out_ |= bits;
        at_ = now + rest_;
    }
    // The player has turned these off, or asks for less: nothing to try, and to be told anew the next time.
    void unwanted(uint32_t bits) { out_ &= ~bits, trying_ &= ~bits, told_ &= ~bits; }
    // Of these, the ones the player hasn't been told of yet.
    uint32_t to_tell(uint32_t bits) {
        const uint32_t fresh = bits & ~told_;
        told_ |= bits;
        return fresh;
    }
    // One to try now, or 0. `room(bit)`: whether there may be room for it.
    template <class Room>
    uint32_t due(double now, uint32_t swaps, Room&& room) {
        if (trying_) {
            if (swaps - tried_ < kAnswer) return 0;
            back_ |= trying_;
            trying_ = 0, back_at_ = now, at_ = now + 1;
        }
        if (!out_ || now < at_) return 0;
        for (int k = 1; k <= 32; ++k) {  // from the one after the last, in turn
            const uint32_t bit = std::rotl(last_, k);
            if (!(out_ & bit) || !room(bit)) continue;
            last_ = trying_ = bit, out_ &= ~bit, tried_ = swaps;
            return bit;
        }
        looked_ = true, at_ = now + 2;
        return 0;
    }
    // What a try brought back since the last call, for the log.
    uint32_t take_back() { return std::exchange(back_, 0u); }
    uint32_t trying() const { return trying_; }
    uint32_t out() const { return out_; }
    // Whether replacement pictures wait with growing: something they gave way for has not been tried since.
    bool pictures_wait() const { return (out_ | trying_) && !looked_; }
    // Another renderer: nothing is left out of it yet.
    void anew() { out_ = trying_ = back_ = 0, looked_ = false; }

private:
    uint32_t out_ = 0, trying_ = 0, told_ = 0, back_ = 0, tried_ = 0;
    uint32_t last_ = 2;  // (gfx::kRefusedScale: the dearest to try, so the last in turn)
    double at_ = 0, rest_ = 0, back_at_ = 0;
    bool looked_ = false;
};

}  // namespace qilin::host
