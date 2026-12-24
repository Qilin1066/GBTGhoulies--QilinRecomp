// What a player may ask for while playing that the game has no way to: this
// scene again from its beginning, a photo mode, a clock with the best time for
// each scene, and the medal in reach in a challenge (docs/runtime.md, "While
// playing"). None of that acts until it is asked for; two mends of the game's own
// are here as well (keep_unlocked, none_to_come). All of it runs between two frames, from D3DDevice_Swap,
// with no hook of its own, and only in the USA's and Europe's layout.
//
// This scene again. The game starts a scene again by itself when the player is
// beaten (0x134B78): it asks for the script that runs (0x11EB30, with the
// loader's own name at 0x510E58) and sets 0x430D0C, "again". The same is done
// here, so what follows is what follows a defeat: the messages and cutscenes
// already seen are left out, and the save the game makes as the scene starts
// has what one after a defeat has: the time played, but none of the ghouls
// beaten since the part began. No defeat is counted. (The things found
// once are all in the last chapter, whose numbers and marks the game keeps out
// of the save until it is played through, 0xF3590: there the save is that of
// the chapter's beginning, after a defeat too.) A challenge is started again
// as its own pause menu does it (0x4A310, then 0xF2780). The challenge that is
// all of them in a row begins the whole run again then: it is left to its own
// menu.
//
// Photo mode. The frame function (0x33B50) leaves the whole of the game's
// update out while bit 0x40000 of its flags (0x50EA9C) is set, and draws on:
// its own standstill, which its menus have too. The camera (0x4E16A0) is read
// anew at each draw, so what is written there is what is seen; it is put back
// as it was at the end, before the game's next update. comfort.cpp leaves the
// HUD out meanwhile; the texts over the picture have flags of their own. The
// room's own map (room_cells.hpp) keeps the camera out of the walls. A moment
// on: everything is put back for the game's update of a frame, or of as many
// as make one of the console's, and taken again before they are drawn.
//
// What a medal unlocks. As a challenge ends the game saves its medal and only
// then sets the marks for what all the medals together bring (0x4B070): the
// last challenge, the drawings, the film. They reach the save as the next
// script starts, so a player who closed the game at the message that tells of
// it found the last challenge missing from the list. The marks are saved here
// as they are set, the way the game does it at a script's start.
//
// The challenge of all the challenges, finished. The save has how far its run
// is, the scene's number and the time so far, written at each script's start
// (0xF2E80); nothing took them back at its end. Chosen again, it went on at
// the last chapter with the whole of the old time, which no player could then
// better. As it ends they are put back to a run that hasn't begun.
//
// The scene's clock counts the game's time step (0x5096C0) in the frames in
// which the player is in control (scene_clock.hpp).
#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "clock.hpp"
#include "file_store.hpp"
#include "host.hpp"
#include "input.hpp"
#include "medal_reach.hpp"
#include "path.hpp"
#include "photo_camera.hpp"
#include "room_cells.hpp"
#include "scene_clock.hpp"
#include "settings.hpp"

namespace qilin::host {
namespace {

// The scene loader: the name of the script that runs, the one asked for (its
// first byte 0 once it is taken), its state (1: a script runs; script_there).
constexpr uint32_t kLoader = 0x510E58, kAskedFor = 0x510ED8, kLoaderState = 0x510F5C;
constexpr uint32_t kAskForScript = 0x11EB30, kAgain = 0x430D0C;
constexpr uint32_t kChallengeAgain = 0x4A310, kReaperAway = 0xF2780;
constexpr uint32_t kSaveObject = 0x506C74;  // +8: the save's flags, bit 8 the challenge of all the challenges
constexpr uint32_t kByDefeat = 0x430D94;     // set as the player is beaten: 0x11EB30 then keeps how often he was in this scene (0x506C8C), by which the game helps
constexpr uint32_t kSaves = 0x5462E4;        // the game's saves: +0x10 how many wait, +0x14 the seconds until one may be written
constexpr uint32_t kScriptDone = 0x50E788, kGoesOn = 0x50E78C;  // the script is done; the next is asked for
constexpr uint32_t kStory = 0x511B64;       // the story's scripts in order: names of 0x80 bytes, until one that isn't
constexpr uint32_t kStandstill = 0x4312DC;  // seconds for which the game itself stands still
constexpr uint32_t kPauseMenu = 0x510CE8, kTimeStep = 0x5096C0;
// As in comfort.cpp:
constexpr uint32_t kSceneMode = 0x51248C, kModeInPlay = 0x30F144, kHeld = 0x50E768, kMessage = 0x4EE1EC;
constexpr uint32_t kLevelOn = 0x5493E0, kCutscene = 0x4E1C34, kErrorDialog = 0x4DE9AC, kRoulette = 0x433BE8;
constexpr uint32_t kPlayers = 0x511B40, kPlayerNode = 0x93C, kBody = 0x95C;  // the actors that are played
constexpr uint32_t kCamera = 0x4E16A0;  // the first view's: +8 its place, +0x14 its turn (a quaternion, or three angles: +0x54), +0x24 the focal length,
                                        // +0x30 its lens (3: the picture's)
constexpr uint32_t kLenses = 0x42A460, kPictureLens = 0x5077F8;  // 12 bytes each, +8 the focal length a camera of -1 has
// 0x50EA9C: the run of every challenge; the player
// can't be beaten; the game's update left out.
constexpr uint32_t kFlags = 0x50EA9C, kAllChallenges = 0x200000, kCantFail = 0x8000, kStandsStill = 0x40000;

// The words over the picture (a challenge's name): a list of pointers (its step,
// +4 its start, +8 its end), each to a text with, at +0xC, the flags of
// 0x50EA9C with which it isn't drawn (0x5F330).
constexpr uint32_t kTexts = 0x5043CC;

// A challenge: its state (3 it is played, 4 it is over and its medal shown, 5
// the save has it, 6 its messages are read and what to do next is asked), what is counted (0x4AE80), and the four medals' numbers.
constexpr uint32_t kChallengeState = 0x4E17C8, kChallengeCounts = 0x4E17CC, kGoals = 0x4E17D8, kMedals = 0x4E17DC;
// The marks of what was seen and unlocked (+8: the bits), those of the medals in
// their fifth byte; the save's name; the marks put in the save, and the save
// written, with what asks the player if it fails.
constexpr uint32_t kSeen = 0x506C6C, kByMedals = 0x70, kSaveName = 0x506C90, kKeepSeen = 0xF3290, kWriteSave = 0x10DA80, kSaveFailed = 0xF32F0;
constexpr uint32_t kRunScene = 0x10E800, kRunTime = 0x10E850;  // [esp + 4] into the save ebx names: how far that run is
constexpr uint32_t kWholeRun = 2;                              // what is counted in it
// A room's rules (0x5064E0, 0x88 bytes each: the kind, +0x18 whom it is about,
// +0x1C one of them was seen; judged once a frame while 0x5064D8 is 3) and what
// ghouls come out of: the places (0x512B74: a number, the thing), those on
// their way, the actors there, how many of each kind were beaten. A thing that
// is broken (0x1454F0) lets none out any more (0x148430).
constexpr uint32_t kRules = 0x5064E0, kRulesState = 0x5064D8, kNoneLeft = 2;
constexpr uint32_t kPlaces = 0x512B74, kComing = 0x51056C, kGhouls = 0x511B48, kGhoulNode = 0x944, kBeaten = 0x512B78, kBroken = 0x9A0;
struct FurnitureGhoul { uint16_t ghoul, thing; };
constexpr FurnitureGhoul kFurnitureGhouls[] = {{0x10, 0x89}, {0x15, 0xDA}};  // the haunted chair and a chair, the haunted television and a television
constexpr float kSurelyNone = 2.0f;  // seconds
constexpr uint32_t kFirstForNow = 0x4E1A34;  // the first mark (0x80) is set only while the last challenge is on, and isn't to be saved
constexpr uint32_t kPoseWords = 8, kAngles = 0x100;  // from +8 on; the bit of +0x54 for a turn in angles

constexpr std::string_view kPrefix = "aid_script_";
constexpr float kMoment = 1.0f / 30.0f;  // what photo mode lets pass at a press
constexpr auto kSurely = std::chrono::milliseconds(3000);  // the second press of the key within this

float ldf(const rt::Mem& m, uint32_t a) { return std::bit_cast<float>(rt::ld32(m, a, 0)); }
void stf(const rt::Mem& m, uint32_t a, float v) { rt::st32(m, a, std::bit_cast<uint32_t>(v), 0); }

struct State {
    bool photo = false, words = true;
    uint32_t camera = 0;                 // the game's, whose place, turn and focal length are changed
    std::array<uint32_t, kPoseWords> own{};  // as they were
    PhotoCamera view;
    std::vector<uint32_t> texts;         // where each text hidden has its flags
    uint32_t flags = 0;                  // kStandsStill, if it was set already
    bool a = true, b = true, x = true, y = true, on = true;  // held at the last frame
    bool moment = false;                 // the game goes on in this frame
    float moment_left = 0, on_held = 0;  // seconds of it still to go; how long the button for it is held
    clock::Clock::time_point at{};
    clock::Clock::time_point asked{};    // the restart key's first press
    SceneClock timer;
    std::vector<std::string> story;
    std::optional<SceneTimes> times;     // read as they are first needed
    bool times_locked_out = false;       // their file is there and can't be read: it isn't written over
    uint8_t unlocked = 0;                // the medals' marks at the last frame
    bool unlocked_waits = false;         // new ones aren't in the save yet
    bool run_over = false;               // the run of every challenge has ended
    float none_to_come = 0;              // seconds for which a rule has waited for ghouls that can't come any more
};
State g;

std::string name_at(const rt::Mem& m, uint32_t a) {
    std::string name;
    for (uint32_t k = 0; k < 127; ++k) {
        const char ch = char(rt::ld8(m, a + k, 0));
        if (!ch) break;
        name += ch;
    }
    return name.starts_with(kPrefix) ? name.substr(kPrefix.size()) : std::string();
}

bool script_runs(const rt::Mem& m) { return rt::ld32(m, kLoaderState, 0) == 1 && !rt::ld8(m, kAskedFor, 0); }
std::string running_script(const rt::Mem& m) { return script_runs(m) ? name_at(m, kLoader) : std::string(); }

uint32_t player(const rt::Mem& m) {
    const uint32_t node = rt::ld32(m, kPlayers, 0);
    return node ? node - kPlayerNode : 0;
}

// The player walks about: in control (comfort.cpp's in_play), in a scene, with
// no cutscene, message, error dialog or pause menu up, not beaten, and the
// scene not over.
bool walking_about(const rt::Mem& m, bool standstill = false) {
    if (!script_runs(m) || !rt::ld32(m, kLevelOn, 0) || rt::ld32(m, kCutscene, 0) != ~0u || rt::ld32(m, kErrorDialog, 0) ||
        rt::ld32(m, kPauseMenu, 0) || rt::ld32(m, kHeld, 0) || rt::ld32(m, kMessage, 0) || rt::ld32(m, kScriptDone, 0) ||
        rt::ld32(m, kGoesOn, 0) || (!standstill && ldf(m, kStandstill) > 0) || !rt::ld8(m, kModeInPlay + rt::ld32(m, kSceneMode, 0), 0))
        return false;
    const uint32_t who = player(m), body = who ? rt::ld32(m, who + kBody, 0) : 0;
    return body && (rt::ld16(m, body + 0x94, 0) || !rt::ld16(m, body + 0x96, 0));
}

constexpr const char* kNotNow = "Not now: only while Cooper is free to walk about, not in a cutscene, a message, a button scene or a menu, nor while the game loads or saves.";

// The scene or the challenge from its beginning; what is said if it can't be.
const char* start_again(rt::Context& c) {
    const rt::Mem m{c.mem, c.mem_size};
    const std::string script = running_script(m);
    const bool story = played_part(script), challenge = script.find("_challenges_") != std::string::npos;
    const uint32_t save = rt::ld32(m, kSaveObject, 0), marks = save ? rt::ld32(m, save + 8, 0) : 0;
    if ((marks && (rt::ld8(m, marks, 0) & 8)) || (rt::ld32(m, kFlags, 0) & kAllChallenges))
        return "Not in this challenge: its own pause menu starts the whole run again.";
    if (!walking_about(m) || (!story && !challenge) || save_being_written() || (story && (rt::ld32(m, kFlags, 0) & kCantFail))) return kNotNow;
    // (Its medal isn't in the save yet.)
    if (challenge && rt::ld32(m, kChallengeState, 0) > 3) return "Not now: this challenge is over, and its medal is being saved.";
    const uint32_t esp = c.esp, eax = c.eax, ecx = c.ecx, edx = c.edx;
    if (story) {
        rt::st32(m, kByDefeat, 1, 0);
        c.eax = kLoader;
        call_guest(c, kAskForScript, {1});
        rt::st32(m, kAgain, 1, 0);
    } else {
        call_guest(c, kChallengeAgain, {});
        call_guest(c, kReaperAway, {});
    }
    c.esp = esp, c.eax = eax, c.ecx = ecx, c.edx = edx;
    std::printf("qilin_run: %s started again, as asked\n", script.c_str());
    return nullptr;
}

bool in_angles(const rt::Mem& m, uint32_t camera) { return (rt::ld32(m, camera + 0x54, 0) & kAngles) != 0; }

PhotoCamera::Pose camera_pose(const rt::Mem& m, uint32_t camera) {
    const uint32_t turn = camera + 0x14;
    return {{ldf(m, camera + 8), ldf(m, camera + 0xC), ldf(m, camera + 0x10)},
            in_angles(m, camera) ? PhotoCamera::turn_of({ldf(m, turn), ldf(m, turn + 4), ldf(m, turn + 8)})
                                 : PhotoCamera::Turn{ldf(m, turn), ldf(m, turn + 4), ldf(m, turn + 8), ldf(m, turn + 12)},
            ldf(m, camera + 0x24)};
}
// Where the photo camera is, or the game's own as it was, to the bit.
void set_camera(const rt::Mem& m, bool own) {
    for (uint32_t k = 0; k < kPoseWords; ++k) rt::st32(m, g.camera + 8 + 4 * k, g.own[k], 0);
    if (own) return;
    const PhotoCamera::Pose p = g.view.pose();
    for (uint32_t k = 0; k < 3; ++k) stf(m, g.camera + 8 + 4 * k, p.at[k]);
    if (in_angles(m, g.camera))
        for (uint32_t k = 0; k < 3; ++k) stf(m, g.camera + 0x14 + 4 * k, g.view.angles()[k]);
    else
        for (uint32_t k = 0; k < 4; ++k) stf(m, g.camera + 0x14 + 4 * k, p.turn[k]);
    stf(m, g.camera + 0x24, p.focal);
}

// The texts aren't drawn while the game stands still: those that would be.
void hide_texts(const rt::Mem& m) {
    g.texts.clear();
    const uint32_t list = rt::ld32(m, kTexts, 0), step = list ? rt::ld16(m, list, 0) : 0;
    if (step < 4) return;
    const uint32_t end = rt::ld32(m, list + 8, 0);
    for (uint32_t at = rt::ld32(m, list + 4, 0); at < end && g.texts.size() < 256; at += step) {
        const uint32_t text = rt::ld32(m, at, 0), flags = text ? rt::ld32(m, text + 0xC, 0) : kStandsStill;
        if (flags & kStandsStill) continue;
        rt::st32(m, text + 0xC, flags | kStandsStill, 0);
        g.texts.push_back(text + 0xC);
    }
}
void show_texts(const rt::Mem& m) {
    for (const uint32_t at : std::exchange(g.texts, {})) rt::st32(m, at, rt::ld32(m, at, 0) & ~kStandsStill, 0);
}

// A moment on: the game's own state for its next update,
void moment_begins(const rt::Mem& m) {
    set_camera(m, true);
    show_texts(m);
    rt::st32(m, kFlags, rt::ld32(m, kFlags, 0) & ~kStandsStill, 0);
    g.moment = true;
}
// ... and the photo's again, the player and the camera being where they are now.
void moment_ends(const rt::Mem& m) {
    if (!std::exchange(g.moment, false)) return;
    const uint32_t camera = rt::ld32(m, kCamera, 0), who = player(m);
    if (camera) g.camera = camera;
    for (uint32_t k = 0; k < kPoseWords; ++k) g.own[k] = rt::ld32(m, g.camera + 8 + 4 * k, 0);
    if (who) g.view.go_on(camera_pose(m, g.camera), {ldf(m, who + 8), ldf(m, who + 0xC), ldf(m, who + 0x10)});
    rt::st32(m, kFlags, rt::ld32(m, kFlags, 0) | kStandsStill, 0);
    hide_texts(m);
    set_camera(m, !g.view.moved());
}

void photo_ends(const rt::Mem& m) {
    if (!std::exchange(g.photo, false)) return;
    moment_ends(m);  // (one that the game never got to finish)
    set_camera(m, true);
    show_texts(m);
    rt::st32(m, kFlags, (rt::ld32(m, kFlags, 0) & ~kStandsStill) | g.flags, 0);
    std::printf("qilin_run: photo mode over\n");
}

const char* photo_begins(const rt::Mem& m) {
    const uint32_t camera = rt::ld32(m, kCamera, 0);
    // (The health roulette counts only while it is drawn, and it is the player's to stop: 1 while it spins.)
    if (!walking_about(m) || !camera || rt::ld32(m, kRoulette, 0) == 1 || save_being_written()) return kNotNow;
    g.photo = g.words = true;
    g.camera = camera;
    for (uint32_t k = 0; k < kPoseWords; ++k) g.own[k] = rt::ld32(m, camera + 8 + 4 * k, 0);
    const uint32_t who = player(m);
    uint32_t lens = rt::ld32(m, camera + 0x30, 0);
    if (lens >= 3) lens = std::min(rt::ld32(m, kPictureLens, 0), 2u);
    g.view.start(camera_pose(m, camera), {ldf(m, who + 8), ldf(m, who + 0xC), ldf(m, who + 0x10)}, ldf(m, kLenses + 12 * lens + 8));
    const uint32_t flags = rt::ld32(m, kFlags, 0);
    g.flags = flags & kStandsStill;
    rt::st32(m, kFlags, flags | kStandsStill, 0);
    if (!g.flags) hide_texts(m);
    g.a = g.b = g.x = g.y = g.on = true;  // (what is held as it begins isn't a press)
    g.moment = false, g.moment_left = g.on_held = 0;
    g.at = clock::now();
    std::printf("qilin_run: photo mode\n");
    return nullptr;
}

// The controller in photo mode: the camera moved, a picture asked for, or the end.
void photo_frame(const rt::Mem& m, PlayNow& now) {
    const platform::PadState pad = held_anywhere();
    const auto pressed = [&](platform::PadAnalog k, bool& before) {
        const bool held = pad.analog[k] > 0x40, was = std::exchange(before, held);
        return held && !was;
    };
    const auto at = clock::now();
    const float seconds = std::min(std::chrono::duration<float>(at - g.at).count(), 0.1f);
    g.at = at;
    const bool went_on = g.moment_left > 0;
    if (went_on) {
        moment_ends(m);
        g.moment_left -= std::max(ldf(m, kTimeStep), 0.001f);
        // (What comes next is the game's to show: a cutscene, a message, a defeat, the health roulette.)
        if (!walking_about(m, true) || rt::ld32(m, kRoulette, 0) == 1) {
            if (!now.said) now.said = "Photo mode is over: the scene goes on.";  // (the scene's time goes first)
            return photo_ends(m);
        }
    }
    if (pressed(platform::kPadB, g.b) || !script_runs(m)) return photo_ends(m);
    if (pressed(platform::kPadX, g.x)) g.words = !g.words;
    if (pressed(platform::kPadY, g.y)) g.view.start_over();
    now.take_picture = pressed(platform::kPadA, g.a);
    g.view.move(pad, seconds, [&](const PhotoCamera::Point& p) { return RoomCells::open(m, p); });
    set_camera(m, !g.view.moved());
    // (The picture asked for is this frame's: the game goes on after it.)
    const bool on = (pad.buttons & platform::kPadRight) != 0, was = std::exchange(g.on, on);
    g.on_held = on ? g.on_held + seconds : 0;
    if (g.moment_left <= 0.002f) {
        g.moment_left = 0;
        // (Held: ten moments a second, a third of the scene's own pace.)
        if (on && !g.flags && !save_being_written() && (!was || g.on_held > 0.5f)) g.moment_left = kMoment, g.on_held = std::min(g.on_held, 0.4f);
    }
    if (g.moment_left > 0) moment_begins(m);
}

std::filesystem::path times_file() {
    const std::string& folder = d3d_config().settings_folder;
    return folder.empty() ? std::filesystem::path() : native_path(folder) / "scene_times.txt";
}

const SceneTimes& times() {
    if (!g.times) {
        std::string text;
        g.times.emplace();
        const auto file = times_file();
        std::error_code ec;
        if (file.empty()) return *g.times;
        if (platform::read_file(file, text)) *g.times = read_scene_times(text);
        else if (std::filesystem::exists(file, ec)) {
            g.times_locked_out = true;
            std::printf("qilin_run: scene_times.txt can't be read; the best times of this start aren't kept\n");
        }
    }
    return *g.times;
}
bool keep_times() {
    const auto file = times_file();
    return !file.empty() && !g.times_locked_out && platform::atomic_write(file, scene_times_text(*g.times));
}

SceneLook scene_look(const rt::Mem& m) {
    SceneLook scene;
    // (As a scene is over the game asks for the next in the same frame: it is still the one that ran.)
    scene.over = rt::ld32(m, kLoaderState, 0) == 1 && rt::ld32(m, kGoesOn, 0);
    // (Paused, it is the same script still: taken for one that began anew, its clock went back to its beginning.)
    scene.script = scene.over || (script_there(rt::ld32(m, kLoaderState, 0)) && !rt::ld8(m, kAskedFor, 0)) ? name_at(m, kLoader) : std::string();
    scene.seconds = walking_about(m) ? double(ldf(m, kTimeStep)) : 0;
    scene.shown = played_part(scene.script) && rt::ld32(m, kCutscene, 0) == ~0u && !rt::ld32(m, kErrorDialog, 0) && !rt::ld32(m, kPauseMenu, 0) && rt::ld32(m, kLevelOn, 0);
    return scene;
}

void clock_frame(const rt::Mem& m, PlayNow& now) {
    const SceneLook scene = scene_look(m);
    if (played_part(scene.script) && std::ranges::find(g.story, scene.script) == g.story.end()) g.story = story_scripts(m);
    const auto done = g.timer.frame(scene.script, g.story, scene.seconds, scene.over, d3d_config().settings && plays_with_help(m, *d3d_config().settings, scene.script));
    if (g.timer.running() && scene.shown) {
        now.clock = clock_words(g.timer.ms());
        const auto best = times().find(g.timer.scene());
        if (!g.timer.whole()) now.part_only = true;
        else if (best != times().end()) now.best = clock_words(best->second.ms);
    }
    if (!done) return;
    (void)times();
    SceneTime& best = (*g.times)[done->scene];
    const SceneTime before = best, time(done->ms, done->helped);
    const bool better = time.better_than(before);
    now.said = !before.ms ? "This scene took {0}: its first time."
               : time.helped && !before.helped ? "This scene took {0}, with help from the settings. The best time without it is {1}."
               : !time.helped && before.helped ? "This scene took {0}: its first time without help from the settings."
               : better ? "This scene took {0}, a new best time. The best before was {1}."
                        : "This scene took {0}. The best time is {1}.";
    now.values = {clock_words(time.ms), clock_words(before.ms)};
    std::printf("qilin_run: %s took %s %s(best before: %s)\n", done->scene.c_str(), now.values[0].c_str(), time.helped ? "with help " : "", before.ms ? now.values[1].c_str() : "none");
    if (!better) return;
    best = time;
    if (!keep_times()) std::printf("qilin_run: the best times can't be written to %s\n", utf8_path(times_file()).c_str());
}

// The medal in reach in the challenge that is played (comfort.medal_in_reach).
// What is counted is worked out as the game does at the end (0x4AE80), the
// medal as it does too (0x4A400): the numbers go up from bronze to platinum, or
// down where less is better.
void medal_frame(const rt::Mem& m, PlayNow& now) {
    if (!script_runs(m) || rt::ld32(m, kChallengeState, 0) != 3 || (rt::ld32(m, kFlags, 0) & kAllChallenges) || rt::ld32(m, kCutscene, 0) != ~0u ||
        rt::ld32(m, kPauseMenu, 0))
        return;
    const uint32_t save = rt::ld32(m, kSaveObject, 0), marks = save ? rt::ld32(m, save + 8, 0) : 0;
    if (marks && (rt::ld8(m, marks, 0) & 8)) return;
    std::array<int32_t, 4> medals{};
    for (uint32_t k = 0; k < 4; ++k) medals[k] = int32_t(rt::ld32(m, kMedals + 4 * k, 0));
    if (medals[0] == medals[3]) return;  // (none are given)
    const auto count = [&](uint32_t at) { return int32_t(rt::ld32(m, at, 0)); };
    // (The goals: their kind, and from +8 on what each needs.)
    const uint32_t goals = rt::ld32(m, kGoals, 0), step = goals ? rt::ld16(m, goals, 0) : 0;
    const uint32_t first = step >= 0x14 ? rt::ld32(m, goals + 4, 0) : 0, end = first ? std::min(rt::ld32(m, goals + 8, 0), first + 64 * step) : 0;
    const auto goal = [&](uint32_t kind) {
        for (uint32_t at = first; at < end; at += step)
            if (rt::ld32(m, at, 0) == kind) return at;
        return 0u;
    };
    int32_t value = 0;
    bool falls = false, seconds = false;
    switch (rt::ld32(m, kChallengeCounts, 0)) {
        case 0: value = count(0x5251FC) + count(0x525B84); break;
        case 1: value = count(0x505680); break;
        case 3: value = count(0x54597C); break;
        case 4: {
            const uint32_t who = player(m), body = who ? rt::ld32(m, who + kBody, 0) : 0;
            value = body ? rt::ld16(m, body + 0x94, 0) : 0, falls = true;
            break;
        }
        case 5:
            value = count(0x512C6C) + count(0x5149F8) + count(0x5138D0) + count(0x512F48);
            for (uint32_t at = first; at < end; at += step)
                if (const uint32_t who = rt::ld32(m, at, 0) == 4 ? rt::ld16(m, at + 8, 0) : 0) value -= count(0x512B78 + 4 * who);
            break;
        case 6:
            if (const uint32_t at = goal(7); at && rt::ld32(m, at + 0x10, 0)) value = count(0x5138D0) + count(0x512F48) - count(at + 0xC);
            break;
        case 7:
        case 8: {
            const uint32_t at = goal(16);
            if (!at) return;
            value = int32_t(std::clamp(ldf(m, at + 8), 0.0f, 86400.0f)), seconds = true;  // (the time taken)
            break;
        }
        default: return;  // (the others give no medal by a number)
    }
    value = std::max(value, 0);
    const MedalInReach reach = medal_in_reach(medals, value, falls);
    const auto words = [&](int32_t v) {
        char text[24];
        if (seconds) std::snprintf(text, sizeof text, "%d:%02d", v / 60, v % 60);
        else std::snprintf(text, sizeof text, "%d", v);
        return std::string(text);
    };
    now.medal = {reach.kind, reach.medal, reach.has, words(reach.at), words(value)};
}

// What the medals have just unlocked goes into the save as well, and that the
// run of every challenge is over.
void keep_unlocked(rt::Context& c, const rt::Mem& m) {
    const uint32_t seen = rt::ld32(m, kSeen, 0), bits = seen ? rt::ld32(m, seen + 8, 0) : 0;
    const uint8_t before = std::exchange(g.unlocked, bits ? uint8_t(rt::ld8(m, bits + 4, 0) & kByMedals) : uint8_t(0));
    // (From the next script's start on it is there. Not only while the messages
    // are up: on a slow drive they can be read before the medal's save is closed.)
    const uint32_t state = rt::ld32(m, kChallengeState, 0);
    if (!script_runs(m) || (state != 5 && state != 6) || !rt::ld16(m, kSaveName, 0)) {
        g.unlocked_waits = g.run_over = false;
        return;
    }
    if (g.unlocked & ~before) g.unlocked_waits = true;
    if (rt::ld32(m, kChallengeCounts, 0) == kWholeRun && !std::exchange(g.run_over, true)) g.unlocked_waits = true;
    if (!g.unlocked_waits || save_being_written()) return;
    g.unlocked_waits = false;
    const uint32_t esp = c.esp, eax = c.eax, ecx = c.ecx, edx = c.edx, ebx = c.ebx;
    if (g.run_over) {
        c.ebx = kSaveName;
        call_guest(c, kRunScene, {0});
        c.ebx = kSaveName;
        call_guest(c, kRunTime, {0});
        c.ebx = ebx;
    }
    const uint8_t first = uint8_t(rt::ld8(m, bits, 0));
    if (rt::ld32(m, kFirstForNow, 0)) rt::st8(m, bits, uint8_t(first & 0x7F), 0);
    call_guest(c, kKeepSeen, {});
    rt::st8(m, bits, first, 0);
    c.eax = kSaveName;
    call_guest(c, kWriteSave, {kSaveFailed});
    c.esp = esp, c.eax = eax, c.ecx = ecx, c.edx = edx;
}

// "Beat all the haunted chairs" (0xCFDA0) isn't judged before one was seen, and
// they come out of the room's own chairs. In the garbage yard (3c, scene 4) they
// can all be broken before the event begins: none came, and the door stayed
// shut for good. The rule then counts as if one had been seen, which ends it.
// (The other two rooms with such a rule begin their event as the first chair or
// television breaks.)
void none_to_come(const rt::Mem& m) {
    const float waited = std::exchange(g.none_to_come, 0.0f);
    const uint32_t rules = rt::ld32(m, kRules, 0), places = rt::ld32(m, kPlaces, 0);
    if (!script_runs(m) || !rules || !places || rt::ld32(m, kRulesState, 0) != 3 || rt::ld32(m, kComing, 0)) return;
    const uint32_t first = rt::ld32(m, rules + 4, 0), end = std::min(rt::ld32(m, rules + 8, 0), first + 16 * 0x88);
    for (uint32_t rule = first; rule < end; rule += 0x88) {
        if (rt::ld32(m, rule, 0) != kNoneLeft || rt::ld32(m, rule + 0x1C, 0)) continue;
        const uint16_t who = rt::ld16(m, rule + 0x18, 0);
        const auto* kind = std::find_if(std::begin(kFurnitureGhouls), std::end(kFurnitureGhouls), [&](const FurnitureGhoul& k) { return k.ghoul == who; });
        if (kind == std::end(kFurnitureGhouls) || rt::ld32(m, kBeaten + 4 * who, 0)) continue;
        bool any = false;
        const uint32_t place = rt::ld32(m, places + 4, 0), last = std::min(rt::ld32(m, places + 8, 0), place + 256 * 8);
        for (uint32_t at = place; at < last && !any; at += 8)
            if (const uint32_t thing = rt::ld32(m, at + 4, 0)) any = rt::ld16(m, thing + 6, 0) == kind->thing && !rt::ld32(m, thing + kBroken, 0);
        uint32_t node = rt::ld32(m, kGhouls, 0);
        for (int k = 0; node && k < 256 && !any; ++k, node = rt::ld32(m, node + 4, 0)) any = rt::ld16(m, node - kGhoulNode + 6, 0) == who;
        if (any) continue;
        g.none_to_come = waited + ldf(m, kTimeStep);
        if (g.none_to_come < kSurelyNone) return;
        g.none_to_come = 0;
        rt::st32(m, rule + 0x1C, 1, 0);
        std::printf("qilin_run: nothing is left that the event's ghouls could come out of; it ends\n");
        return;
    }
}

// QILIN_PLAY=FRAME:WHAT,...: what the keys and the menu ask for, at these
// frames of a scene visited (--visit), 30 a second: again, photo, or done
// (the scene ends as if it had been won). For runs without a window.
void asked_by_developer(const rt::Mem& m, PlayAsk& ask) {
    static const char* const list = std::getenv("QILIN_PLAY");
    static uint64_t last = 0;
    if (!list) return;
    const uint64_t now = scene_tour_frame_number();
    if (now == UINT64_MAX) {
        last = 0;
        return;
    }
    for (std::string_view rest = list; !rest.empty();) {
        const size_t comma = rest.find(',');
        const std::string_view item = rest.substr(0, comma);
        rest = comma == std::string_view::npos ? std::string_view() : rest.substr(comma + 1);
        const size_t colon = item.find(':');
        if (colon == std::string_view::npos) continue;
        const uint64_t at = std::strtoull(std::string(item.substr(0, colon)).c_str(), nullptr, 10);
        if (at <= last || at > now) continue;
        const std::string_view what = item.substr(colon + 1);
        if (what == "again") ask.again = true;
        else if (what == "photo") ask.photo = true;
        else if (what == "done") rt::st32(m, kScriptDone, 1, 0);
    }
    last = std::max(last, now);
}

}  // namespace

bool photo_mode_on() { return g.photo; }
void photo_moment_done(const rt::Mem& m) {
    if (g.photo) moment_ends(m);
}
std::vector<std::string> story_scripts(const rt::Mem& m) {
    std::vector<std::string> list;
    uint32_t at = rt::ld32(m, kStory, 0);
    for (uint32_t k = 0; at && k < 512; ++k, at += 0x80) {
        std::string name = name_at(m, at);
        if (name.empty()) break;
        list.push_back(std::move(name));
    }
    return list;
}
bool walks_about(const rt::Mem& m, bool standstill) { return walking_about(m, standstill); }

bool save_unfinished(const rt::Mem& m) {
    if (save_being_written() || g.unlocked_waits) return true;  // (the latter is saved once the file open now is closed)
    const uint32_t saves = japan_layout() ? 0 : rt::ld32(m, kSaves, 0);
    if (!saves || !rt::ld32(m, saves + 0x10, 0)) return false;
    if (ldf(m, saves + 0x14) > 0) stf(m, saves + 0x14, 0);
    return true;
}

PlayNow play_frame(rt::Context& c, PlayAsk ask) {
    PlayNow now;
    if (japan_layout()) return now;
    const rt::Mem m{c.mem, c.mem_size};
    asked_by_developer(m, ask);
    now.scene = scene_look(m);  // (for the run's clock; photo mode's standstill isn't played)
    if (g.photo && !(g.moment_left > 0)) now.scene.seconds = 0;
    now.scene.shown &= !g.photo;
    if (g.photo) {
        if (ask.photo) photo_ends(m);
        else {
            // (What photo mode lets pass is the scene's time as well.)
            const bool timed = g.moment_left > 0 && d3d_config().settings && d3d_config().settings->scene_clock;
            if (timed) clock_frame(m, now), now.clock.clear(), now.best.clear(), now.part_only = false;
            photo_frame(m, now);
        }
        if (ask.again || ask.again_key) now.said = "Leave photo mode first.";
    } else {
        if (ask.again_key) {
            // (Twice, as one press by mistake would lose what was done here.)
            const auto at = clock::now();
            if (g.asked != clock::Clock::time_point{} && at - g.asked < kSurely) ask.again = true, g.asked = {};
            else if (walking_about(m)) g.asked = at, now.said = "Press F6 once more to start this scene again from its beginning.";
            else now.said = kNotNow;
        }
        if (ask.again) now.said = start_again(c);
        else if (ask.photo) now.said = photo_begins(m);
        if (now.said && (ask.again || ask.photo)) std::printf("qilin_run: %s\n", now.said);
    }
    if (const auto* s = d3d_config().settings; s && s->frame_rate != platform::Settings::FrameRate::Original) {
        keep_unlocked(c, m);
        none_to_come(m);
    } else {
        g.unlocked_waits = g.run_over = false;
    }
    if (const auto* s = d3d_config().settings; s && !g.photo) {
        if (s->scene_clock) clock_frame(m, now);
        else g.timer.missed(now.scene.script);
        if (s->medal_in_reach) medal_frame(m, now);
    }
    now.photo = g.photo, now.words = g.photo && g.words;
    return now;
}

std::vector<std::pair<std::string, SceneTime>> best_scene_times() { return in_story_order(times()); }

bool forget_scene_times() {
    g.times.emplace();
    std::error_code ec;
    std::filesystem::remove(times_file(), ec);
    if (!ec) g.times_locked_out = false;
    return !ec;
}

}  // namespace qilin::host
