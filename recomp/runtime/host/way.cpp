// The arrow to what a scene waits for (the settings' show_way): a door, a
// part of the room to walk into, a thing to take or break, the key, a ghoul
// that has to go, or the way out. What that is the scene's own script and
// rules say (scene_waits_for, self_play.cpp); here is when it's shown, and
// where in the picture. (The arrow to a bonus book: books.cpp.)
#include <array>
#include <bit>
#include <cstdint>
#include <optional>
#include <utility>

#include "host.hpp"
#include "screen_place.hpp"
#include "settings.hpp"

namespace qilin::host {
namespace {
constexpr uint32_t kTimeStep = 0x5096C0;
constexpr float kStuckAfter = 60;  // seconds in control in which nothing has moved on
thread_local std::optional<WayMark> t_way;
thread_local uint64_t t_standing = 0;
thread_local float t_idle = 0;
}  // namespace

// Once a frame, where the game draws its health and counts (comfort.cpp);
// `shown`: the player is in control, and nothing is over the picture.
void way_frame(const rt::Mem& m, const platform::Settings& s, bool shown) {
    using Way = platform::Settings::ShowWay;
    const Way when = s.show_way;
    t_way.reset();
    if (when == Way::Off) {
        t_idle = 0;
        return;
    }
    if (!shown) return;  // (the time so far is kept: a message or the pause menu is no progress)
    const uint64_t standing = scene_standing(m);
    if (standing != t_standing) t_standing = standing, t_idle = 0;
    const float step = std::bit_cast<float>(rt::ld32(m, kTimeStep, 0));
    if (step > 0 && step < 1) t_idle += step;
    const bool stuck = t_idle >= kStuckAfter;
    if (when == Way::Stuck && !stuck) return;
    const ScreenPlaces places(m);
    if (!places.known()) return;
    const std::optional<std::array<float, 3>> at = scene_waits_for(m, stuck);
    if (!at) return;
    constexpr float kOver = 13;  // (over the thing, not in it: a ghoul's head, about, and a door's upper half)
    const ScreenPlace p = places.of({(*at)[0], (*at)[1] + kOver, (*at)[2]});
    t_way = WayMark{p.x, p.y, !p.ahead || p.x < 0 || p.x > 1 || p.y < 0 || p.y > 1};
}

std::optional<WayMark> take_way_mark() { return std::exchange(t_way, std::nullopt); }

}  // namespace qilin::host
