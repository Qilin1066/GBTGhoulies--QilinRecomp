// Pictures that are wrong for a single frame (QILIN_FIND_FLASHES,
// docs/graphics.md): a developer's look at every frame of a run, for what a
// player sees as a flicker and nobody finds in single pictures.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <iterator>
#include <utility>

#include "gfx.hpp"

namespace qilin::gfx {

// Where the frame in the middle differs strongly from the one before and the
// one after while those two are alike, by squares of 8x8 pixels.
struct Flash {
    uint32_t squares = 0;                          // how many
    uint32_t x = 0, y = 0, right = 0, bottom = 0;  // around them, in pixels
};
inline Flash find_flash(const Image& before, const Image& now, const Image& after) {
    constexpr uint32_t kSide = 8;
    constexpr int kStrong = 48;            // of 765, a pixel's red, green and blue together
    constexpr uint32_t kPixels = 24;       // so many of a square's 64
    constexpr uint32_t kStill = 24 * kSide * kSide;  // what else moved there, at most
    Flash f;
    if (!now.width || !now.height || before.width != now.width || after.width != now.width || before.height != now.height || after.height != now.height) return f;
    const auto apart = [](const uint8_t* a, const uint8_t* b) { return std::abs(a[0] - b[0]) + std::abs(a[1] - b[1]) + std::abs(a[2] - b[2]); };
    for (uint32_t top = 0; top + kSide <= now.height; top += kSide)
        for (uint32_t left = 0; left + kSide <= now.width; left += kSide) {
            uint32_t strong = 0, moved = 0;
            for (uint32_t y = top; y < top + kSide; ++y)
                for (uint32_t x = left; x < left + kSide; ++x) {
                    const size_t at = (size_t(y) * now.width + x) * 4;
                    const uint8_t *a = &before.rgba[at], *b = &now.rgba[at], *c = &after.rgba[at];
                    const int around = apart(a, c);
                    moved += uint32_t(around);
                    strong += std::min(apart(b, a), apart(b, c)) - around > kStrong;
                }
            if (strong < kPixels || moved > kStill) continue;
            if (!f.squares++) f.x = left, f.y = top;
            f.x = std::min(f.x, left), f.right = std::max(f.right, left + kSide), f.bottom = top + kSide;
        }
    return f;
}

// By squares of 8x8 pixels, where two frames differ strongly and two others
// (the ones beside them, on the side away from a cut) are alike.
inline Flash find_odd(const Image& odd, const Image& next, const Image& a, const Image& b) {
    constexpr uint32_t kSide = 8, kStrong = 48, kPixels = 24, kStill = 6 * kSide * kSide;
    Flash f;
    const uint32_t w = odd.width, h = odd.height;
    if (!w || !h || next.width != w || a.width != w || b.width != w || next.height != h || a.height != h || b.height != h) return f;
    const auto apart = [](const uint8_t* p, const uint8_t* q) { return uint32_t(std::abs(p[0] - q[0]) + std::abs(p[1] - q[1]) + std::abs(p[2] - q[2])); };
    for (uint32_t top = 0; top + kSide <= h; top += kSide)
        for (uint32_t left = 0; left + kSide <= w; left += kSide) {
            uint32_t strong = 0, moved = 0;
            for (uint32_t y = top; y < top + kSide; ++y)
                for (uint32_t x = left; x < left + kSide; ++x) {
                    const size_t at = (size_t(y) * w + x) * 4;
                    strong += apart(&odd.rgba[at], &next.rgba[at]) > kStrong;
                    moved += apart(&a.rgba[at], &b.rgba[at]);
                }
            if (strong < kPixels || moved > kStill) continue;
            if (!f.squares++) f.x = left, f.y = top;
            f.x = std::min(f.x, left), f.right = std::max(f.right, left + kSide), f.bottom = top + kSide;
        }
    return f;
}

// Whether the picture is another altogether: over half of its pixels (every
// fourth of every fourth line is looked at) differ strongly.
inline bool is_cut(const Image& before, const Image& now) {
    if (!now.width || !now.height || before.width != now.width || before.height != now.height) return false;
    uint32_t strong = 0, all = 0;
    for (uint32_t y = 0; y < now.height; y += 4)
        for (uint32_t x = 0; x < now.width; x += 4, ++all) {
            const uint8_t *a = &before.rgba[(size_t(y) * now.width + x) * 4], *b = &now.rgba[(size_t(y) * now.width + x) * 4];
            strong += std::abs(a[0] - b[0]) + std::abs(a[1] - b[1]) + std::abs(a[2] - b[2]) > 48;
        }
    return strong * 2 > all;
}

// The frames as they are shown. True when the third last was a flash of
// `least` squares or more, and the frames beside it nothing like one: a thing
// that flies past, or a row of posts, is unlike its neighbours every frame.
// Also when it was the first picture after a cut, or the last before one, and
// unlike the next on its side of the cut where the two after that are alike:
// a new room's first frame without its shadows, say.
class FlashWatch {
public:
    enum class Kind { Alone, AfterCut, BeforeCut };

    bool see(Image im, uint32_t least = 6) {
        std::rotate(std::begin(frames), std::begin(frames) + 1, std::end(frames));
        frames[4] = std::move(im);
        std::rotate(std::begin(flashes), std::begin(flashes) + 1, std::end(flashes));
        flashes[2] = find_flash(frames[2], frames[3], frames[4]);
        std::rotate(std::begin(cuts), std::begin(cuts) + 1, std::end(cuts));
        cuts[3] = is_cut(frames[3], frames[4]);
        const uint32_t most = flashes[1].squares;
        found_ = flashes[1], kind_ = Kind::Alone;
        if (most >= least && flashes[0].squares * 3 < most && flashes[2].squares * 3 < most) return true;
        if (cuts[1] == cuts[2]) return false;  // (cuts[k]: between frames k and k + 1)
        kind_ = cuts[1] ? Kind::AfterCut : Kind::BeforeCut;
        if (cuts[1] ? cuts[3] : cuts[0]) return false;
        found_ = cuts[1] ? find_odd(frames[2], frames[3], frames[3], frames[4]) : find_odd(frames[2], frames[1], frames[0], frames[1]);
        return found_.squares >= least;
    }
    const Flash& found() const { return found_; }
    Kind kind() const { return kind_; }
    Image frames[5];  // the flash is the one in the middle

private:
    Flash flashes[3], found_;
    Kind kind_ = Kind::Alone;
    bool cuts[4] = {};
};

}  // namespace qilin::gfx
