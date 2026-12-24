// The scenes of --visit played by themselves (--play SECONDS): a developer's
// way to the faults that only show once a scene is played through, in hidden
// runs. Nothing here acts without the option. QILIN_PLAY_TRACE=1 also prints
// each second of a scene (0.1: each tenth), and what lies in a room as a part
// of it begins.
//
// It holds the controller as a player would and only reads the game's memory,
// but for Cooper's health, which is kept full: a run is short, and this player
// a poor one. (The Grim Reaper's touch beats him all the same.) What he would
// have lost is counted. QILIN_PLAY_HEALTH=own leaves it to the game (a number:
// and he begins with that much), and so does a challenge that lasts until he
// is beaten. After a defeat the log says what the game kept. For the end of an
// event within a short run: QILIN_PLAY_WEAK=N leaves no ghoul more health than
// that, QILIN_PLAY_CLOCK=SECONDS no time limit more time (until he was beaten once),
// QILIN_PLAY_FEW=N asks for no more ghouls than that, and with
// QILIN_PLAY_REAPER=wait he isn't run from.
//
// What there is to do is what the game itself waits for. A scene's script goes
// from part to part (its kind at 0x51248C, 0 for play; its number at 0x512490,
// its name at 0x512494), and while a part of play runs, the script's
// conditions are looked at once a frame (0x124BE0): a list at 0x51234C of 0x20
// bytes each, the condition's kind, then where the commands are that follow
// it, each its length and its number: up to 0x3C, and with 0x11 among them the
// part is over. The room's rules are a list at 0x5064E0 (comfort.cpp), its
// doors one at 0x4EE2B8, its regions one at 0x512344: those with bit 1 at +4
// end the scene when Cooper walks in (0x140E30). The way there is over the
// room's own map (room_path.hpp).
//
// A challenge has goals of its own (0x4E17D8, 0x14 bytes each: the kind, and
// from +8 on what it needs; checked once a frame by 0x4AB40), a state and what
// is counted (play_tools.cpp). When it is over (0x4A4D0 with 5) the number and
// the medal that go into the save are at 0x4E18F0, and it ends here too.
#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "clock.hpp"
#include "host.hpp"
#include "input.hpp"
#include "room_path.hpp"
#include "settings.hpp"
#include "strf.hpp"

namespace qilin::host {
namespace {

using Point = std::array<float, 3>;

constexpr uint32_t kPlayers = 0x511B40, kPlayerNode = 0x93C, kActors = 0x511B38, kNode = 0x934;  // as in play_tools.cpp and comfort.cpp
constexpr uint32_t kObjects = 0x511AA4, kObjectNode = 0x900, kMarker = 0x1FC;  // all there is in a room; the number a script knows a thing by
constexpr uint32_t kPlace = 8, kBody = 0x95C, kMind = 0x958, kKind = 0xCDC, kHidden = 0x197, kDrawPlaces = 0x124;
constexpr uint32_t kHealth = 0x94, kFullHealth = 0x96, kHolds = 0x48;  // of a body
constexpr uint32_t kInReach = 0x134;                                  // of the player's mind: what A takes or opens now (0x7D210)
constexpr uint32_t kCamera = 0x5077A8, kRight = 0x68, kReversed = 0x5122D8;  // (fight_nearest.cpp)
constexpr uint32_t kPart = 0x51248C, kPartNumber = 0x512490, kPartName = 0x512494, kConditions = 0x51234C;
constexpr uint32_t kRules = 0x5064E0, kRulesState = 0x5064D8, kAsGoodAsWon = 0x50653C;
constexpr uint32_t kDoors = 0x4EE2B8, kRegions = 0x512344;
// The scene's counts, 0xF4 bytes for each kind of actor, the first for them all: who was beaten, and
// from 0x524E2C on the blows of each that landed: Cooper's, and those of whoever is played in his place.
constexpr uint32_t kBeaten = 0x512B78, kBlows = 0x5251FC, kBlowsToo = 0x525B84;
constexpr uint32_t kChallengeState = 0x4E17C8, kChallengeCounts = 0x4E17CC, kChallengeGoals = 0x4E17D8, kMedals = 0x4E17DC;  // (play_tools.cpp)
constexpr uint32_t kResult = 0x4E18F0, kMedal = 0x4E18F4, kWhichChallenge = 0x506578, kRecords = 0x4E18F8, kRecordMedals = 0x4E194C;
constexpr uint32_t kMixed = 0x545D1C, kMixedPlaces = 0x545CCC;  // how many times a ghoul hides in one of ten places at most, and their markers (0x1400D0)
constexpr uint32_t kPauseMenu = 0x510CE8, kTimeStep = 0x5096C0, kRoulette = 0x433BE8;
constexpr uint32_t kFirstWeapon = 0x76, kLastWeapon = 0xE9, kBreakKey = 71, kGhoulyKey = 97, kPowerup = 108, kSpawn = 110;  // objTag_...
constexpr uint32_t kLoaderState = 0x510F5C;                          // 1: a script runs (scene_tour.cpp)
constexpr uint32_t kTotals = 0x506C78, kDefeats = 0x506C8C;          // the story's counts, five of them, and the defeats in this scene
constexpr uint32_t kRoomBroken = 0x545980;                           // his damage to the room, which rule 12 forbids
constexpr float kHoldsKey = 6.5f;  // how near he goes to what holds the key
constexpr float kStuckAfter = 60;  // seconds of play in which nothing moves on

enum Rule : uint32_t { AllBeaten, FindKey, OneKind, Number, TimeLimit, Survive, NotThisKind = 7, NextDifferent, WeaponsOnly, NoWeapons, NotHit, NothingHurt, AnyKind, NumberOfAny, GhoulyKey, FewAttacks, NoneBeaten };
enum Condition : uint32_t {
    TimeOut, GhouliesAlive, ScareNear, PickedUp, GhouliesBeaten, KnockedDown, NearDoor, Haunted, EntersRegion, LeavesRegion,
    KindBeaten, KindAlive, Removed, Touched, Hit, Triggered, Exists, Broken, HealthAtMost = 24
};
enum Counts : uint32_t { FewBlows, Buttons, Every, Damage, HealthLeft, Beaten, BeatenWithOne, Lasts, Time };                    // a challenge's (challengeId_...)
enum ChallengeGoal : uint32_t { Spared = 4, Kept = 5, KindGone = 9, NumberOfKind = 10, MostBlows = 11, NothingBroken = 12, TimeTaken = 16, TimeLeft = 17, OnlyWeapons = 18 };

float ldf(const rt::Mem& m, uint32_t a) { return std::bit_cast<float>(rt::ld32(m, a, 0)); }
Point place(const rt::Mem& m, uint32_t a) { return {ldf(m, a + kPlace), ldf(m, a + kPlace + 4), ldf(m, a + kPlace + 8)}; }
float across(const Point& a, const Point& b) { return std::hypot(a[0] - b[0], a[2] - b[2]); }

struct Goal {
    enum class Do { Walk, Fight, Take, Break } what = Do::Walk;
    uint32_t id = 0;     // the thing, the door or the region: what it is known by
    Point at{};
    float near_by = 2;   // near enough to do it
    const char* why = "";
    bool aside = false;  // a condition's, but not one that moves the scene on
};

struct Actor {
    Point at{};
    bool inside = false, said = false, seen = false;
    float outside = 0;  // seconds
};

struct Scene {
    std::string name;
    std::string end;      // how it ended
    std::string part;
    float seconds = 0, played = 0;  // of the game's time; with the player in control
    uint32_t beaten = 0, defeats = 0, blows = 0, lost = 0, came = 0;  // lost: health; came: ghouls that appeared
    std::string goal;
    std::vector<std::string> faults;
};

struct State {
    bool on = false;
    std::chrono::steady_clock::time_point until;
    std::vector<Scene> scenes;
    platform::PadState pad;
    // Where things stand in this scene.
    float idle = 0;            // seconds of play since something moved on
    uint64_t standing = 0;     // what is looked at for that
    uint32_t frame = 0;
    Goal goal;
    float at_goal = 0;                    // seconds spent on this goal
    std::map<uint32_t, float> tired;      // goals given up for now: until when (played)
    std::vector<uint32_t> looked;         // things taken or broken already
    RoomPath path;
    RoomPath::Shunned shunned;
    Point was{};
    float still = 0;                      // seconds in which Cooper got nowhere
    float slip = 0;                       // seconds left of getting loose
    std::map<uint32_t, Actor> actors;
    bool beaten_now = false;
    uint32_t health = 0;                  // Cooper's at the last frame
    float since_look = 1;                 // seconds since the goal was last chosen
    uint32_t rounds = 0;                  // looks round the room
    Point flight{};                       // where he runs from the Reaper
    float contest = 0;                    // seconds of a challenge played
    clock::Clock::time_point contest_from{};
    bool contest_on = false;
    uint32_t button = 0;                  // of a button scene: bit n the button wanted, 0 none
    uint32_t button_frame = 0;
    float since_trace = 0;
    uint32_t event = 0;                   // the state of the room's rules at the last frame (3: they hold)
    float event_for = 0;                  // seconds they have held
    bool won = false, reaper = false, loading = false;
    bool set_health = false;              // QILIN_PLAY_HEALTH=N is done
    std::vector<std::pair<uint32_t, uint32_t>> doors;  // each with its state
};
State g;

template <typename... T>
void say(const char* format, const T&... values) {
    const std::string line = strf(format, values...);
    std::printf("qilin_run: play: %s\n", line.c_str());
    std::fflush(stdout);
    note_sound_log(line);
}

void fault(const std::string& what) {
    if (g.scenes.empty()) return;
    Scene& s = g.scenes.back();
    if (std::ranges::find(s.faults, what) != s.faults.end() || s.faults.size() >= 20) return;
    s.faults.push_back(what);
    say("FAULT in %s after %.1f s: %s", s.name.c_str(), double(s.seconds), what.c_str());
}

std::string words(const rt::Mem& m, uint32_t a, uint32_t most) {
    std::string s;
    for (uint32_t k = 0; k < most; ++k) {
        const char ch = char(rt::ld8(m, a + k, 0));
        if (ch < ' ' || ch > '~') break;
        s += ch;
    }
    return s;
}
std::string actor_name(const rt::Mem& m, uint32_t actor) { return words(m, actor + 0xAB, 0x1D); }

// The elements of one of the game's lists: their size, +4 the first, +8 the end.
template <typename F>
void each(const rt::Mem& m, uint32_t list, F&& f) {
    const uint32_t l = rt::ld32(m, list, 0), step = l ? rt::ld16(m, l, 0) : 0;
    if (step < 4) return;
    const uint32_t end = rt::ld32(m, l + 8, 0);
    uint32_t left = 512;
    for (uint32_t a = rt::ld32(m, l + 4, 0); a < end && left; a += step, --left) f(a);
}
template <typename F>
void each_node(const rt::Mem& m, uint32_t list, uint32_t node, F&& f) {
    uint32_t left = 2048;
    for (uint32_t n = rt::ld32(m, list, 0); n && left; n = rt::ld32(m, n + 4, 0), --left) f(n - node);
}

bool alive(const rt::Mem& m, uint32_t actor) {
    const uint32_t body = rt::ld32(m, actor + kBody, 0);
    return body && rt::ld16(m, body + kHealth, 0);
}
bool drawn(const rt::Mem& m, uint32_t actor) {
    if (rt::ld8(m, actor + kHidden, 0)) return false;
    for (uint32_t k = 0; k < 8; ++k)
        if (rt::ld32(m, actor + kDrawPlaces + 0xC * k, 0)) return true;
    return false;
}

// Whether the part of the script is over once this condition holds.
bool moves_on(const rt::Mem& m, uint32_t condition) {
    uint32_t at = rt::ld32(m, condition + 4, 0);
    for (int k = 0; at && k < 32; ++k) {
        const uint32_t size = rt::ld32(m, at, 0), command = rt::ld32(m, at + 4, 0);
        if (command == 0x11) return true;
        if (command == 0x3C || command == 0xF || size < 8 || size > 0x1000) return false;
        at += size;
    }
    return false;
}

struct Rules {
    bool on = false, key = false, weapons = false, bare = false, none = false, fight = false;
    bool contest = false, smash = false, careful = false, lasts = false, timed = false;  // a challenge; to break all, nothing; until he is beaten; for a time
    bool counted = false;                                                                // ... in which each blow counts
    std::vector<uint32_t> wanted, spared;
};

// The challenge that is played, as rules.
void contest_rules(const rt::Mem& m, Rules& r) {
    if (rt::ld32(m, kChallengeState, 0) != 3) return;
    r.contest = r.fight = true;
    const uint32_t counts = rt::ld32(m, kChallengeCounts, 0);
    r.smash = counts == Damage, r.lasts = counts == Lasts, r.weapons = counts == BeatenWithOne, r.counted = counts == FewBlows;
    each(m, kChallengeGoals, [&](uint32_t a) {
        const uint32_t tag = rt::ld16(m, a + 8, 0);
        switch (rt::ld32(m, a, 0)) {
            case Spared: r.spared.push_back(tag); break;
            case Kept: r.spared.push_back(tag), r.lasts = r.lasts && tag == 4; break;  // (4: Cooper)
            case KindGone: case NumberOfKind: if (tag > 1) r.wanted.push_back(tag); break;
            case MostBlows: r.counted = true; break;
            case NothingBroken: r.careful = true; break;
            case TimeLeft: r.timed = true; break;
            case OnlyWeapons: r.weapons = true; break;
            default: break;
        }
    });
}
Rules rules(const rt::Mem& m) {
    Rules r;
    contest_rules(m, r);
    r.on = rt::ld32(m, kRules, 0) && rt::ld32(m, kRulesState, 0) == 3;
    if (!r.on) return r;
    each(m, kRules, [&](uint32_t a) {
        const uint32_t tag = rt::ld16(m, a + 0x18, 0);
        switch (rt::ld32(m, a, 0)) {
            case AllBeaten: case NumberOfAny: case Survive: r.fight = true; break;
            case GhoulyKey: r.fight = r.key = true; break;  // (a ghoul has it, and may hide)
            case FindKey: r.key = true; break;
            case OneKind: case AnyKind: r.fight = true, r.wanted.push_back(tag); break;
            case Number: r.fight = true, r.wanted.push_back(rt::ld16(m, a + 0x1C, 0)); break;
            case NotThisKind: r.spared.push_back(tag); break;
            case NextDifferent: r.fight = true; if (tag) r.spared.push_back(tag); break;
            case WeaponsOnly: r.weapons = true; break;
            case NoWeapons: r.bare = true; break;
            case NoneBeaten: r.none = true; break;
            case NothingHurt: case FewAttacks: r.careful = true; break;
            default: break;
        }
    });
    if (rt::ld32(m, kAsGoodAsWon, 0)) r.none = r.weapons = false, r.spared.clear();  // (what is forbidden is no more: 0xD0090 and its like)
    return r;
}

// What there is to do, the most useful first.
std::vector<Goal> goals(const rt::Mem& m, uint32_t who, const Rules& r) {
    std::vector<Goal> out, later;
    using Do = Goal::Do;
    const Point me = place(m, who);
    const uint32_t body = rt::ld32(m, who + kBody, 0), holds = rt::ld32(m, body + kHolds, 0);
    const auto region = [&](uint32_t id, Goal& goal) {
        bool found = false;
        each(m, kRegions, [&](uint32_t a) {
            if (found || rt::ld32(m, a, 0) != id) return;
            found = true;
            goal.at = {ldf(m, a + 0x20), ldf(m, a + 0x24), ldf(m, a + 0x28)};
        });
        return found;
    };
    const auto by_distance = [&](std::vector<Goal>& list) { std::ranges::stable_sort(list, {}, [&](const Goal& a) { return across(a.at, me); }); };
    bool fight = r.fight, search = r.key;
    std::vector<uint32_t> kinds;
    each(m, kConditions, [&](uint32_t a) {
        const bool on = moves_on(m, a);
        std::vector<Goal>& list = on ? out : later;
        Goal goal;
        const uint32_t id = rt::ld32(m, a + 8, 0);
        switch (rt::ld32(m, a, 0)) {
            case NearDoor:
                each(m, kDoors, [&](uint32_t d) {
                    if (rt::ld16(m, d + 4, 0) == uint16_t(id)) goal = {Do::Walk, 0x100000 + id, {ldf(m, d + 0xC), ldf(m, d + 0x10), ldf(m, d + 0x14)}, 3, "a door"}, list.push_back(goal);
                });
                break;
            case EntersRegion:
                goal = {Do::Walk, 0x200000 + id, {}, 1, "a region"};
                if (region(id, goal)) list.push_back(goal);
                break;
            case PickedUp:
            case Removed:
            case Broken:
                each_node(m, kObjects, kObjectNode, [&](uint32_t o) {
                    const bool pick = rt::ld32(m, a, 0) == PickedUp;
                    if ((pick ? rt::ld16(m, o + 6, 0) : rt::ld16(m, o + kMarker, 0)) != uint16_t(id) || o == holds) return;
                    list.push_back({pick ? Do::Take : Do::Break, o, place(m, o), pick ? 2.5f : 8.0f, pick ? "a thing to take" : "a thing to break"});
                });
                break;
            case GhouliesBeaten: case GhouliesAlive: case Hit: case HealthAtMost:
                if (on) fight = true;
                break;
            case KindBeaten: case KindAlive:
                if (on) fight = true, kinds.push_back(rt::ld16(m, a + 0xC, 0));
                break;
            case Exists: case Triggered: case Haunted:
                if (on) search = true;  // (whoever hides in the room's things)
                break;
            default: break;
        }
    });
    by_distance(out);
    const auto weapon = [&](uint32_t o) { return rt::ld16(m, o + 6, 0) >= kFirstWeapon && rt::ld16(m, o + 6, 0) <= kLastWeapon; };
    if (r.weapons && !holds) {
        std::vector<Goal> list;
        each_node(m, kObjects, kObjectNode, [&](uint32_t o) {
            // (Not one on a shelf, nor one that isn't out yet: those lie at the room's nought.)
            if (weapon(o) && place(m, o)[1] - me[1] < 10 && place(m, o) != Point{}) list.push_back({Do::Take, o, place(m, o), 2.5f, "a weapon"});
        });
        by_distance(list);
        out.insert(out.end(), list.begin(), list.begin() + std::min<ptrdiff_t>(std::ssize(list), 12));
    }
    // The ghouls: those that are wanted, or any that comes near.
    std::vector<Goal> ghouls;
    each_node(m, kActors, kNode, [&](uint32_t q) {
        if (rt::ld16(m, q + kKind, 0) != 1 || !alive(m, q) || r.none || r.smash || (r.weapons && !holds)) return;
        const uint32_t tag = rt::ld16(m, q + 6, 0);
        if (std::ranges::find(r.spared, tag) != r.spared.end()) return;
        const bool wanted = (fight && r.wanted.empty() && kinds.empty()) || std::ranges::find(r.wanted, tag) != r.wanted.end() || std::ranges::find(kinds, tag) != kinds.end();
        const Point at = place(m, q);
        if (!drawn(m, q) || (!wanted && across(at, me) > 14)) return;
        ghouls.push_back({Do::Fight, q, at, 9, wanted ? "a ghoul that is wanted" : "a ghoul near by"});
    });
    by_distance(ghouls);
    // (One right beside him comes before everything else.)
    if (!ghouls.empty() && across(ghouls[0].at, me) < 10) out.insert(out.begin(), ghouls[0]);
    out.insert(out.end(), ghouls.begin(), ghouls.end());
    // Where a ghoul may hide: the places the game chose from.
    std::vector<uint32_t> places;
    for (uint32_t k = 0; search && k < 10 * std::min(rt::ld32(m, kMixed, 0), 4u); ++k)
        if (const uint32_t marker = rt::ld16(m, kMixedPlaces + 2 * k, 0)) places.push_back(marker);
    if (r.smash) search = true;
    // The key: what drops it, and else in the things that can be broken or opened.
    std::vector<Goal> things, hides;
    each_node(m, kObjects, kObjectNode, [&](uint32_t o) {
        const uint32_t exact = rt::ld16(m, o + 6, 0), marker = rt::ld16(m, o + kMarker, 0);
        // (Of the things that can hold the key the game leaves one as the event starts: 0xD0200.)
        if (exact == kGhoulyKey) out.insert(out.begin(), {Do::Walk, o, place(m, o), 1, "the key"});
        else if (exact == kBreakKey && r.on) out.insert(out.begin(), {Do::Break, o, place(m, o), kHoldsKey, "what holds the key"});
        else if (search && !r.careful && o != holds && std::ranges::find(g.looked, o) == g.looked.end()) {
            // (A place where ghouls come out is nothing to be looked into, unless one hides there.)
            if (exact == kSpawn && std::ranges::find(places, marker) != places.end()) hides.push_back({Do::Break, o, place(m, o), 6, "a place to hide"});
            else if (weapon(o) || (marker && exact != kSpawn)) things.push_back({Do::Break, o, place(m, o), 8, "a thing to look into"});
        } else if (exact == kPowerup) later.push_back({Do::Walk, o, place(m, o), 1, "a power-up"});
    });
    by_distance(hides);
    out.insert(out.end(), hides.begin(), hides.end());
    by_distance(things);
    out.insert(out.end(), things.begin(), things.begin() + std::min<ptrdiff_t>(std::ssize(things), 40));
    // The ghouls may wait where they come out until he is near.
    if ((r.contest || (r.on && r.fight)) && ghouls.empty() && !r.smash) {
        std::vector<Goal> lairs;
        each_node(m, kObjects, kObjectNode, [&](uint32_t o) {
            if (rt::ld16(m, o + 6, 0) == kSpawn) lairs.push_back({Do::Walk, o, place(m, o), 8, "where ghouls come out"});
        });
        by_distance(lairs);
        out.insert(out.end(), lairs.begin(), lairs.begin() + std::min<ptrdiff_t>(std::ssize(lairs), 40));
    }
    std::vector<Goal> exits;
    each(m, kRegions, [&](uint32_t a) {
        if (rt::ld32(m, a + 4, 0) & 1)
            exits.push_back({Do::Walk, 0x200000 + rt::ld32(m, a, 0), {ldf(m, a + 0x20), ldf(m, a + 0x24), ldf(m, a + 0x28)}, 0.5f, "the way out"});
    });
    by_distance(exits);
    out.insert(out.end(), exits.begin(), exits.end());
    by_distance(later);
    for (Goal& goal : later) goal.aside = true;
    out.insert(out.end(), later.begin(), later.end());
    return out;
}

// The stick towards a place, as the picture shows it (fight_nearest.cpp).
void push(const rt::Mem& m, platform::PadState& s, int stick, float x, float z) {
    const uint32_t camera = rt::ld32(m, kCamera, 0);
    if (!camera) return;
    const float right_x = ldf(m, camera + kRight), right_z = ldf(m, camera + kRight + 8);
    float side = x * right_x + z * right_z, ahead = x * right_z - z * right_x;
    const float length = std::hypot(side, ahead);
    if (!(length > 1e-4f)) return;
    if (rt::ld32(m, kReversed, 0)) side = -side, ahead = -ahead;
    s.thumbs[stick] = platform::past_game_zone(int16_t(std::lround(side / length * 32767)));
    s.thumbs[stick + 1] = platform::past_game_zone(int16_t(std::lround(ahead / length * 32767)));
}

// Places that are no numbers, and whoever has left the room.
void watch(const rt::Mem& m, uint32_t who, float step) {
    if (!rt::ld32(m, RoomCells::kCount, 0)) return;
    for (auto& [q, a] : g.actors) a.seen = false;
    const auto look = [&](uint32_t q) {
        const uint32_t kind = rt::ld16(m, q + kKind, 0);
        if ((kind != 1 && q != who) || !alive(m, q)) return;
        const Point at = place(m, q);
        const std::string name = actor_name(m, q);
        if (!std::isfinite(at[0]) || !std::isfinite(at[1]) || !std::isfinite(at[2]) || !std::isfinite(ldf(m, q + 0x18)))
            return fault(strf("%s is at %g %g %g, turned %g", name.c_str(), double(at[0]), double(at[1]), double(at[2]), double(ldf(m, q + 0x18))));
        const auto [known, fresh] = g.actors.try_emplace(q);
        if (fresh && kind == 1) ++g.scenes.back().came;
        Actor& a = known->second;
        a.seen = true, a.at = at;
        bool inside = false;
        const uint32_t grids = std::min(rt::ld32(m, RoomCells::kCount, 0), 4u);
        for (uint32_t k = 0; k < grids && !inside; ++k)
            for (int n = 0; n < 5 && !inside; ++n) {  // (or right beside such a place; a table's cells are walls, but the room's)
                const uint32_t c = RoomCells::cell(m, k, at[0] + (n == 1 ? 5.0f : n == 2 ? -5.0f : 0.0f), at[2] + (n == 3 ? 5.0f : n == 4 ? -5.0f : 0.0f));
                inside = c && (rt::ld8(m, c + 7, 0) & 6) != 2 && at[1] > RoomPath::place(m, c)[1] - 12;
            }
        // (A ghoul beside Cooper is where one can stand: broken furniture leaves its cells as walls.)
        inside = inside || (kind == 1 && across(at, place(m, who)) < 16);
        if (at == Point{}) return;  // (put away for a cutscene or a button scene)
        if (inside) a.inside = true, a.outside = 0;
        // (A ghoul thrown on top of a thing by the wall is given time to come down.)
        else if (a.inside && drawn(m, q) && (a.outside += step) > (kind == 1 && at[1] > place(m, who)[1] + 8 ? 15.0f : 2.0f) && !std::exchange(a.said, true))
            fault(strf("%s has left the room: at %.1f %.1f %.1f", q == who ? "Cooper" : name.c_str(), double(at[0]), double(at[1]), double(at[2])));
    };
    each_node(m, kActors, kNode, look);
    look(who);
    std::erase_if(g.actors, [](const auto& a) { return !a.second.seen; });
}

// The Grim Reaper, whose touch is the end: he is run from, to whichever thing of
// the room is far from him, near to Cooper and not past him.
bool flee(const rt::Mem& m, uint32_t who) {
    const Point me = place(m, who);
    uint32_t reaper = 0;
    each_node(m, kActors, kNode, [&](uint32_t q) {
        if (rt::ld16(m, q + kKind, 0) == 5 && drawn(m, q)) reaper = q;
    });
    if (!reaper) return false;
    const Point him = place(m, reaper);
    static const char* const wish = std::getenv("QILIN_PLAY_REAPER");
    if (wish && std::string_view(wish) == "wait") return false;
    const float near_him = across(him, me);
    if (near_him > 90) return false;
    const bool running = g.goal.id == 0x400000 && across(g.goal.at, me) > 8 && across(g.goal.at, him) > across(g.goal.at, me);
    if (!running) {
        float best = -1e9f;
        each_node(m, kObjects, kObjectNode, [&](uint32_t o) {
            const Point at = place(m, o);
            const float way = across(at, me), x = (at[0] - me[0]) * (him[0] - me[0]) + (at[2] - me[2]) * (him[2] - me[2]);
            if (way < 15 || std::abs(at[1] - me[1]) > 30) return;
            const float good = across(at, him) - way * 0.6f - std::max(x / (way * std::max(near_him, 1.0f)), 0.0f) * 120;
            if (good > best) best = good, g.flight = at;
        });
        if (best == -1e9f) return false;
        g.at_goal = 0;
    }
    g.goal = {Goal::Do::Walk, 0x400000, g.flight, 4, "away from the Reaper"};
    RoomPath::Shunned round_him = g.shunned;
    for (int x = -24; x <= 24; x += 4)
        for (int z = -24; z <= 24; z += 4)
            if (const uint32_t cell = RoomPath::under(m, {him[0] + float(x), him[1], him[2] + float(z)})) round_him[cell] += 60;
    g.path = RoomPath::find(m, me, g.flight, round_him);
    if (g.path.way.empty()) g.goal.id = 0;
    return true;
}

void next_goal(const rt::Mem& m, uint32_t who, const Rules& r) {
    if (flee(m, who)) return;
    const std::vector<Goal> all = goals(m, who, r);
    const float now = g.scenes.back().played;
    const Goal* pick = nullptr;
    const Point me = place(m, who);
    int tries = 0;
    for (const Goal& goal : all) {
        if (const auto t = g.tired.find(goal.id); t != g.tired.end() && t->second > now) continue;
        g.path = RoomPath::find(m, me, goal.at, g.shunned);
        // (A way out behind a shut door isn't one yet; past the door's own cells there may be no map.)
        // (What holds the key may hang high.)
        const bool there = g.path.left < (goal.id >= 0x100000 && goal.id < 0x300000                       ? 14.0f
                                          : goal.what == Goal::Do::Take                                  ? 10.0f
                                          : goal.what == Goal::Do::Fight || goal.near_by == kHoldsKey ? 34.0f
                                                                                                      : 18.0f);
        if (there) {
            pick = &goal;
            break;
        }
        g.tired[goal.id] = now + 2;
        if (++tries >= 8) break;
    }
    if (!pick) {
        // Nothing to be got to: somewhere else in the room, as a player looks round.
        if (g.goal.id == 0x300000 + g.rounds && (g.at_goal > 6 || across(g.goal.at, me) < 4)) ++g.rounds;
        Goal round{Goal::Do::Walk, 0x300000 + g.rounds, me, 3, "a look round"};
        const float way = float(g.rounds) * 2.4f;
        round.at = {me[0] + 60 * std::sin(way), me[1], me[2] + 60 * std::cos(way)};
        if (g.goal.id == round.id) round.at = g.goal.at;
        g.path = RoomPath::find(m, me, round.at, g.shunned);
        if (!g.path.way.empty()) round.at = g.path.way.back();
        if (g.goal.id != round.id) g.at_goal = 0;
        g.goal = round;
        return;
    }
    if (g.goal.id != pick->id) g.at_goal = 0;
    g.goal = *pick;
}

void trace(const rt::Mem& m, uint32_t who, bool free) {
    static const bool asked = std::getenv("QILIN_PLAY_TRACE") != nullptr;
    if (!asked || !who) return;
    const Scene& s = g.scenes.back();
    const Point me = who ? place(m, who) : Point{};
    static uint32_t part = ~0u;
    if (const uint32_t now = rt::ld32(m, kPartNumber, 0) * 4 + rt::ld32(m, kPart, 0); free && std::exchange(part, now) != now)
        each_node(m, kObjects, kObjectNode, [&](uint32_t o) {
            const Point at = place(m, o);
            const RoomPath way = RoomPath::find(m, me, at, {});
            std::printf("THING %x tag %u %u marker %u at %.0f %.0f %.0f left %.0f\n", o, uint32_t(rt::ld16(m, o + 4, 0)), uint32_t(rt::ld16(m, o + 6, 0)), uint32_t(rt::ld16(m, o + kMarker, 0)),
                        double(at[0]), double(at[1]), double(at[2]), double(way.left));
        });
    const uint32_t body = rt::ld32(m, who + kBody, 0);
    // (What holds the player: walking_about's words, and the state Cooper is in.)
    std::string more = strf(" cutscene %x page %x pause %x held %x message %x done %x on %x still %.2f health %u state %u", rt::ld32(m, 0x4E1C34, 0), rt::ld32(m, 0x4DE9AC, 0),
                            rt::ld32(m, kPauseMenu, 0), rt::ld32(m, 0x50E768, 0), rt::ld32(m, 0x4EE1EC, 0), rt::ld32(m, 0x50E788, 0), rt::ld32(m, 0x50E78C, 0),
                            double(ldf(m, 0x4312DC)), body ? uint32_t(rt::ld16(m, body + kHealth, 0)) : 0u, body ? uint32_t(rt::ld16(m, body + 0x748, 0)) : 0u);
    // (The ghoul after which he is was looked at in the frame before: beaten, it may be gone
    // since, its memory with it. So it is asked of the game's list, not of ours.)
    bool there = false;
    if (g.goal.what == Goal::Do::Fight) each_node(m, kActors, kNode, [&](uint32_t q) { there = there || q == g.goal.id; });
    if (there)
        if (const uint32_t its = rt::ld32(m, g.goal.id + kBody, 0))
            more += strf(" ghoul %s health %u state %u", actor_name(m, g.goal.id).c_str(), uint32_t(rt::ld16(m, its + kHealth, 0)), uint32_t(rt::ld16(m, its + 0x748, 0)));
    if (const uint32_t state = rt::ld32(m, kChallengeState, 0); state > 1) {
        more += strf(" challenge %u counts %u", state, rt::ld32(m, kChallengeCounts, 0));
        each(m, kChallengeGoals, [&](uint32_t a) { more += strf(" %u:%u:%.1f", rt::ld32(m, a, 0), rt::ld32(m, a + 8, 0) & 0xFFFF, double(ldf(m, a + 8))); });
    }
    if (const uint32_t mind = rt::ld32(m, who + kMind, 0))
        if (const uint32_t usable = rt::ld32(m, mind + kInReach, 0)) more += strf(" in reach %x", usable);
    more += strf(" broken %u beaten %u blows %u lost %u came %u |", rt::ld32(m, 0x54597C, 0), s.beaten, s.blows, s.lost, s.came);
    each(m, kConditions, [&](uint32_t a) { more += strf(" %u%s:%x", rt::ld32(m, a, 0), moves_on(m, a) ? "!" : "", rt::ld32(m, a + 8, 0)); });
    more += " | rules";
    if (rt::ld32(m, kRules, 0)) each(m, kRules, [&](uint32_t a) { more += strf(" %u:%x:%x", rt::ld32(m, a, 0), rt::ld32(m, a + 0x18, 0), rt::ld32(m, a + 0x1C, 0)); });
    more += strf("(%u) | doors", rt::ld32(m, kRulesState, 0));
    each(m, kDoors, [&](uint32_t d) { more += strf(" %u:%u", uint32_t(rt::ld16(m, d + 4, 0)), uint32_t(rt::ld16(m, d + 6, 0))); });
    std::printf("PLAY %6.1f %s part %u.%u at %.0f %.0f %.0f %s: %s %x at %.0f %.0f %.0f way %zu left %.0f%s%s |%s\n", double(s.seconds), free ? "free" : "held", rt::ld32(m, kPart, 0),
                rt::ld32(m, kPartNumber, 0), double(me[0]), double(me[1]), double(me[2]), g.still > 0.5f ? "STILL" : "", g.goal.why, g.goal.id, double(g.goal.at[0]),
                double(g.goal.at[1]), double(g.goal.at[2]), g.path.way.size(), double(g.path.left), g.button ? " button" : "",
                rt::ld32(m, kAsGoodAsWon, 0) ? " AS GOOD AS WON" : "", more.c_str());
}

}  // namespace

void self_play(double seconds) {
    g = {};
    g.on = true;
    g.until = std::chrono::steady_clock::now() + std::chrono::milliseconds(int64_t(seconds * 1000));
}
bool self_playing() { return g.on; }

// The scene that runs from here on.
void self_play_scene(const std::string& name) {
    if (!g.on) return;
    const auto until = g.until;
    std::vector<Scene> scenes = std::move(g.scenes);
    g = {};
    g.on = true, g.until = until, g.scenes = std::move(scenes);
    g.scenes.push_back({.name = name, .end = {}, .part = {}, .goal = {}, .faults = {}});
}

void self_play_ends(const char* how) {
    if (!g.on || g.scenes.empty() || !g.scenes.back().end.empty()) return;
    Scene& s = g.scenes.back();
    s.end = how;
    g.pad = {};  // (nothing asks self_play_frame between two scenes: an A held then stayed held, and a chapter's page waits for one pressed anew)
    say("%s: %s after %.1f s, %.1f of them played; part %s; %u ghouls came, %u beaten with %u blows; %u health lost, %u defeats, %zu faults; last goal: %s", s.name.c_str(), how,
        double(s.seconds), double(s.played), s.part.c_str(), s.came, s.beaten, s.blows, s.lost, s.defeats, s.faults.size(), s.goal.c_str());
}

void self_play_report() {
    if (!g.on) return;
    self_play_ends("the run ended");
    say("%zu scenes:", g.scenes.size());
    for (const Scene& s : g.scenes) {
        say("  %-32s %-14s %6.1f s, part %s, %u came, %u beaten, %u blows, %u health lost, %u defeats", s.name.c_str(), s.end.c_str(), double(s.played), s.part.c_str(), s.came,
            s.beaten, s.blows, s.lost, s.defeats);
        for (const std::string& f : s.faults) say("    FAULT: %s", f.c_str());
    }
    std::fflush(stdout);
}

void self_play_buttons(const rt::Mem& m, uint32_t scene) {
    if (!g.on) return;
    const uint32_t state = rt::ld32(m, scene + 0x34, 0), n = rt::ld32(m, scene + 0x20C, 0);
    g.button = (state == 5 || state == 6) && n < 64 ? 1u << (rt::ld32(m, scene + 0x214 + 4 * n, 0) & 3) : 0;
    g.button_frame = g.frame;
}

namespace {
// The challenges in the menu's order, each with its medals' numbers from
// bronze to platinum (the disc's aid_misc_ghoulies_challenges_*). The menu
// puts them where the game looks as one is chosen (0xD75BF); --visit goes past it.
struct Challenge {
    std::string_view name;
    std::array<int32_t, 4> medals;
};
constexpr Challenge kChallenges[] = {
    {"snookerskeletons", {4, 8, 12, 16}},      {"bringouttheimps", {12, 24, 36, 48}},   {"superdupershock", {3, 6, 9, 12}},
    {"discodivas", {3, 8, 13, 18}},            {"soakazombie", {115, 100, 85, 70}},     {"atouchoffrost", {4, 7, 10, 13}},
    {"protectfiddler", {15, 30, 45, 60}},      {"whosthedaddy", {1, 3, 5, 7}},          {"smashthestudybuddy", {3500, 6000, 8500, 11000}},
    {"chopsockywhacky", {4, 8, 12, 16}},       {"amberwantsakiss", {105, 85, 65, 45}},  {"heybigswinger", {2, 5, 8, 11}},
    {"mindthepots", {5, 9, 13, 17}},           {"kickemquick", {95, 80, 65, 50}},       {"takeoutthetrash", {18, 15, 12, 9}},
    {"dirtylaundry", {12, 18, 24, 30}},        {"scaredyspiders", {8, 13, 18, 23}},     {"bedtimegory", {5, 11, 17, 23}},
    {"whosthedaddyagain", {6, 9, 12, 15}},     {"meetthereaper", {25, 40, 55, 70}},
};
void as_from_the_menu(const rt::Mem& m, std::string_view scene) {
    constexpr std::string_view prefix = "ghoulies_challenges_";
    if (!scene.starts_with(prefix)) return;
    for (uint32_t k = 0; k < std::size(kChallenges); ++k) {
        if (kChallenges[k].name != scene.substr(prefix.size())) continue;
        rt::st32(m, kWhichChallenge, k, 0);
        // (A new save's record: none. 0 would be the best there is where fewer are better.)
        if (!rt::ld32(m, kRecordMedals + 4 * k, 0)) rt::st32(m, kRecords + 4 * k, ~0u, 0);
        for (uint32_t n = 0; n < 4; ++n) rt::st32(m, kMedals + 4 * n, uint32_t(kChallenges[k].medals[n]), 0);
    }
}
// QILIN_PLAY_CLOCK=SECONDS: a challenge or an event with a time limit starts with no more
// than this left, for its end at rates where a whole minute is too long a run.
void shorter(const rt::Mem& m, uint32_t list, uint32_t kind, uint32_t left) {
    static const char* const wish = std::getenv("QILIN_PLAY_CLOCK");
    const float most = wish ? float(std::atof(wish)) : 0.0f;
    if (most <= 0) return;
    each(m, list, [&](uint32_t a) {
        if (rt::ld32(m, a, 0) == kind && ldf(m, a + left) > most) rt::st32(m, a + left, std::bit_cast<uint32_t>(most), 0);
    });
}
// QILIN_PLAY_FEW=N: no more than so many ghouls to be beaten, where a number is asked for.
void fewer(const rt::Mem& m, uint32_t list, uint32_t kind, uint32_t number) {
    static const char* const wish = std::getenv("QILIN_PLAY_FEW");
    const int most = wish ? std::atoi(wish) : 0;
    if (most <= 0) return;
    each(m, list, [&](uint32_t a) {
        if (rt::ld32(m, a, 0) == kind && int32_t(rt::ld32(m, a + number, 0)) > most) rt::st32(m, a + number, uint32_t(most), 0);
    });
}

// What the game keeps of a scene, for the log.
std::string kept(const rt::Mem& m, uint32_t body) {
    std::string more = strf("part %u.%u; health %u of %u, holds %u; %u beaten; %u defeats here; the story's counts", rt::ld32(m, kPart, 0), rt::ld32(m, kPartNumber, 0),
                            uint32_t(rt::ld16(m, body + kHealth, 0)), uint32_t(rt::ld16(m, body + kFullHealth, 0)),
                            rt::ld32(m, body + kHolds, 0) ? uint32_t(rt::ld16(m, rt::ld32(m, body + kHolds, 0) + 6, 0)) : 0u, rt::ld32(m, kBeaten, 0), rt::ld32(m, kDefeats, 0));
    for (uint32_t k = 0; k < 5; ++k) more += strf(" %u", rt::ld32(m, kTotals + 4 * k, 0));
    if (const auto* const set = d3d_config().settings; set && set->defeat_help) more += strf("; hits take %u %%", damage_share(m, *set));
    return more;
}

// The events of a scene as they begin and end, the Reaper and the doors, for the log.
void event_frame(const rt::Mem& m, float step) {
    Scene& s = g.scenes.back();
    std::string doors;
    std::vector<std::pair<uint32_t, uint32_t>> now;
    each(m, kDoors, [&](uint32_t d) { now.emplace_back(rt::ld16(m, d + 4, 0), rt::ld16(m, d + 6, 0)); });
    if (now.size() == g.doors.size())
        for (size_t k = 0; k < now.size(); ++k)
            if (now[k] != g.doors[k]) doors += strf(" %u:%u", now[k].first, now[k].second);
    g.doors = std::move(now);
    if (!doors.empty()) say("%.2f s: doors changed%s", double(s.seconds), doors.c_str());
    const uint32_t state = rt::ld32(m, kRules, 0) ? rt::ld32(m, kRulesState, 0) : 0;
    const auto list = [&] {
        std::string more;
        if (rt::ld32(m, kRules, 0))
            each(m, kRules, [&](uint32_t a) {
                const uint32_t kind = rt::ld32(m, a, 0);
                more += kind == TimeLimit || kind == Survive ? strf(" %u:%.2fs", kind, double(ldf(m, a + 0x18))) : strf(" %u:%x:%x", kind, rt::ld32(m, a + 0x18, 0), rt::ld32(m, a + 0x1C, 0));
            });
        return more;
    };
    if (state == 3 && g.event != 3) {
        fewer(m, kRules, Number, 0x18), fewer(m, kRules, NumberOfAny, 0x18);
        if (!s.defeats) shorter(m, kRules, TimeLimit, 0x18), shorter(m, kRules, Survive, 0x18);
        g.event_for = 0;
        say("%.2f s: an event begins, rules%s", double(s.seconds), list().c_str());
    }
    if (state == 3) g.event_for += step;
    if (state != 3 && g.event == 3)
        say("%.2f s: the event is over after %.2f s (state %u), %u beaten with %u blows, %u of damage to the room, %u health lost", double(s.seconds), double(g.event_for), state, s.beaten,
            s.blows, rt::ld32(m, kRoomBroken, 0), s.lost);
    g.event = state;
    const bool won = state == 3 && rt::ld32(m, kAsGoodAsWon, 0);
    if (won && !g.won) say("%.2f s: as good as won, %.2f s into the event, rules%s", double(s.seconds), double(g.event_for), list().c_str());
    g.won = won;
    // (He is sent when a rule is broken or a time limit is over: 0xCF7B0.)
    bool reaper = false;
    each_node(m, kActors, kNode, [&](uint32_t q) { reaper = reaper || (rt::ld16(m, q + kKind, 0) == 5 && drawn(m, q)); });
    if (reaper != g.reaper) say("%.2f s: the Reaper %s, %.2f s into the event, rules%s", double(s.seconds), reaper ? "comes" : "is gone", double(g.event_for), list().c_str());
    g.reaper = reaper;
}

// A challenge from its first moment to its end: true once its number and medal stand.
bool contest_frame(const rt::Mem& m, float step, bool free) {
    const uint32_t state = rt::ld32(m, kChallengeState, 0);
    if (state == 3) {
        if (!std::exchange(g.contest_on, true)) g.contest_from = clock::now(), as_from_the_menu(m, g.scenes.back().name), shorter(m, kChallengeGoals, TimeLeft, 8),
            fewer(m, kChallengeGoals, NumberOfKind, 0xC);
        if (free) g.contest += step;
        return false;
    }
    if (!g.contest_on || state != 5) return false;
    static constexpr const char* kNames[] = {"none", "lost", "no medal", "bronze", "silver", "gold", "platinum"};
    const uint32_t medal = rt::ld32(m, kMedal, 0), which = std::min(rt::ld32(m, kWhichChallenge, 0), 20u);
    std::string more;
    for (uint32_t k = 0; k < 4; ++k) more += strf(" %d", int32_t(rt::ld32(m, kMedals + 4 * k, 0)));
    each(m, kChallengeGoals, [&](uint32_t a) {
        if (const uint32_t kind = rt::ld32(m, a, 0); kind == TimeTaken || kind == TimeLeft) more += strf("; its clock %.2f", double(ldf(m, a + 8)));
    });
    // (The two clocks: the game's steps while Cooper is free, and the time that went by, cutscenes and all.)
    say("challenge over: %d, %s; %.2f s of play in %.2f s; the medals are at%s; to be saved for challenge %u: %d, %s", int32_t(rt::ld32(m, kResult, 0)), kNames[std::min(medal, 6u)],
        double(g.contest), std::chrono::duration<double>(clock::now() - g.contest_from).count(), more.c_str(), which, int32_t(rt::ld32(m, kRecords + 4 * which, 0)),
        kNames[std::min(rt::ld32(m, kRecordMedals + 4 * which, 0), 6u)]);
    self_play_ends(medal < 7 ? kNames[medal] : "over");
    return true;
}
}  // namespace

SelfPlay self_play_frame(rt::Context& c) {
    if (!g.on) return SelfPlay::GoesOn;
    if (std::chrono::steady_clock::now() >= g.until) return SelfPlay::OutOfTime;
    if (g.scenes.empty()) return SelfPlay::GoesOn;
    if (japan_layout()) {  // (the addresses here are the other builds')
        say("%s", "not with Japan's and Asia's build");
        return SelfPlay::OutOfTime;
    }
    const rt::Mem m{c.mem, c.mem_size};
    Scene& s = g.scenes.back();
    const float step = std::clamp(ldf(m, kTimeStep), 0.0f, 0.1f);
    s.seconds += step;
    ++g.frame;
    g.pad = {};
    const uint32_t node = rt::ld32(m, kPlayers, 0), who = node ? node - kPlayerNode : 0, body = who ? rt::ld32(m, who + kBody, 0) : 0;
    const bool free = walks_about(m, true);
    if (rt::ld32(m, kLoaderState, 0) != 1) {
        g.actors.clear(), g.goal = {}, g.path = {};  // (they are gone, and what they were is read no more)
        if (!std::exchange(g.loading, true) && g.beaten_now) say("%.2f s: the scene is asked for again", double(s.seconds));
    } else if (g.loading && s.defeats && who && body && free) {
        say("%.2f s: the scene goes on after a defeat: %s", double(s.seconds), kept(m, body).c_str());
        State fresh;
        fresh.on = true, fresh.until = g.until, fresh.frame = g.frame, fresh.set_health = true;
        fresh.scenes = std::move(g.scenes), fresh.actors = std::move(g.actors);
        g = std::move(fresh);
        return SelfPlay::GoesOn;
    }
    static const char* const pace = std::getenv("QILIN_PLAY_TRACE");
    if ((g.since_trace += step) >= (pace ? std::clamp(float(std::atof(pace)), 0.01f, 1.0f) : 1.0f)) g.since_trace = 0, trace(m, who, free);
    event_frame(m, step);
    static const char* const weak = std::getenv("QILIN_PLAY_WEAK");
    if (const int most = weak ? std::atoi(weak) : 0; most > 0)
        each_node(m, kActors, kNode, [&](uint32_t q) {
            const uint32_t its = rt::ld32(m, q + kBody, 0);
            if (rt::ld16(m, q + kKind, 0) == 1 && its && rt::ld16(m, its + kHealth, 0) > most) rt::st16(m, its + kHealth, uint16_t(most), 0);
        });
    if (who && body) {
        const bool beaten = !rt::ld16(m, body + kHealth, 0) && rt::ld16(m, body + kFullHealth, 0);
        if (beaten && !g.beaten_now) ++s.defeats, say("Cooper is beaten in %s after %.1f s: %s", s.name.c_str(), double(s.seconds), kept(m, body).c_str());
        g.beaten_now = beaten;
        static const char* const wish = std::getenv("QILIN_PLAY_HEALTH");
        const uint32_t health = rt::ld16(m, body + kHealth, 0);
        if (health < g.health) s.lost += g.health - health;
        g.health = health;
        const int first = wish ? std::atoi(wish) : 0;
        if (first > 0 && free && health && rt::ld32(m, kRoulette, 0) != 1 && !std::exchange(g.set_health, true))
            rt::st16(m, body + kHealth, uint16_t(first), 0), g.health = uint32_t(first);
        if (!beaten && !(wish && (first > 0 || std::string_view(wish) == "own")) && !(rt::ld32(m, kChallengeState, 0) == 3 && rules(m).lasts))
            rt::st16(m, body + kHealth, rt::ld16(m, body + kFullHealth, 0), 0), g.health = rt::ld16(m, body + kFullHealth, 0);
        if (rt::ld32(m, kLoaderState, 0) == 1) watch(m, who, step);  // (else they are forgotten above, and each frame's counted as new)
    }
    s.beaten = rt::ld32(m, kBeaten, 0);
    s.blows = rt::ld32(m, kBlows, 0) + rt::ld32(m, kBlowsToo, 0);
    if (contest_frame(m, step, free)) return SelfPlay::Over;
    // What is pressed again and again goes by the time, the same at every rate.
    const auto now_and_then = [&](float every, float held) { return std::fmod(s.seconds, every) < held; };
    if (g.button && g.frame - g.button_frame < 3) {  // a button scene
        if (now_and_then(0.133f, 0.066f))
            for (uint32_t k = 0; k < 4; ++k)
                if (g.button >> k & 1) g.pad.analog[k] = 255;
        return SelfPlay::GoesOn;
    }
    if (rt::ld32(m, kPauseMenu, 0)) {  // (Start for a cutscene that was over by then: B goes back)
        if (std::fmod(s.seconds, 1.0f) < 0.1f) g.pad.analog[platform::kPadB] = 255;
        return SelfPlay::GoesOn;
    }
    // (The health roulette is stopped with A.)
    if (!free || rt::ld32(m, kRoulette, 0) == 1) {
        // (A story page takes three presses within a second and one more: story_skip.cpp.)
        if (std::fmod(s.seconds, s.name.ends_with("book") ? 0.25f : 0.67f) < 0.1f) g.pad.analog[platform::kPadA] = 255;
        if (!free) return SelfPlay::GoesOn;
    }
    s.played += step;
    const uint32_t part = rt::ld32(m, kPartNumber, 0);
    s.part = strf("%u.%u%s%s", rt::ld32(m, kPart, 0), part, rt::ld8(m, kPartName, 0) ? " " : "", words(m, kPartName, 80).c_str());
    const uint64_t standing = scene_standing(m);
    if (std::exchange(g.standing, standing) != standing) g.idle = 0, g.tired.clear();
    const Rules r = rules(m);
    if (r.contest && (r.lasts || r.timed)) g.idle = 0;  // (it ends by itself)
    if ((g.idle += step) > kStuckAfter) return SelfPlay::Stuck;

    if ((g.since_look += step) >= 0.15f || (g.path.way.empty() && g.since_look > 0.03f)) g.since_look = 0, next_goal(m, who, r);
    const Point me = place(m, who);
    Goal& goal = g.goal;
    s.goal = strf("%s (%x) at %.0f %.0f %.0f, Cooper at %.0f %.0f %.0f", goal.why, goal.id, double(goal.at[0]), double(goal.at[1]), double(goal.at[2]), double(me[0]), double(me[1]),
                  double(me[2]));
    const float far = across(goal.at, me);
    g.at_goal += step;
    const float most = goal.what == Goal::Do::Break ? (r.smash ? 3.0f : 6.0f) + far / 10 : goal.what == Goal::Do::Take ? 6.0f + far / 10 : goal.what == Goal::Do::Fight ? 20.0f : 25.0f;
    if ((r.contest || r.on) && goal.what == Goal::Do::Walk && far <= goal.near_by && goal.id < 0x80000000 && goal.id > 0x500000) g.tired[goal.id] = s.played + 12;
    if (g.at_goal > most) {
        g.tired[goal.id] = s.played + (goal.what == Goal::Do::Fight ? 1.0f : 20.0f), g.at_goal = 0;
        if (goal.what == Goal::Do::Break) g.looked.push_back(goal.id);
    }
    const uint32_t mind = rt::ld32(m, who + kMind, 0), holds = rt::ld32(m, body + kHolds, 0), usable = mind ? rt::ld32(m, mind + kInReach, 0) : 0;
    // A: what is in reach, if it is wanted or his hands are empty. B lets go of what the rules forbid.
    if (r.bare && holds && now_and_then(0.33f, 0.1f)) g.pad.analog[platform::kPadB] = 255;
    if (((usable && !holds && !r.bare && !r.careful) || (goal.what != Goal::Do::Fight && far < 14)) && now_and_then(0.4f, 0.1f)) g.pad.analog[platform::kPadA] = 255;

    // The way: a cell some steps on.
    Point to = goal.at;
    float gone = 0;
    for (size_t k = 0; k < g.path.way.size(); ++k) {
        gone = across(g.path.way[k], me);
        if (gone > 7) {
            to = g.path.way[k];
            break;
        }
    }
    const bool close = far <= goal.near_by && std::abs(goal.at[1] - me[1]) < 25;
    // (With fight_auto the ghouls are left to it, for a look at that.)
    const bool himself = d3d_config().settings && d3d_config().settings->fight_auto;
    const bool hits = (goal.what == Goal::Do::Fight && far < 14 && !himself) || (goal.what == Goal::Do::Break && far < 16) ||
                      (r.contest && !himself && !r.careful && !r.lasts && goal.what == Goal::Do::Walk && far < 14);  // (ghouls hide in washing machines and the like)
    if (hits && far > 3) push(m, g.pad, 2, goal.at[0] - me[0], goal.at[2] - me[2]);
    else if (hits) push(m, g.pad, 2, std::sin(s.seconds * 3), std::cos(s.seconds * 3));  // (right over it)
    if (!close) push(m, g.pad, 0, to[0] - me[0], to[2] - me[2]);
    // Held up: by something in the way, which is hit, or by a ghoul, which is shaken off.
    if (across(me, g.was) > 1.5f) g.was = me, g.still = 0;
    else if (!close) g.still += step;
    if (g.still > 0.7f && g.slip <= 0) {
        g.slip = 0.9f, g.still = 0;
        if (const uint32_t cell = RoomPath::under(m, to)) g.shunned[cell] += 25;
        const Point ahead{me[0] + (to[0] - me[0]) * 0.5f, me[1], me[2] + (to[2] - me[2]) * 0.5f};
        if (const uint32_t cell = RoomPath::under(m, ahead)) g.shunned[cell] += 25;
    }
    if (g.slip > 0) {
        g.slip -= step;
        const float x = to[0] - me[0], z = to[2] - me[2], turn = std::fmod(s.seconds, 4.0f) < 2 ? 1.0f : -1.0f;
        if (g.slip > 0.45f) {
            if (!himself) push(m, g.pad, 2, x, z);
            const int16_t shake = now_and_then(0.133f, 0.066f) ? int16_t(32767) : int16_t(-32767);
            g.pad.thumbs[0] = shake, g.pad.thumbs[1] = 0;
        } else {
            push(m, g.pad, 0, x * 0.3f - z * turn, z * 0.3f + x * turn);
        }
    }
    if (r.weapons && !holds) g.pad.thumbs[2] = g.pad.thumbs[3] = 0;  // (a blow with bare hands is the end)
    return SelfPlay::GoesOn;
}

// ---- For the player's own arrow (way.cpp)

uint64_t scene_standing(const rt::Mem& m) {
    uint64_t standing = rt::ld32(m, kPartNumber, 0) * 31 + rt::ld32(m, kPart, 0) + uint64_t(rt::ld32(m, kBeaten, 0)) * 1009;
    each(m, kConditions, [&](uint32_t a) { standing = standing * 131 + rt::ld32(m, a, 0) + rt::ld32(m, a + 8, 0); });
    each(m, kDoors, [&](uint32_t d) { standing = standing * 131 + rt::ld16(m, d + 6, 0); });
    return standing;
}

std::optional<std::array<float, 3>> scene_waits_for(const rt::Mem& m, bool stuck) {
    const uint32_t node = rt::ld32(m, kPlayers, 0), who = node ? node - kPlayerNode : 0;
    if (!who || !rt::ld32(m, who + kBody, 0)) return {};
    const Rules r = rules(m);
    if (r.contest) return {};  // (a challenge says what it wants, and is a matter of skill)
    // (goals has each kind sorted by its distance: the first of the best kind.)
    int best = 100;
    std::optional<Point> at;
    // (Rules that only forbid something, or set a time, shut no door: walking out is what they wait for.)
    bool fight = r.on && (r.fight || r.key);
    for (const Goal& goal : goals(m, who, r)) {
        const std::string_view why = goal.why;
        const bool named = why == "a door" || why == "a region" || why == "a thing to take" || why == "a thing to break";
        if (why == "a ghoul that is wanted") fight = true;
        const int rank = why == "the key"                                      ? 0
                         : named && !goal.aside                                ? 1
                         : why == "a weapon" && stuck                          ? 2
                         : why == "a ghoul that is wanted"                     ? 3
                         : why == "what holds the key" && stuck                ? 4
                         : why == "the way out" && !fight                      ? 5
                         : named && stuck                                      ? 6
                                                                               : 100;
        // (What isn't out yet lies at the room's nought.)
        if (rank < best && goal.at != Point{}) best = rank, at = goal.at;
    }
    return at;
}

// ---- For the player's fight_auto (fight_nearest.cpp)

// A blow at `at` would land on `other` too, or first: it is right beside him, or
// about the same way and no farther than a swing goes. What he holds can be
// thrown or fired, and goes on past the one it was meant for.
static bool in_the_way(const Point& me, const Point& at, const Point& other, bool holds) {
    constexpr float kBeside = 5, kSwing = 18, kThrow = 45;
    const float far = across(other, me), to = across(at, me);
    if (far < kBeside) return true;
    const float same_way = ((at[0] - me[0]) * (other[0] - me[0]) + (at[2] - me[2]) * (other[2] - me[2])) / std::max(far * to, 0.01f);
    return (far < kSwing && same_way > 0.5f) || (holds && far < kThrow && same_way > 0.85f);
}

uint32_t ghoul_to_hit(const rt::Mem& m, uint32_t who, float within) {
    const uint32_t body = rt::ld32(m, who + kBody, 0), holds = body ? rt::ld32(m, body + kHolds, 0) : 0;
    const Rules r = rules(m);
    if (!body || r.none || r.careful || r.counted || (r.weapons && !holds) || (r.bare && holds)) return 0;
    const Point me = place(m, who);
    const auto spared = [&](uint32_t q) { return std::ranges::find(r.spared, rt::ld16(m, q + 6, 0)) != r.spared.end(); };
    std::vector<Point> not_these;
    if (!r.spared.empty())
        each_node(m, kActors, kNode, [&](uint32_t q) {
            if (rt::ld16(m, q + kKind, 0) == 1 && alive(m, q) && drawn(m, q) && spared(q)) not_these.push_back(place(m, q));
        });
    uint32_t nearest = 0;
    each_node(m, kActors, kNode, [&](uint32_t q) {
        if (rt::ld16(m, q + kKind, 0) != 1 || !alive(m, q) || !drawn(m, q) || spared(q)) return;
        const Point at = place(m, q);
        const float far = across(at, me);
        if (far > within || std::abs(at[1] - me[1]) >= 10 || std::ranges::any_of(not_these, [&](const Point& p) { return in_the_way(me, at, p, holds != 0); })) return;
        nearest = q, within = far;
    });
    return nearest;
}

platform::PadState self_play_presses(platform::PadState s) {
    if (!g.on) return s;
    s.connected = true;
    for (size_t k = 0; k < std::size(s.analog); ++k) s.analog[k] = std::max(s.analog[k], g.pad.analog[k]);
    for (size_t k = 0; k < std::size(s.thumbs); ++k)
        if (g.pad.thumbs[k]) s.thumbs[k] = g.pad.thumbs[k];
    return s;
}

}  // namespace qilin::host
