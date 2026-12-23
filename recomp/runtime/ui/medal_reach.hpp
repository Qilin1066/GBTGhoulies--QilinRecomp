// The medal in reach in a challenge (comfort.medal_in_reach): which it is, and
// at which number. No game memory here: play_tools.cpp reads it.
#pragma once
#include <array>
#include <cstdint>
#include <string>

namespace qilin {

// Bronze, silver, gold and platinum.
inline constexpr std::array<const char*, 4> kMedalNames = {"Bronze medal", "Silver medal", "Gold medal", "Platinum medal"};

struct MedalInReach {
    enum Kind {
        kNone,   // nothing to show
        kAt,     // `medal` is had from `at` on
        kUntil,  // `medal` is had as long as `at` isn't passed
        kBest,   // platinum, and it stays
        kGone,   // no medal can be had any more
    };
    Kind kind = kNone;
    int medal = 0;    // of kMedalNames
    int has = -1;     // the one it would be now, or -1
    int32_t at = 0;
};

// With the four numbers, what is counted so far, and whether that goes down
// (the health that is left) or up. Numbers that go down from
// bronze to platinum: less is better, as the game reads them (0x4A400).
inline MedalInReach medal_in_reach(const std::array<int32_t, 4>& medals, int32_t value, bool falls) {
    const bool less = medals[0] >= medals[1];
    int has = -1;
    for (int k = 0; k < 4; ++k)
        if (less ? value <= medals[size_t(k)] : value >= medals[size_t(k)]) has = k;
    if (falls != less) {  // it only gets worse
        if (has < 0) return {MedalInReach::kGone, 0, has, 0};
        return {MedalInReach::kUntil, has, has, medals[size_t(has)]};
    }
    if (has == 3) return {MedalInReach::kBest, 3, has, medals[3]};
    return {MedalInReach::kAt, has + 1, has, medals[size_t(has + 1)]};
}

// What is drawn of it: the numbers in words ("0:30" for a time).
struct MedalShown {
    MedalInReach::Kind kind = MedalInReach::kNone;
    int medal = 0, has = -1;
    std::string at, value;
};
}  // namespace qilin
