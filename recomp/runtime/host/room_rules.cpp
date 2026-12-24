// What a locked room asks, read for the settings' room_rules and the menu's
// list. The rules are a list at 0x5064E0 (0x88 bytes each: the kind at +0),
// and hold while the state at 0x5064D8 is 3. Each frame of an event the game
// checks each by its kind's function (the table at 0x3039C8: how it begins,
// how it is checked), strikes off those that are met or broken, and writes the
// numbers beside its signs (0xD0F20). The numbers here are worked out as that
// function does: what the player reads in words is what the sign says.
// Nothing is written.
#include <algorithm>
#include <bit>
#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

#include "host.hpp"
#include "strf.hpp"

namespace qilin::host {
namespace {
constexpr uint32_t kRules = 0x5064E0, kRulesState = 0x5064D8, kAsGoodAsWon = 0x50653C;
constexpr uint32_t kFirst = 0x18, kSecond = 0x1C;  // of a rule: the kind it is about and how many, one way round or the other
// The running event's counts (goals.cpp has the scene's): group 0 who beat
// whom, group 5 whose blows landed; a row for each kind of actor that did it,
// a number for each it was done to (kActorKinds), 0 for all of them. Cooper is 4, who is played in his place 14.
constexpr uint32_t kCounts = 0x512B78, kGroup = 0x3A24, kRow = 0xF4, kBoy = 4, kGirl = 14;
// The signs on the HUD: a list, each its own number at +0 and the number beside it at +0x40; a rule has its sign's at +0x10.
constexpr uint32_t kSigns = 0x545AB0, kSignOf = 0x10, kShown = 0x40;
thread_local std::vector<RoomRule> t_rules;

float ldf(const rt::Mem& m, uint32_t a) { return std::bit_cast<float>(rt::ld32(m, a, 0)); }
uint32_t counted(const rt::Mem& m, uint32_t group, uint32_t by, uint32_t to) { return rt::ld32(m, kCounts + group * kGroup + by * kRow + 4 * to, 0); }

// f(element) for one of the game's lists: +0 their size, +4 the first, +8 the end.
template <typename F>
void each(const rt::Mem& m, uint32_t list, F&& f) {
    const uint32_t step = list ? rt::ld16(m, list, 0) : 0;
    if (step < kSecond + 4) return;
    const uint32_t end = rt::ld32(m, list + 8, 0);
    uint32_t left = 64;
    for (uint32_t a = rt::ld32(m, list + 4, 0); a < end && left; a += step, --left) f(a);
}

RoomRule read(const rt::Mem& m, uint32_t a) {
    RoomRule r{rt::ld32(m, a, 0), -1, 0};
    const uint32_t first = rt::ld32(m, a + kFirst, 0), second = rt::ld32(m, a + kSecond, 0);
    const auto left = [](uint32_t wanted, uint32_t done) { return std::max(int32_t(wanted - done), 0); };
    switch (r.kind) {
        case 2: case 7: case 8: case 13: r.ghoul = first & 0xFFFF; break;
        case 3: r.ghoul = second & 0xFFFF, r.number = left(first, r.ghoul < kActorKinds ? counted(m, 0, 0, r.ghoul) : 0); break;
        case 18: r.ghoul = first & 0xFFFF, r.number = left(second, r.ghoul < kActorKinds ? counted(m, 0, 0, r.ghoul) : 0); break;
        case 4: case 5: {
            const float seconds = ldf(m, a + kFirst);
            r.number = seconds > 0 && seconds < 1e6f ? int32_t(seconds) : 0;
            break;
        }
        case 14: {  // (0xD01A0: all who were beaten by anyone, but for the player's own defeats)
            uint32_t beaten = 0;
            for (uint32_t by = 1; by < kActorKinds; ++by) beaten += counted(m, 0, by, 0) - counted(m, 0, by, kBoy) - counted(m, 0, by, kGirl);
            r.number = left(first, beaten);
            break;
        }
        case 16: r.number = left(first, counted(m, 5, kBoy, 0) + counted(m, 5, kGirl, 0)); break;
        default: break;
    }
    return r;
}
}  // namespace

std::vector<RoomRule> room_rules(const rt::Mem& m) {
    std::vector<RoomRule> rules;
    if (japan_layout() || rt::ld32(m, kRulesState, 0) != 3) return rules;
    const bool won = rt::ld32(m, kAsGoodAsWon, 0);  // (what is forbidden is no more: 0xD0090 and its like)
    each(m, rt::ld32(m, kRules, 0), [&](uint32_t a) {
        const RoomRule r = read(m, a);
        if (room_rule_words(r) && !(won && room_rule_forbids(r))) rules.push_back(r);
    });
    // What opens the doors first, then what not to do; each in the game's order.
    std::ranges::stable_partition(rules, [](const RoomRule& r) { return !room_rule_forbids(r); });
    return rules;
}

// Once a frame, where the game draws its health and counts (comfort.cpp);
// `shown`: the player is in control, and nothing is over the picture.
void rules_frame(const rt::Mem& m, bool shown) {
    if (shown) t_rules = room_rules(m);
    else t_rules.clear();
}
std::vector<RoomRule> take_room_rules() { return std::exchange(t_rules, {}); }

// For the log of a run without a window: each rule's kind, number and ghoul,
// and the number the game's own sign goes to ("-": it has none).
std::string room_rules_log(const rt::Mem& m) {
    std::string line;
    if (japan_layout() || rt::ld32(m, kRulesState, 0) != 3) return line;
    const uint32_t signs = rt::ld32(m, kSigns, 0);
    each(m, rt::ld32(m, kRules, 0), [&](uint32_t a) {
        const RoomRule r = read(m, a);
        std::string shown = "-";
        if (const uint32_t sign = rt::ld32(m, a + kSignOf, 0); sign && signs)
            each(m, rt::ld32(m, signs, 0), [&](uint32_t s) {
                if (rt::ld32(m, s, 0) == sign) shown = std::to_string(int32_t(rt::ld32(m, s + kShown, 0)));
            });
        line += strf("%s%u: %d of kind %u (its sign: %s)", line.empty() ? "" : ", ", r.kind, r.number, r.ghoul, shown.c_str());
    });
    return line;
}

}  // namespace qilin::host
