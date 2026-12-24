// When the game waits for its last frame to be on its way before it looks at
// the controls again (Picture::shortest; docs/graphics.md, "Shortest delay").
//
// Frames pile up only where something slower than the game takes them: the
// display with vsync, or a graphics card at its limit. Each one waiting is a
// refresh, or one of the card's frames, that a press is seen later. The render
// thread has time to spare there, and says how much with every frame. Where it
// had some at each of the last frames the queue may be a frame shorter without
// a frame fewer; where it has none any more (a heavy room), every frame's slack
// is needed, and the game runs ahead again as it does without the setting.
#pragma once

#include <algorithm>
#include <cstdint>

namespace qilin::gfx {

class ShortQueue {
public:
    // The least a frame waited, in milliseconds, for it to count. For the card
    // more: a gap in its work, from threads woken late, costs frames at once.
    static constexpr double kDisplayMs = 1, kCardMs = 2;
    static constexpr uint32_t kSpare = 8;       // so many frames in a row that waited: on
    static constexpr uint32_t kMostSpare = 256;
    static constexpr uint32_t kShort = 3;       // so many in a row that didn't: off (one late frame changes nothing)
    static constexpr uint32_t kHeld = 120;      // off again sooner than this: the next time it takes twice as many

    // A frame done, and how long it was held up by the display and by the
    // card. Whether the game is to wait for its frames from here on.
    bool frame(double display_ms, double card_ms) {
        const bool waited = display_ms > kDisplayMs || card_ms > kCardMs;
        spare_ = waited ? spare_ + 1 : 0;
        short_ = waited ? 0 : short_ + 1;
        if (on_) {
            held_ = std::min(held_ + 1, kHeld);
            if (short_ >= kShort) {
                on_ = false;
                need_ = held_ >= kHeld ? kSpare : std::min(need_ * 2, kMostSpare);
            }
        } else if (spare_ >= need_) {
            on_ = true, held_ = 0;
        }
        return on_;
    }
    bool on() const { return on_; }

private:
    bool on_ = false;
    uint32_t spare_ = 0, short_ = 0, held_ = 0, need_ = kSpare;
};

}  // namespace qilin::gfx
