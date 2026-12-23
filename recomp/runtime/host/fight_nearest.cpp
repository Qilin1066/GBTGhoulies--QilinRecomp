// One button that fights the ghoul nearest to Cooper ([controls] fight,
// fight_button; docs/input.md). The game has no button for hitting: the right
// stick is pushed towards a ghoul as the picture shows it, which is hard for
// a hand that can't aim it, and coarse with keys. While the button is held
// the stick the game reads is pushed that way for the player; how Cooper hits,
// and with what, stays the game's own.
//
// Which ghoul: the one the game has Cooper look at. Its own search (0x7E6B0,
// each frame of play) keeps the nearest at +0xC of the player's controller
// (+0x958 of the actor). With none about, the way Cooper faces (+0x18, radians
// round) as the button goes down, to break things and to use what he holds: he
// turns a little with each blow, and would go round in a circle otherwise.
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <utility>

#include "host.hpp"
#include "input.hpp"

namespace qilin::host {
namespace {

constexpr uint32_t kPlayers = 0x511B40, kPlayerNode = 0x93C, kActors = 0x511B38, kNode = 0x934;  // as in play_tools.cpp and comfort.cpp
constexpr uint32_t kPlace = 8, kRound = 0x18, kBody = 0x95C, kMind = 0x958, kLooksAt = 0xC, kKind = 0xCDC;
constexpr uint32_t kCamera = 0x5077A8, kRight = 0x68;  // the camera in use, and its picture's way right in the world
constexpr uint32_t kReversed = 0x5122D8;               // the game's "Reverse Controls!": it turns the sticks about after this
constexpr int kOwnPush = 9800;                         // the player's own push, where the game's dead zone ends

float ldf(const rt::Mem& m, uint32_t a) { return std::bit_cast<float>(rt::ld32(m, a, 0)); }

// Still one of the level's actors (what is kept can be gone by now), a ghoul and not beaten.
bool ghoul(const rt::Mem& m, uint32_t actor) {
    uint32_t left = 256;
    for (uint32_t node = rt::ld32(m, kActors, 0); node && left; node = rt::ld32(m, node + 4, 0), --left) {
        if (node - kNode != actor) continue;
        const uint32_t body = rt::ld32(m, actor + kBody, 0);
        return rt::ld16(m, actor + kKind, 0) == 1 && body && (rt::ld16(m, body + 0x94, 0) || !rt::ld16(m, body + 0x96, 0));
    }
    return false;
}

thread_local bool t_held = false;  // the button, at the last look,
thread_local float t_faced = 0;    // ... and the way Cooper faced as it went down

}  // namespace

void fight_nearest(const rt::Mem& m, platform::PadState& s) {
    const bool held = std::exchange(t_held, s.fight);
    if (!s.fight || japan_layout() || !walks_about(m, true)) return;
    if (std::abs(int(s.thumbs[2])) > kOwnPush || std::abs(int(s.thumbs[3])) > kOwnPush) return;
    const uint32_t who = rt::ld32(m, kPlayers, 0) - kPlayerNode, mind = rt::ld32(m, who + kMind, 0), camera = rt::ld32(m, kCamera, 0);
    if (!camera) return;
    if (!held) t_faced = ldf(m, who + kRound);
    const uint32_t foe = mind ? rt::ld32(m, mind + kLooksAt, 0) : 0;
    float x = 0, z = 0;
    if (foe && ghoul(m, foe)) x = ldf(m, foe + kPlace) - ldf(m, who + kPlace), z = ldf(m, foe + kPlace + 8) - ldf(m, who + kPlace + 8);
    if (!(x * x + z * z > 0.01f)) x = std::sin(t_faced), z = std::cos(t_faced);
    // The picture's right, level with the floor; ahead is a quarter turn from it.
    const float right_x = ldf(m, camera + kRight), right_z = ldf(m, camera + kRight + 8);
    float side = x * right_x + z * right_z, ahead = x * right_z - z * right_x;
    const float length = std::sqrt(side * side + ahead * ahead);
    if (!(length > 1e-4f)) return;
    if (rt::ld32(m, kReversed, 0)) side = -side, ahead = -ahead;
    s.thumbs[2] = platform::past_game_zone(int16_t(std::lround(side / length * 32767)));
    s.thumbs[3] = platform::past_game_zone(int16_t(std::lround(ahead / length * 32767)));
}

}  // namespace qilin::host
