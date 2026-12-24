// Which of several controllers plays, how far worn sticks reach, and the
// colour of health: the sums of Input's and the settings menu's. No devices:
// tested alone.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace qilin::platform {

// A button went down on a controller other than the first: does it take the
// first one's place? The one in the player's hands is to play, but two hands
// on two controllers aren't to take it from each other press by press, and
// one controller that the system lists twice isn't to change with itself.
struct Press {
    bool first_there = false;     // there is a controller in the first place
    uint64_t now = 0;             // ms
    uint64_t first_used = 0;      // ... when that one was last used (0: not yet)
    bool start = false;           // it is Start
    bool same_on_first = false;   // the first one has the same button down, or had it go down just now
};
constexpr uint64_t kAtRest = 1000;  // ms without a press or a push: put aside
constexpr uint64_t kTwin = 60;      // ms between the two reports of one press
constexpr bool takes_over(const Press& p) {
    if (!p.first_there) return true;
    if (p.same_on_first) return false;
    return p.start || !p.first_used || p.now >= p.first_used + kAtRest;
}

// The port the game listens to, as its bit (its menus choose the one that
// pressed), once the first alone has a controller: that one. What was chosen
// stays where its port is still there (an input script's).
constexpr uint32_t listens_to(uint32_t chosen, bool first_alone, uint32_t there) { return first_alone && !(chosen & there) ? 1u : chosen; }

// How far a stick reaches round its edge: turned round once or twice, the
// least of the ways it went. For the outer dead zone.
class StickReach {
public:
    void look(float x, float y) {  // -1 to 1
        const float length = std::sqrt(x * x + y * y);
        if (length < 0.5f) return;
        const int way = int(std::floor((std::atan2(y, x) / 6.2831853f + 1.0f) * float(kWays) + 0.5f)) % kWays;
        far_[size_t(way)] = std::max(far_[size_t(way)], length);
    }
    // 0-1, or 0 while it hasn't been all the way round.
    float least() const { return *std::min_element(far_.begin(), far_.end()); }

private:
    static constexpr int kWays = 12;
    std::array<float, kWays> far_{};
};
// The outer dead zone (Settings::stick_outer, 0-30) for a stick that reaches `least`.
inline uint32_t outer_for(float least) {
    const int short_of = 100 - int(std::floor(least * 100.0f + 0.01f));
    return short_of <= 0 ? 0 : uint32_t(std::min(short_of + 1, 30));  // (a little more: it isn't pushed as far each time)
}

// Health as a light's colour, 0xRRGGBB: green, yellow at half, red at the
// end, as dim as the lights controllers have by themselves. In sixteenths.
constexpr uint32_t health_colour(uint32_t sixteenths) {
    const uint32_t h = sixteenths < 16 ? sixteenths : 16;
    const uint32_t red = h >= 8 ? (16 - h) * 8 : 64, green = h >= 8 ? 64 : h * 8;
    return red << 16 | green << 8;
}

}  // namespace qilin::platform
