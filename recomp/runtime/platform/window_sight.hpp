// Whether the game's window can be seen in full screen, not only drawn to.
//
// A player's full screen showed nothing while the window held the right
// picture: what a graphics driver or the desktop does with a window that
// covers its whole screen can't be told from the presents, which all succeed.
// So on Windows the window is looked at a few seconds after it goes full
// screen, both as the desktop holds it and as it is on the screen, and what
// was seen goes into the log (window.cpp, watch_sight). The judging is plain
// arithmetic over a few thousand pixels, so it can be checked without a screen.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <span>
#include <string>
#include <utility>

struct SDL_Window;

namespace qilin::platform {

enum class Sight : uint8_t {
    Unknown,    // couldn't be looked at (or not on this system)
    Dark,       // the window's own picture is black: nothing to compare yet
    Covered,    // another window is over it
    Seen,       // the picture is on the screen
    Missing,    // the window holds a picture, its place on the screen is black
    Exclusive,  // the same, but the driver has the screen to itself, where a black copy says nothing
    Other,      // the screen shows something else in its place
};

// Pixels as Windows gives them: blue in the lowest byte, then green and red.
inline bool lit_pixel(uint32_t p) { return std::max({p & 0xFF, (p >> 8) & 0xFF, (p >> 16) & 0xFF}) >= 24; }
inline double lit_share(std::span<const uint32_t> pixels) {
    if (pixels.empty()) return 0;
    return double(std::ranges::count_if(pixels, lit_pixel)) / double(pixels.size());
}
// How much of two pictures is the same, 0 to 1, over the pixels lit in either:
// a picture that is mostly black is no match for a black screen.
inline double alike(std::span<const uint32_t> a, std::span<const uint32_t> b) {
    if (a.size() != b.size()) return 0;
    size_t lit = 0, same = 0;
    for (size_t i = 0; i < a.size(); ++i) {
        if (!lit_pixel(a[i]) && !lit_pixel(b[i])) continue;
        ++lit;
        const auto apart = [&](int shift) { return std::abs(int((a[i] >> shift) & 0xFF) - int((b[i] >> shift) & 0xFF)); };
        same += std::max({apart(0), apart(8), apart(16)}) <= 40;
    }
    return lit ? double(same) / double(lit) : 1.0;
}

// `before` and `after`: the screen, just before and just after the window's
// own picture was taken (a fade or a cut between them isn't a fault).
inline Sight judge_sight(std::span<const uint32_t> window, std::span<const uint32_t> before, std::span<const uint32_t> after, bool exclusive) {
    if (window.empty() || before.size() != window.size() || after.size() != window.size()) return Sight::Unknown;
    if (lit_share(window) < 0.05) return Sight::Dark;
    if (std::max(alike(window, before), alike(window, after)) >= 0.5) return Sight::Seen;
    if (std::max(lit_share(before), lit_share(after)) < 0.005) return exclusive ? Sight::Exclusive : Sight::Missing;
    return Sight::Other;
}

// When to look, and what to make of it. Each time the window goes full screen
// or onto another one (start): the first look after three seconds, one every
// three until the picture was seen, ten at most. Missing twice running, the
// swapchain is asked for anew, borderless for certain (once a run).
class SightWatch {
public:
    void start(uint64_t now) {
        if (starts_ >= 6) return;  // (a window sent to and fro: enough was said)
        ++starts_, looks_ = 0, missing_ = 0, next_ = now + 3000, watching_ = true;
    }
    void stop() { watching_ = false; }
    bool due(uint64_t now) const { return watching_ && now >= next_; }
    bool watching() const { return watching_; }
    // True: what was seen is worth a line in the log.
    bool saw(Sight s, uint64_t now) {
        next_ = now + 3000;
        missing_ = s == Sight::Missing ? missing_ + 1 : 0;
        if (missing_ == 2 && !asked_) asked_ = remake_ = true, looks_ = 0;
        const bool last = ++looks_ >= 10;
        if (s == Sight::Seen || s == Sight::Unknown || s == Sight::Exclusive || last) watching_ = false;
        const bool news = s != said_ && (s != Sight::Dark || last);
        if (news) said_ = s;
        return news;
    }
    bool take_remake() { return std::exchange(remake_, false); }

private:
    uint64_t next_ = 0;
    uint32_t starts_ = 0, looks_ = 0, missing_ = 0;
    bool watching_ = false, asked_ = false, remake_ = false;
    Sight said_ = Sight::Unknown;
};

const char* sight_text(Sight s);  // for the log
// One look at `window`; `figures`: how alike and how lit, for the log. The
// screen is read in 96 x 54 places of the window's own rectangle, and nothing
// of it is kept.
Sight look_at(::SDL_Window* window, std::string* figures);
// What Windows knows of the window that SDL doesn't tell, for the log: its
// styles, whether the desktop hides it (cloaked) and whether it's in front;
// and of its screen, whether that is a virtual one. Empty elsewhere.
std::string system_facts(::SDL_Window* window);

}  // namespace qilin::platform
