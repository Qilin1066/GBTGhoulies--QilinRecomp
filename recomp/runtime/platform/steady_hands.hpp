// Help for hands that tremble, tire or can't hold on (Settings' [controls]):
// what each port remembers for it, and the sums. And what makes up for the game
// looking at the controller once a frame, on a computer that draws few of them:
// 67 ms apart at 15 a second, more now and then. No devices: tested alone.
#pragma once

#include <algorithm>
#include <array>
#include <bitset>
#include <cmath>
#include <cstdint>
#include <cstdlib>

namespace qilin::platform {

// The game's looks further apart than this (ms) can miss a press, and what is
// over kAway is no slow frame: the game wasn't looking (it loads, the menu is up).
inline constexpr uint64_t kSlowLook = 20, kAway = 600;
// (30 frames a second and faster: what is timed by looks goes by the clock alone.)
inline constexpr uint64_t kQuickLook = 34;

// Presses that began and ended between two of the game's looks, which saw none
// of them: each counts as held at the next one. Not where the look before had
// the button down (that press goes on, or bounced), nor from 50 looks a second on.
template <size_t N>
class QuickPresses {
public:
    using Bits = std::bitset<N>;
    void press(size_t bit) { if (bit < N) pressed_.set(bit); }
    // The buttons to count as held beside `held`, those down now: at the game's
    // look, and (nothing changed by it) at a glance between two.
    Bits look(const Bits& held, uint64_t now) {
        const Bits more = glance(held, now);
        seen_ = held | more, pressed_.reset(), looked_at_ = std::max<uint64_t>(now, 1);
        return more;
    }
    Bits glance(const Bits& held, uint64_t now) const {
        const uint64_t apart = now - std::min(looked_at_, now);
        return looked_at_ && apart >= kSlowLook && apart <= kAway ? pressed_ & ~seen_ & ~held : Bits{};
    }
    void drop() { pressed_.reset(); }

private:
    Bits pressed_, seen_;
    uint64_t looked_at_ = 0;
};

// Short presses made one after the other, for what no hand holds: the wheel's
// steps, a stroke's. Each is down for `on` ms and up for kUp, and in both for
// as long as it takes the game to look: once, or for a press that counts only
// after `hold` ms (SteadyPresses) again that much later.
class Taps {
public:
    void add(uint64_t now, uint32_t more) {
        forget_old(now);
        if (!count_) from_ = last_ = now, down_ = true, seen_ = 0, done_ = false;
        count_ = std::min(count_ + std::min(more, kMost), kMost);  // (a wheel spun fast stops with the hand)
    }
    // At the game's look: whether it finds it down.
    bool look(uint64_t now, uint32_t on, uint32_t hold) {
        forget_old(now);
        if (!count_) return false;
        last_ = now;
        const uint64_t end = from_ + (down_ ? on : kUp);
        if (done_ && now >= end) {
            from_ = now - end <= kQuickLook ? end : now;
            if (!down_) --count_;
            down_ = !down_, seen_ = 0, done_ = false;
            if (!count_) return false;
        }
        if (!seen_) seen_ = now + 1;  // (+1: 0 is never)
        done_ = done_ || !down_ || !hold || now >= seen_ + hold;
        return down_;
    }
    bool glance(uint64_t now, uint32_t on, uint32_t hold) const { return Taps(*this).look(now, on, hold); }

private:
    static constexpr uint32_t kUp = 50, kMost = 4;
    void forget_old(uint64_t now) { if (now > last_ + 1000) count_ = 0; }  // (nobody looked)
    uint64_t from_ = 0, seen_ = 0;  // when it went down or up, and was first seen so
    uint64_t last_ = 0;             // the last look (or the first step)
    uint32_t count_ = 0;            // still to come, this one too
    bool down_ = false, done_ = false;
};

// Ten presses a second of the buttons that are held (Hold::Repeat), a bit each:
// 50 ms down, 50 up, from the look that finds one pressed (by the clock alone,
// a short tap could fall into the 50 up and be lost). Where the looks are as far
// apart as that, by turns: at 10 a second each found it the same, down for good
// or never.
class Repeats {
public:
    // Of the buttons `held`, those the game sees down.
    uint32_t down(uint64_t now, uint32_t held) const {
        const uint64_t apart = now - std::min(looked_at_, now);
        const uint32_t known = looked_at_ && apart <= kAway ? held_ : 0;
        if (apart >= 50) return held & ~(known & down_);
        uint32_t down = held;
        for (size_t k = 0; k < from_.size(); ++k)
            if ((held & known) >> k & 1 && ((now - from_[k]) / 50 & 1)) down &= ~(1u << k);
        return down;
    }
    uint32_t look(uint64_t now, uint32_t held) {
        const uint32_t seen = down(now, held);
        const uint32_t known = looked_at_ && now - std::min(looked_at_, now) <= kAway ? held_ : 0;
        for (size_t k = 0; k < from_.size(); ++k)
            if ((held & ~known) >> k & 1) from_[k] = now;
        held_ = held, down_ = seen, looked_at_ = std::max<uint64_t>(now, 1);
        return seen;
    }

private:
    uint32_t held_ = 0, down_ = 0;      // at the last look
    std::array<uint64_t, 32> from_{};   // when each was pressed
    uint64_t looked_at_ = 0;
};

// The seconds since a gyroscope's last reading. `at`: when it was read; `own`:
// by the controller's clock, both in ns. Of a slow frame's readings all are read
// at once, at its end: by `at` alone the first, the oldest, was all that counted.
class ReadingTimes {
public:
    float passed(uint64_t at, uint64_t own) {
        const uint64_t apart = at_ && at > at_ ? at - at_ : 0, by_own = own_ && own > own_ ? own - own_ : 0;
        if (apart > kQuickLook * 1'000'000) together_ = at;
        const bool together = together_ && at < together_ + 5'000'000;
        at_ = std::max<uint64_t>(at, 1), own_ = own;
        return std::min(float(together && by_own ? by_own : apart) * 1e-9f, 0.1f);
    }

private:
    uint64_t at_ = 0, own_ = 0, together_ = 0;
};

// Presses that count, of those that are held (one bit each, 25 at most): one
// held for less than `shortest` ms doesn't, nor does one that comes less than
// `again` ms after the same button was let go. 0 and 0: all count. What is seen
// changed at a look came up to a frame before: after a slow one it is taken to
// have come `late` ms ago (how_late), half of it, 100 ms at most; a press that is to last is
// seen at two looks all the same.
class SteadyPresses {
    static constexpr uint32_t kButtons = 25;  // (held_bits: 16 buttons, 8 analog ones, and the fighting button)
public:
    static uint32_t how_late(uint64_t apart) { return apart > kQuickLook && apart <= kAway ? uint32_t(std::min<uint64_t>(apart, 200) / 2) : 0; }
    uint32_t taken(uint32_t held, uint64_t now, uint32_t shortest, uint32_t again, uint32_t late = 0) {
        const uint64_t came = now - std::min<uint64_t>(late, now);
        for (uint32_t i = 0; i < kButtons; ++i) {
            const uint32_t bit = 1u << i;
            Button& b = buttons_[i];
            if (!(held & bit)) {
                if (taken_ & bit) b.let_go = came + 1;  // (+1: 0 is never)
                taken_ &= ~bit, held_ &= ~bit, refused_ &= ~bit;
                continue;
            }
            if (!(held_ & bit)) {
                held_ |= bit, b.pressed = came;
                if (b.let_go && came + 1 < b.let_go + again) refused_ |= bit;
                if (shortest && late) continue;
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
    uint64_t looked_at = 0;  // the game's last look, for them
    Repeats repeats;
    SteadyStick left, right;
    KeptPush push;
    Latch shift;
};

}  // namespace qilin::platform
