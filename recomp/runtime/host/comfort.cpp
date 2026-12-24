// The [comfort] settings that change how the game plays: the player's own
// choice of an easier, calmer or quicker game. They run beside the lifted
// originals (rt::before_entry, rt::after_return), which qilin lift hooks from
// game.hpp's kComfortHooks. At their defaults nothing here changes anything.
//
// Four more act where their functions are hooked already: camera_shake on the
// button scenes' jolt (time_world.cpp), hold_to_shake and steady_lights
// (time_ui.cpp), quick_transitions (game_fixes.cpp, loading.cpp).
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "clock.hpp"
#include "host.hpp"
#include "menu_text.hpp"
#include "screen_place.hpp"
#include "settings.hpp"
#include "speech.hpp"
#include "spoken_text.hpp"

namespace qilin::host {
namespace {

float ldf(const rt::Mem& m, uint32_t a) { return std::bit_cast<float>(rt::ld32(m, a, 0)); }
void stf(const rt::Mem& m, uint32_t a, float v) { rt::st32(m, a, std::bit_cast<uint32_t>(v), 0); }

const platform::Settings& chosen() {
    static const platform::Settings defaults;
    const auto* settings = host::d3d_config().settings;
    return settings ? *settings : defaults;
}

// ---- The game's speed

// Nearly everything that moves multiplies the time step by the game's speed at
// 0x4312C4, which the game sets to 1 as a scene starts and never changes. It
// is set at each frame's start: game_speed while the player is in control
// (the scene's mode has its byte at 0x30F144 set and nothing at 0x50E768
// holds the characters, as the Reaper's countdown asks, 0xF2920), no message
// is up and the game isn't paused, a scene is there (0x5493E0) and the game's
// own error dialog isn't (0x4DE9AC); and 1 in the cutscenes (0x4E1C34), whose
// sound goes at its own speed, and for the pause menu's book and the screens
// between scenes, which move by this speed too and leave the scene's mode as
// it was or 0. A cutscene has to be asked for by itself: the walk into a room
// holds nobody, and in 18 rooms the scene's mode is one of play (2) by then.
constexpr uint32_t kFrameStart = 0x33C80, kSpeed = 0x4312C4;
constexpr uint32_t kSceneMode = 0x51248C, kModeInPlay = 0x30F144, kHeld = 0x50E768, kMessage = 0x4EE1EC, kPauseMenu = 0x510CE8;
constexpr uint32_t kLevelOn = 0x5493E0, kErrorDialog = 0x4DE9AC, kCutscene = 0x4E1C34;  // (what each means: docs/runtime.md)
thread_local bool t_slowed = false;

// Whether the player is in control, as above; not whether a cutscene is on.
bool in_play(const rt::Mem& m) {
    return !rt::ld32(m, kHeld, 0) && !rt::ld32(m, kMessage, 0) && !rt::ld32(m, kPauseMenu, 0) && rt::ld8(m, kModeInPlay + rt::ld32(m, kSceneMode, 0), 0);
}

void game_speed(const rt::Mem& m) {
    const uint32_t percent = chosen().game_speed;
    if (percent == 100 && !t_slowed) return;
    t_slowed = percent != 100 && rt::ld32(m, kLevelOn, 0) && !rt::ld32(m, kErrorDialog, 0) && rt::ld32(m, kCutscene, 0) == ~0u && in_play(m);
    stf(m, kSpeed, t_slowed ? float(percent) / 100 : 1.0f);
}

// ---- The camera

// 0x49260 adds each shake to the camera through 0x49650, whose argument is how
// far this one moves or turns it now, and which nothing reads after.
constexpr uint32_t kShake = 0x49650;

// 0x13DD00 returns in xmm0 how far the triggers turn the camera in this frame
// (its one caller, 0x78840, makes the turn from it).
constexpr uint32_t kTurn = 0x13DD00;

// 0x783A0 works out how far from Cooper the camera has to be for them to fill
// the part of the picture's height the scene asks for (0x434010, in percent;
// scripts set 25 to 60), into the float its one argument points at; it
// returns 0, with nothing written, when the two are in one place. Its one
// caller, 0x78840, then keeps the camera inside the room.
constexpr uint32_t kDistance = 0x783A0;
thread_local uint32_t t_distance = 0;  // where it goes

// 0x784B0 returns in xmm0 how far the camera swings round behind Cooper as
// they walk (radians, a target the camera moves to by time), 0 in the scenes
// that don't ask for it. Its one caller is 0x78840 too.
constexpr uint32_t kSwing = 0x784B0;

// 0x78840 puts the camera the scene's height above Cooper (0x434014: scripts
// set 7 to 35), and then under the room's ceiling. It reads the height once.
constexpr uint32_t kAim = 0x78840, kHeight = 0x434014;
thread_local uint32_t t_height = 0;
thread_local bool t_raised = false;

void aim_begin(const rt::Mem& m) {
    t_raised = chosen().camera_height != 100;
    if (!t_raised) return;
    t_height = rt::ld32(m, kHeight, 0);
    stf(m, kHeight, std::bit_cast<float>(t_height) * float(chosen().camera_height) / 100);
}

// The mouse turns the camera itself (mouse_camera). The triggers only move the
// place the camera is on its way to, which it reaches a quarter of a second
// later. 0x78840 works that place out from where the camera is now (its
// arguments: the camera's controller, its actor, the room, a pointer to a copy
// of its place, two places to write to, Cooper's actor); the copy is turned round
// Cooper before that, and so is the place of the actor's body (+0x18), which
// the frame's move is added to. 0x72CB0 then goes from the actor's own place,
// the last frame's, to that one, as after any move, and keeps out of the walls.
// At +0xAC of the controller is whether the game brings the camera round by
// itself, which a press of a trigger ends too, with +0xB0 set (0x78170).
constexpr uint32_t kBringsRound = 0xAC, kTurnedByHand = 0xB0, kReversed = 0x5122D8, kBodyOf = 0x95C;
constexpr auto kHandsOff = std::chrono::milliseconds(1500);  // for how long after a move it doesn't
thread_local std::optional<clock::Clock::time_point> t_by_mouse;
std::atomic<bool> g_by_keys{true};

void mouse_turn(const rt::Context& c, const rt::Mem& m) {
    if (!mouse_turns_camera(chosen())) return;
    float turn = take_mouse_turn() / 57.2957795f;
    if (!player_view(c).in_play || photo_mode_on()) return;
    const auto given = [&](uint32_t n) { return rt::ld32(m, c.esp + 4 * n, 0); };
    const uint32_t mind = given(1), camera = given(2), copy = given(4), who = given(7), body = camera ? rt::ld32(m, camera + kBodyOf, 0) : 0;
    if (!mind || !body || !copy || !who) return;
    const auto now = clock::now();
    if (turn != 0) t_by_mouse = now;
    if (!t_by_mouse || now - *t_by_mouse > kHandsOff) return;
    rt::st32(m, mind + kBringsRound, 0, 0), rt::st32(m, mind + kTurnedByHand, 1, 0);
    if (turn == 0) return;
    if (rt::ld32(m, kReversed, 0)) turn = -turn;  // ("Reverse Controls!")
    const float s = std::sin(turn), o = std::cos(turn), x0 = ldf(m, who + 8), z0 = ldf(m, who + 0x10);
    for (const uint32_t at : {body + 0x18, copy}) {
        const float x = ldf(m, at) - x0, z = ldf(m, at + 8) - z0;
        stf(m, at, x0 + x * o - z * s), stf(m, at + 8, z0 + z * o + x * s);
    }
}

// ---- Health

// 0x130710 shows the player's health, each frame of play: it is up for the
// seconds at 0x433C14, set to 2 when it changes or is low (as 0x84E03 does
// every frame of a button scene).
constexpr uint32_t kHealthShown = 0x130710, kHealthTime = 0x433C14;
// What the HUD shows waits in a list (0x1221B0 adds to it, its length is at
// 0x511A10) for the next frame, which draws it before its own HUD (0x122230):
// a message's first frame has the room's last heart over its page. The game's
// own for the seconds the heart shows; kept on the screen it would be so at
// every message.
constexpr uint32_t kHudWaiting = 0x511A10;

// 0x21120 takes the damage in eax off the health of esi (its actor at +8) and
// returns it. The player is an actor of kind 2 at +0xCDC, or one with +0x93C
// set, as the original tells. 0x22010 calls it with the whole health, to kill:
// that one is left alone.
// What is under a whole point is kept for the next hit: a quarter of four hits
// of 1 is 1. Until then a hit still is one, for the game and for a rule of the
// room's that forbids them: it takes 1, which is given back as the call ends.
// The other kinds, set from the actor's data: 1 a ghoul (the bosses too), 4 a
// friend, 5 the Grim Reaper, 6 a prisoner.
constexpr uint32_t kDamage = 0x21120, kKillReturns = 0x22089, kKind = 0xCDC, kPlays = 0x93C, kHealth = 0x94;
thread_local uint32_t t_owed = 0;       // hundredths of a point
thread_local uint32_t t_unharmed = 0;   // whose health is given back,
thread_local uint16_t t_health = 0;     // ... and what it was

bool player(const rt::Mem& m, uint32_t actor) { return rt::ld16(m, actor + kKind, 0) == 2 || rt::ld32(m, actor + kPlays, 0); }

void damage(rt::Context& c, const rt::Mem& m) {
    t_unharmed = 0;
    const uint32_t taken = damage_share(m, chosen()), dealt = chosen().damage_dealt;
    if ((taken >= 100 && dealt <= 100) || int32_t(c.eax) <= 0 || rt::ld32(m, c.esp, 0) == kKillReturns) return;
    const uint32_t actor = rt::ld32(m, c.esi + 8, 0);
    if (!player(m, actor)) {
        if (rt::ld16(m, actor + kKind, 0) != 1) return;
        c.eax = uint32_t((uint64_t(c.eax) * std::max(dealt, 100u) + 99) / 100);
        return;
    }
    if (taken >= 100) return;
    const uint64_t takes = uint64_t(c.eax) * taken + t_owed;
    t_owed = uint32_t(takes % 100);
    c.eax = uint32_t(takes / 100);
    if (c.eax) return;
    c.eax = 1, t_unharmed = c.esi, t_health = rt::ld16(m, c.esi + kHealth, 0);
}
void damage_end(const rt::Mem& m) {
    if (const uint32_t body = std::exchange(t_unharmed, 0)) rt::st16(m, body + kHealth, t_health, 0);
}

// Two others take the player's health without that function. 0x8BE60 (eax: the
// hold) takes 1 now and then from the one a ghoul holds (+0x20 of it, an
// actor), and beats him at 0; 0x23740 (ebx: the health) the damage a button
// scene says as it ends (+8 of what [esp + 4] points to). Where less than a
// point is due the health is one higher during the call.
constexpr uint32_t kDrain = 0x8BE60, kSceneDamage = 0x23740;
struct Drained {
    uint32_t body = 0;
    uint16_t health = 0;
    bool due = false;
    uint32_t taken = 100;  // (as it began: a defeat in the call changes it)
};
thread_local Drained t_drained;
struct Said {
    uint32_t at = 0, damage = 0;
};
thread_local Said t_said;

void drain_begin(const rt::Mem& m, uint32_t hold) {
    t_drained = {};
    const uint32_t held = rt::ld32(m, hold + 0x20, 0), taken = damage_share(m, chosen());
    if (taken >= 100 || !held || !player(m, held)) return;
    const uint32_t body = rt::ld32(m, held + kBodyOf, 0);
    const uint16_t health = rt::ld16(m, body + kHealth, 0);
    if (!health) return;
    t_drained = {body, health, t_owed + taken >= 100, taken};
    if (!t_drained.due) rt::st16(m, body + kHealth, uint16_t(health + 1), 0);
}
void drain_end(const rt::Mem& m) {
    const Drained was = std::exchange(t_drained, {});
    if (!was.body) return;
    const uint32_t given = was.health + (was.due ? 0u : 1u);
    if (rt::ld16(m, was.body + kHealth, 0) >= given) return rt::st16(m, was.body + kHealth, was.health, 0);  // nothing was taken in this call
    t_owed = t_owed + was.taken - (was.due ? 100u : 0u);
}

void scene_damage_begin(const rt::Mem& m, uint32_t body, uint32_t said) {
    t_said = {};
    const uint32_t damage = rt::ld32(m, said + 8, 0), taken = damage_share(m, chosen());
    const uint16_t health = rt::ld16(m, body + kHealth, 0);
    if (taken >= 100 || int32_t(damage) <= 0 || !health || !player(m, rt::ld32(m, body + 8, 0))) return;
    const uint64_t takes = uint64_t(damage) * taken + t_owed;
    const auto points = uint32_t(takes / 100);
    t_owed = uint32_t(takes % 100);
    t_said = {said, damage};
    rt::st32(m, said + 8, std::max(points, 1u), 0);
    if (!points) rt::st16(m, body + kHealth, uint16_t(health + 1), 0);
}
void scene_damage_end(const rt::Mem& m) {
    if (const Said was = std::exchange(t_said, {}); was.at) rt::st32(m, was.at + 8, was.damage, 0);
}

// ---- The Grim Reaper's countdown

// A room's rules are checked once a frame, each by its own function, told the
// rule. 0xCFE50 has the time limits (15 to 90 seconds, in sixteen rooms of
// chapters 2 and 3): it takes the frame's step off the seconds at +0x18, when
// the player is in control, and returns 2, or 3 once none are left, for which
// the rule is broken and the Reaper comes. 0xF2920 does so with chapter 5's
// clock, the seconds at 0x506C60, whose end its caller sees by itself. What
// they took is made less. (The rooms where one has to last some time, 0xCFEE0,
// are left alone.)
constexpr uint32_t kReaper = 0xF2920, kReaperTime = 0x506C60, kTimeLimit = 0xCFE50, kLimitLeft = 0x18;
struct Countdown {
    uint32_t at = 0;
    float left = 0;
};
thread_local Countdown t_countdown;

void countdown_begin(const rt::Mem& m, uint32_t at) { t_countdown = {at, ldf(m, at)}; }

// Whether there is time left.
bool countdown_end(const rt::Mem& m) {
    const uint32_t percent = chosen().reaper_time;
    float now = ldf(m, t_countdown.at);
    if (percent > 100 && now < t_countdown.left) {
        now = t_countdown.left - (t_countdown.left - now) * 100 / float(percent);
        stf(m, t_countdown.at, now);
    }
    return now > 0;
}

// ---- Messages

// 0x584D0 moves a message on to the state it is given. State 2, shown, lasts
// the seconds it puts at 0x4EE1F0, unless the message waits for a button.
constexpr uint32_t kNextState = 0x584D0, kMessageTime = 0x4EE1F0;
thread_local std::vector<bool> t_opens;  // of the calls under way: whether it goes on to state 2 from another

void message_end(const rt::Mem& m) {
    if (t_opens.empty()) return;
    const bool opens = t_opens.back();
    t_opens.pop_back();
    if (opens && chosen().message_time > 100 && rt::ld32(m, kMessage, 0) == 2)
        stf(m, kMessageTime, ldf(m, kMessageTime) * float(chosen().message_time) / 100);
}

// It fades in and out, in states 1 and 3, for the 0.3 s it puts there. With
// quick_transitions two more steps than the game's own are taken off at each
// frame; the last bit is left to the game, which acts when it runs out.
constexpr uint32_t kTimeStep = 0x5096C0, kStandstill = 0x4312DC;

void quick_message(const rt::Mem& m) {
    if (!chosen().quick_transitions) return;
    const uint32_t state = rt::ld32(m, kMessage, 0);
    const float left = ldf(m, kMessageTime), step = ldf(m, kTimeStep);
    if ((state == 1 || state == 3) && left > 0.001f && step > 0 && !(ldf(m, kStandstill) > 0)) stf(m, kMessageTime, std::max(left - 2 * step, 0.001f));
}

// A room that opens shows its name and what is to be done there, as icons that
// fly to their places. Once all are there (0xD1260) the game counts one more
// second down at 0x506534 with nothing left to come, and only then opens its
// message or lets the player go (0xD12E0). With quick_transitions a frame that
// counted has twice as much again taken off; what is left at the end is the
// game's, as above.
constexpr uint32_t kIconsTime = 0x506534;
thread_local float t_icons = 0;  // as the last frame left it

void quick_icons(const rt::Mem& m) {
    const float left = ldf(m, kIconsTime), before = std::exchange(t_icons, left);
    if (!chosen().quick_transitions || !(left > 0.001f) || !(left < before)) return;
    t_icons = std::max(left - 2 * (before - left), 0.001f);
    stf(m, kIconsTime, t_icons);
}

// The text of the page that opens (state 1, set by the same function once it
// has worked out the page) is from the address at 0x4EE208 up to the one at
// 0x4EE20C, in one of the eight texts of 0x1002 bytes at 0x4E61D0. The
// numbers its {tags} stand for are where 0x58AE0's table has them read.
constexpr uint32_t kPageStart = 0x4EE208, kPageEnd = 0x4EE20C, kTexts = 0x4E61D0, kTextsEnd = kTexts + 8 * 0x1002;
constexpr uint32_t kMedals = 0x4E17DC, kFinal = 0x4E18F0, kBest = 0x4E18F8, kBestOf = 0x506578;
thread_local std::vector<bool> t_new_page;  // of the calls under way: whether it goes on to state 1 from another

std::string tag_words(const rt::Mem& m, std::string_view tag, uint32_t language) {
    static constexpr std::pair<std::string_view, const char*> kSpeakers[] = {
        {"boy", "Cooper"}, {"girl", "Amber"}, {"butler", "Crivens"}, {"groundskeeper", "Fiddlesworth"},
        {"housekeeper", "Babs"}, {"krackpot", "Dr. Krackpot"}, {"baron", "Baron"}, {"mrribs", "Mr. Ribs"}};
    for (const auto& [name, who] : kSpeakers)
        if (tag == name) return std::string(ui::translated(ui::menu_lang(0, language), who)) + ":";
    static constexpr std::string_view kMedal[] = {"bronze", "silver", "gold", "platinum"};
    static constexpr const char* kMedalWords[] = {"Bronze medal", "Silver medal", "Gold medal", "Platinum medal"};
    for (uint32_t k = 0; k < 4; ++k) {
        if (!tag.starts_with(kMedal[k])) continue;
        const std::string_view what = tag.substr(kMedal[k].size());
        if (what == "trophy") return ui::translated(ui::menu_lang(0, language), kMedalWords[k]);
        if (what == "req") return std::to_string(rt::ld32(m, kMedals + 4 * k, 0));
        if (what == "time") return spoken_time(rt::ld32(m, kMedals + 4 * k, 0));
    }
    if (tag == "finalscore") return std::to_string(rt::ld32(m, kFinal, 0));
    if (tag == "finaltime") return spoken_time(rt::ld32(m, kFinal, 0));
    if (tag == "highscore" || tag == "hightime") {
        const uint32_t of = rt::ld32(m, kBestOf, 0);
        const uint32_t best = of < 64 ? rt::ld32(m, kBest + 4 * of, 0) : ~0u;
        if (int32_t(best) >= 0) return tag == "hightime" ? spoken_time(best) : std::to_string(best);
    }
    return {};
}

// Kept for the menu's list of the last ones: a message of several pages is
// one line for each.
constexpr size_t kMessagesKept = 12;
thread_local std::vector<std::string> t_messages;

void read_page(const rt::Mem& m) {
    if (t_new_page.empty()) return;
    const bool opens = t_new_page.back();
    t_new_page.pop_back();
    if (!opens || rt::ld32(m, kMessage, 0) != 1) return;
    const uint32_t from = rt::ld32(m, kPageStart, 0), to = rt::ld32(m, kPageEnd, 0);
    if (from < kTexts || to > kTextsEnd || from >= to || (from | to) % 2) return;
    std::u16string text;
    for (uint32_t a = from; a < to; a += 2) {
        const auto letter = char16_t(rt::ld16(m, a, 0));
        if (!letter) break;
        text += letter;
    }
    const uint32_t language = chosen().language;
    const std::string words = spoken_message(text, [&](std::string_view tag) { return tag_words(m, tag, language); });
    if (words.empty()) return;
    std::erase(t_messages, words);  // (one shown again is the newest, once)
    t_messages.insert(t_messages.begin(), words);
    if (t_messages.size() > kMessagesKept) t_messages.pop_back();
    if (chosen().read_messages) platform::say(words, platform::Say::Now, language, chosen().reading_speed);
}

// ---- Cutscenes

// A cutscene that starts (0x1274B0) lets Start skip it, by way of its own
// ending, unless this is the story's first time through, which it asks 0xF2BB0.
constexpr uint32_t kFirstTime = 0xF2BB0;

// ---- The scenes where buttons are pressed in time

// 0x84960 updates one ([esp + 4]): at +0x34 its state, 5 and 6 while buttons
// are awaited; at +0x208 the beats left, one fewer when the seconds at +0xA8
// have run out, which are then set for the next beat. With none left the
// scene fails (state 10), or, with bit 0x8000 of the flags at 0x50EA9C set, as
// scripts do for scenes that can't be failed, ends as one that went well (8).
// The bit is set for the one call in which that may happen.
constexpr uint32_t kButtons = 0x84960, kState = 0x34, kBeats = 0x208, kBeatTime = 0xA8;
constexpr uint32_t kFlags = 0x50EA9C, kCantFail = 0x8000;
thread_local bool t_cant_fail = false;
struct Beat {
    uint32_t scene = 0, beats = 0;
};
thread_local Beat t_beat;
thread_local uint32_t t_scene = 0;  // for device_script.cpp's log

bool awaits(const rt::Mem& m, uint32_t scene) {
    const uint32_t state = rt::ld32(m, scene + kState, 0);
    return state == 5 || state == 6;
}

void buttons_begin(const rt::Mem& m, uint32_t scene) {
    t_beat = {};
    t_cant_fail = !chosen().button_fail && awaits(m, scene) && int32_t(rt::ld32(m, scene + kBeats, 0)) <= 0 &&
                  !(rt::ld32(m, kFlags, 0) & kCantFail);
    if (t_cant_fail) rt::st32(m, kFlags, rt::ld32(m, kFlags, 0) | kCantFail, 0);
    if (chosen().button_time > 100 && awaits(m, scene)) t_beat = {scene, rt::ld32(m, scene + kBeats, 0)};
}

void buttons_end(const rt::Mem& m) {
    if (std::exchange(t_cant_fail, false)) rt::st32(m, kFlags, rt::ld32(m, kFlags, 0) & ~kCantFail, 0);
    const Beat was = std::exchange(t_beat, {});
    if (!was.scene || !awaits(m, was.scene) || rt::ld32(m, was.scene + kBeats, 0) == was.beats) return;
    stf(m, was.scene + kBeatTime, ldf(m, was.scene + kBeatTime) * float(chosen().button_time) / 100);
}

// 0x86A40 tells whether the right button is pressed, 0x86B30 whether a wrong
// one is (which locks the right one out for a second). With 0x5122F0 set (the
// Shocker Blocker power-up is on), the first presses the button itself
// every 0.2 to 0.4 s, and the second always says no.
constexpr uint32_t kRight = 0x86A40, kWrong = 0x86B30, kPresses = 0x5122F0;
thread_local uint32_t t_presses = 0;
thread_local bool t_pressing = false;

// ---- The red flash of a scare

// 0x3DF40 starts the effect whose name is in eax ([esp + 4] whose it is), and
// returns 0 for a name the level hasn't loaded, or none. A scare (0x13B270)
// fills the screen with this one; animations can ask for it by name too.
constexpr uint32_t kEffect = 0x3DF40;
constexpr std::string_view kRedFlash = "aid_objparams_ghoulies_fx_solidredflash";

bool red_flash(const rt::Mem& m, uint32_t name) {
    if (!name) return false;
    for (const char letter : kRedFlash)
        if (rt::ld8(m, name++, 0) != uint8_t(letter)) return false;
    return !rt::ld8(m, name, 0);
}

// ---- What is drawn over the picture

// 0x132290 draws the health, the score, the countdowns and the rest, once a
// frame, and nothing with bit 4 of the flags set, as scripts can. The bit is
// set for that call alone: what updates them runs on. But the health
// roulette (0x433BE8: not 0 while it goes) counts only if it was drawn
// (0x130420 sets 0x433C6C), and its number is the player's to stop: all is
// drawn until it's done.
constexpr uint32_t kDrawHud = 0x132290, kHudOff = 4, kRoulette = 0x433BE8;

// Marks over the ghouls (mark_ghouls), worked out where the game draws its
// own things over the picture, and for as long as it would: a scene there
// (0x5493E0), no message up, no cutscene (0x4E1C34 is -1), no error dialog
// (0x4DE9AC) and not hidden by a script; nor before the player is in
// control (in_play): a room's opening shot isn't a cutscene to the game, and
// the marks stood over it, where the ghouls would be; nor over the pause
// menu's page. The actors are a list from
// 0x511B38, each one's node 0x934 into it with the next at +4. Of an actor:
// +0x197 not 0, not drawn; +0x124 its places in the eight lists of what is
// drawn (0xC bytes each), all 0 while it is out of the picture: 0x3CAE0 puts it
// in them, 0x3CBB0 takes it out, 0x3CCB0 asks. The Farmyard's giant hands lie
// in wait so, and a mark would give them away. +0x95C its body, with its
// health (+0x94, of +0x96 at most) and its height (+0x34 of the data at +8,
// times +0x884). Its place is where 0x412A0 has it: at +8, or, held by
// something, that point of its own at 0x50DD80 by the matrix at +0x2AC.
constexpr uint32_t kActors = 0x511B38, kNode = 0x934;
constexpr uint32_t kHidden = 0x197, kDrawPlaces = 0x124, kDrawLists = 8, kBody = 0x95C, kHeldPoint = 0x50DD80;
// Where that is in the picture: screen_place.hpp.
constexpr uint32_t kCamera = 0x5077A8;
thread_local std::vector<GhoulMark> t_marks;

using Point = std::array<float, 3>;

bool drawn(const rt::Mem& m, uint32_t actor) {
    if (rt::ld8(m, actor + kHidden, 0)) return false;
    for (uint32_t k = 0; k < kDrawLists; ++k)
        if (rt::ld32(m, actor + kDrawPlaces + 0xC * k, 0)) return true;
    return false;
}

Point actor_place(const rt::Mem& m, uint32_t actor) {
    const uint32_t holder = rt::ld32(m, actor + 0x88, 0), joint = rt::ld32(m, actor + 0x918, 0);
    if (!holder || (!rt::ld32(m, holder + 8, 0) && !(joint && rt::ld32(m, joint, 0))))
        return {ldf(m, actor + 8), ldf(m, actor + 0xC), ldf(m, actor + 0x10)};
    const Point p{ldf(m, kHeldPoint), ldf(m, kHeldPoint + 4), ldf(m, kHeldPoint + 8)};
    Point at{};
    for (uint32_t k = 0; k < 3; ++k) {
        const uint32_t row = actor + 0x2AC + 0x10 * k;
        at[k] = ldf(m, row) * p[0] + ldf(m, row + 4) * p[1] + ldf(m, row + 8) * p[2] + ldf(m, row + 12);
    }
    return at;
}

bool marks_wanted(const rt::Mem& m) {
    return !photo_mode_on() && rt::ld32(m, kLevelOn, 0) && in_play(m) && rt::ld32(m, kCutscene, 0) == ~0u && !rt::ld32(m, kErrorDialog, 0) &&
           !(rt::ld32(m, kFlags, 0) & kHudOff);
}

void mark_ghouls(const rt::Mem& m, bool wanted) {
    using Health = platform::Settings::GhoulHealth;
    const Health bars = chosen().ghoul_health;
    const bool arrows = chosen().mark_ghouls;
    t_marks.clear();
    if (!wanted || (!arrows && bars == Health::Off)) return;
    const ScreenPlaces places(m);
    if (!places.known()) return;
    // (No level has near so many actors: a list that ran in a ring would end.)
    uint32_t left = 256;
    for (uint32_t node = rt::ld32(m, kActors, 0); node && left; node = rt::ld32(m, node + 4, 0), --left) {
        const uint32_t actor = node - kNode, kind = rt::ld16(m, actor + kKind, 0), body = rt::ld32(m, actor + kBody, 0);
        if ((kind != 1 && kind != 5) || rt::ld32(m, actor + kPlays, 0) || !body || !drawn(m, actor)) continue;
        const uint32_t health = rt::ld16(m, body + kHealth, 0), whole = rt::ld16(m, body + 0x96, 0);
        if (!health && whole) continue;  // beaten
        const bool bar = kind == 1 && whole && (bars == Health::Always || (bars == Health::Hurt && health < whole));
        if (!arrows && !bar) continue;
        Point at = actor_place(m, actor);
        if (const uint32_t data = rt::ld32(m, body + 8, 0)) at[1] += ldf(m, data + 0x34) * ldf(m, body + 0x884);
        const auto [x, y, ahead] = places.of(at);
        if (ahead && x >= 0 && x <= 1 && y >= -0.25f && y <= 1)
            t_marks.push_back({x, std::max(y, 0.0f), kind == 5, arrows, bar ? std::min(float(health) / float(whole), 1.0f) : -1.0f});
    }
}
thread_local bool t_hud_hidden = false;

void hud_begin(const rt::Mem& m) {
    const bool wanted = (chosen().mark_ghouls || chosen().ghoul_health != platform::Settings::GhoulHealth::Off || chosen().room_rules || chosen().show_book || chosen().show_way != platform::Settings::ShowWay::Off) && marks_wanted(m);
    mark_ghouls(m, wanted);
    way_frame(m, chosen(), wanted);
    book_frame(m, wanted && chosen().show_book);
    rules_frame(m, wanted && chosen().room_rules);
    const uint32_t flags = rt::ld32(m, kFlags, 0);
    // (The bit leaves the player themselves undrawn too, 0x28050: so only while the HUD is drawn, in photo mode as well.)
    t_hud_hidden = !(flags & kHudOff) && (photo_mode_on() || (!chosen().show_hud && !rt::ld32(m, kRoulette, 0)));
    if (t_hud_hidden) rt::st32(m, kFlags, flags | kHudOff, 0);
}

// (Reached whenever the bit was set here: the function's one jump into
// another is taken with it clear.)
void hud_end(const rt::Mem& m) {
    if (std::exchange(t_hud_hidden, false)) rt::st32(m, kFlags, rt::ld32(m, kFlags, 0) & ~kHudOff, 0);
}

}  // namespace

PlayerView player_view(const rt::Context& c) {
    PlayerView v;
    if (japan_layout()) return v;
    const rt::Mem m{c.mem, c.mem_size};
    v.in_room = rt::ld32(m, kLevelOn, 0) && !rt::ld32(m, kPauseMenu, 0);
    v.goes_on = v.in_room && !rt::ld32(m, kErrorDialog, 0);
    v.in_play = v.goes_on && in_play(m) && rt::ld32(m, kCutscene, 0) == ~0u;
    if (const uint32_t camera = rt::ld32(m, kCamera, 0))  // (the view matrix' third row: what is behind the camera)
        v.turned = std::atan2(ldf(m, camera + 0x88), -ldf(m, camera + 0x90)) * 57.2957795f;
    return v;
}

// The scene is one of the game's own menus: the saves, the book's pages of
// chapters, challenges and extras, the gallery (gameselect_…), or the final
// score. The loader has its script's name (0x510E58), and to the game it is a
// scene as any other: 0x5493E0 is 1 in it, and there is no cutscene.
static bool menu_scene(const rt::Mem& m) {
    constexpr uint32_t kLoader = 0x510E58, kLoaderState = 0x510F5C, kNameSize = 0x80;
    if (!script_there(rt::ld32(m, kLoaderState, 0))) return false;
    std::string name;
    for (uint32_t k = 0; k < kNameSize; ++k) {
        const char letter = char(rt::ld8(m, kLoader + k, 0));
        if (!letter) break;
        name += letter;
    }
    return name.find("_gameselect_") != std::string::npos || name.find("_finalscore_") != std::string::npos;
}

bool game_menu_up(const rt::Mem& m) {
    if (japan_layout()) return false;
    // (6: a challenge is over, "Restart Challenge" and "Back to Menu" stand over the room: 0x4A4D0. A scene's start sets 1.)
    constexpr uint32_t kChallengeState = 0x4E17C8, kChallengeMenu = 6;
    return rt::ld32(m, kPauseMenu, 0) || rt::ld32(m, kMessage, 0) || rt::ld32(m, kErrorDialog, 0) || rt::ld32(m, kChallengeState, 0) == kChallengeMenu ||
           ((!rt::ld32(m, kLevelOn, 0) || menu_scene(m)) && rt::ld32(m, kCutscene, 0) == ~0u);
}

const std::vector<std::string>& last_messages() { return t_messages; }

// (States 1 to 3: it comes, is there, and goes.)
std::string message_shown(const rt::Mem& m) {
    if (japan_layout() || t_messages.empty()) return {};
    const uint32_t state = rt::ld32(m, kMessage, 0);
    return state >= 1 && state <= 3 ? t_messages.front() : std::string();
}

// A message (0x4EE1EC: its state) has a frame (0x4EE22C) with a camera of its
// own, "dialog" (0x4EE230). 0x584D0 makes that the picture's camera (0x4E16A0),
// and the room isn't drawn while it is; or, where the message (0x4EE1E0 of the
// eight at 0x4E61D0, 0x1002 bytes each) has its last word set, the room is
// drawn and 0x58150 clears it all away, colour and depth, before the frame.
bool message_page_up(const rt::Mem& m) {
    constexpr uint32_t kFrame = 0x4EE22C, kDialog = 0x4EE230, kPictureCamera = 0x4E16A0;
    constexpr uint32_t kNow = 0x4EE1E0, kWiped = 0x4E71D0, kSize = 0x1002, kCount = 8;
    if (japan_layout() || !rt::ld32(m, kMessage, 0) || !rt::ld32(m, kFrame, 0)) return false;
    const uint32_t now = rt::ld32(m, kNow, 0);
    return rt::ld32(m, kPictureCamera, 0) == kDialog || (now < kCount && rt::ld8(m, kWiped + kSize * now, 0));
}

// The game counts the defeats in a part of the story at 0x506C8C (0x12AD2B),
// for its own help: as a script is asked for (0x11EB30) the count begins anew,
// but where a defeat asked for the same one again (0x430D94). What the challenges
// (0x4E17C8: 1 without one) give is won without this.
uint32_t damage_share(const rt::Mem& m, const platform::Settings& s) {
    constexpr uint32_t kDefeats = 0x506C8C, kChallengeState = 0x4E17C8, kMostHelp = 75;
    if (!s.defeat_help || japan_layout() || rt::ld32(m, kChallengeState, 0) > 1) return s.damage_taken;
    const uint32_t less = std::min(s.defeat_help * std::min(rt::ld32(m, kDefeats, 0), 100u), kMostHelp);
    return (s.damage_taken * (100 - less) + 99) / 100;
}

std::vector<GhoulMark> take_ghoul_marks() { return std::exchange(t_marks, {}); }

// The hooks are in the USA's layout only (Europe's is the same), as
// game_fixes.cpp's are.
bool comfort_begin(rt::Context& c, uint32_t fn) {
    const rt::Mem m{c.mem, c.mem_size};
    switch (fn) {
        case kFrameStart: game_speed(m), quick_message(m), quick_icons(m); return false;  // time_actors.cpp's too
        case kShake:
            if (chosen().camera_shake < 100) stf(m, c.esp + 4, ldf(m, c.esp + 4) * float(chosen().camera_shake) / 100);
            return true;
        case kHealthShown: if (chosen().show_health) stf(m, kHealthTime, 2.0f); return true;
        case kDamage: damage(c, m); return true;
        case kDrain: drain_begin(m, c.eax); return true;
        case kSceneDamage: scene_damage_begin(m, c.ebx, rt::ld32(m, c.esp + 4, 0)); return true;
        case kReaper: countdown_begin(m, kReaperTime); return true;
        case kTimeLimit: countdown_begin(m, rt::ld32(m, c.esp + 4, 0) + kLimitLeft); return true;
        case kNextState: {
            const uint32_t to = rt::ld32(m, c.esp + 4, 0), from = rt::ld32(m, kMessage, 0);
            t_opens.push_back(to == 2 && from != 2);
            t_new_page.push_back(to == 1 && from != 1);
            if (to == 1 && !from && chosen().show_health) rt::st32(m, kHudWaiting, 0, 0);
            return true;
        }
        case kButtons: t_scene = rt::ld32(m, c.esp + 4, 0), buttons_begin(m, t_scene), self_play_buttons(m, rt::ld32(m, c.esp + 4, 0)), goals_buttons_begin(rt::ld32(m, c.esp + 4, 0)), fast_scene_buttons(); return true;
        case kRight:
            t_pressing = chosen().button_auto;
            if (!t_pressing) return true;
            t_presses = rt::ld32(m, kPresses, 0);
            rt::st32(m, kPresses, 1, 0);
            return true;
        case kEffect: if (!chosen().scare_flash && red_flash(m, c.eax)) c.eax = 0; return true;
        case kDrawHud: hud_begin(m); return true;
        case kDistance: t_distance = rt::ld32(m, c.esp + 4, 0); return true;
        case kAim: aim_begin(m), mouse_turn(c, m), camera_round_begin(m, rt::ld32(m, c.esp + 4, 0)); return true;
        case kTurn: case kSwing: case kFirstTime: case kWrong: return true;
        default: return false;
    }
}

void comfort_by_keys(bool keys) { g_by_keys = keys; }

bool comfort_end(rt::Context& c, uint32_t fn) {
    const rt::Mem m{c.mem, c.mem_size};
    switch (fn) {
        case kTurn:
            if (chosen().camera_turn_speed != 100)
                c.xmm[0].u[0] = std::bit_cast<uint32_t>(std::bit_cast<float>(c.xmm[0].u[0]) * float(chosen().camera_turn_speed) / 100);
            return true;
        case kSwing:
            if (g_by_keys && mouse_turns_camera(chosen())) c.xmm[0].u[0] = 0;  // (the player's to turn; a controller has no mouse)
            else if (chosen().camera_follow < 100)
                c.xmm[0].u[0] = std::bit_cast<uint32_t>(std::bit_cast<float>(c.xmm[0].u[0]) * float(chosen().camera_follow) / 100);
            return true;
        case kDistance:
            if (c.eax && chosen().camera_distance != 100) stf(m, t_distance, ldf(m, t_distance) * float(chosen().camera_distance) / 100);
            return true;
        case kAim:
            if (std::exchange(t_raised, false)) rt::st32(m, kHeight, t_height, 0);
            camera_round_end(m);
            return true;
        case kReaper: countdown_end(m); return true;
        case kTimeLimit: if (countdown_end(m) && c.eax == 3) c.eax = 2; return true;
        case kNextState: message_end(m), read_page(m); return true;
        case kFirstTime: if (chosen().skip_cutscenes) c.eax = 0; return true;
        case kButtons: if (t_scene) device_script_buttons(m, std::exchange(t_scene, 0u)); buttons_end(m), goals_buttons_end(m); return true;
        case kRight: if (std::exchange(t_pressing, false)) rt::st32(m, kPresses, t_presses, 0); return true;
        case kWrong: if (chosen().button_auto || !chosen().button_penalty) c.eax = 0; return true;
        case kDrawHud: hud_end(m); return true;
        case kDamage: damage_end(m); return true;
        case kDrain: drain_end(m); return true;
        case kSceneDamage: scene_damage_end(m); return true;
        case kShake: case kHealthShown: case kEffect: return true;
        default: return false;
    }
}

}  // namespace qilin::host
