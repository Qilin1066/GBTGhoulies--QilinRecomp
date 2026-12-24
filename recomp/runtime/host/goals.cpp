// The goals (comfort.goals): what the running game says of them, read once a
// frame from where it keeps it, and the file beside the settings they are kept
// in (ui/goals.hpp has their list and rules). The game's memory and its saves
// are only ever read; there is no hook but the one the scary scenes' settings
// have already.
//
// The game counts what happens in a scene itself, for its rules and its
// challenges: two tables (0x52C274 from a script's start on, 0x512B78 from an
// event's) of eight groups of 61 by 61 numbers, by who did it (the row, the
// kind of actor at +6) and to whom (the column; 0 in either: all together).
// Group 0 is who was beaten, 1 and 2 who was hurt (its rule "Don't get hit",
// 0xD0110, asks those), 3 the hits with a thing in the hand ("no weapons",
// 0xD00C0). The first table is the one read here.
#include <algorithm>
#include <bit>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <deque>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "clock.hpp"
#include "file_store.hpp"
#include "goals.hpp"
#include "host.hpp"
#include "other_ghouls.hpp"
#include "path.hpp"
#include "scene_clock.hpp"
#include "settings.hpp"

namespace qilin::host {
namespace {

// As in play_tools.cpp, comfort.cpp and books.cpp:
constexpr uint32_t kLoader = 0x510E58, kAskedFor = 0x510ED8, kLoaderState = 0x510F5C, kGoesOn = 0x50E78C, kStory = 0x511B64;
constexpr uint32_t kDefeats = 0x506C8C, kTimeStep = 0x5096C0, kRoulette = 0x433BE8;
constexpr uint32_t kPlayers = 0x511B40, kPlayerNode = 0x93C, kBody = 0x95C, kActors = 0x511B38, kNode = 0x934, kSide = 0xCDC, kReaperSide = 5;
constexpr uint32_t kHidden = 0x197, kDrawPlaces = 0x124, kDrawLists = 8;
constexpr uint32_t kHealth = 0x94, kPoorly = 0x94C, kInHand = 0x48;  // of the body; the second: a power-down holds the health at 1
constexpr uint32_t kTable = 0x52C274, kGroup = 0x3A24, kRow = 0xF4;
constexpr uint32_t kBroken = 0x54597C;  // what the things broken since the script's start are worth
// The save: its name (nothing: none is chosen), the medals in it (1 lost, 3
// bronze to 6 platinum; the run of them all after the 20), and the list of the
// saves (its step, +4 its start, +8 its end), each with its record at +4: its
// name at +2, and at +0x102 the script it goes on from.
constexpr uint32_t kSaveName = 0x506C90, kMedals = 0x4E194C, kChallenges = 20, kSaves = 0x5462E4, kSavedScript = 0x102;
// A scary scene (0x84960): its state, the buttons pressed and needed, how long a wrong one still shuts the right ones out.
constexpr uint32_t kState = 0x34, kLocked = 0xB0, kPressed = 0x20C, kNeeded = 0x210, kShockerBlocker = 0x5122F0;
constexpr std::string_view kPrefix = "aid_script_";
constexpr uint32_t kLookAgain = 30, kSettled = 60;  // frames
constexpr auto kApart = std::chrono::seconds(7);    // between two lines on the screen

struct State {
    std::optional<GoalsKept> kept;    // read as it is first needed
    bool locked_out = false;          // the file is there and can't be read: it isn't written over
    bool changed = false, warned = false;
    bool on = false;
    GoalScenes scenes;
    GoalButtons buttons;
    std::vector<std::string> story;
    uint32_t body = 0, health = 0;    // the player's at the last frame
    std::u16string save;
    uint32_t frames = 0;              // since that save was chosen
    bool quiet = true;                // what a save has already is taken in without a line for each
    uint32_t known = 0;               // ... how many those were
    std::deque<const Goal*> to_say;
    clock::Clock::time_point said{}, wrote{};
};
State g;
thread_local uint32_t t_buttons = 0;

float ldf(const rt::Mem& m, uint32_t a) { return std::bit_cast<float>(rt::ld32(m, a, 0)); }

std::string name_at(const rt::Mem& m, uint32_t a) {
    std::string name;
    for (uint32_t k = 0; k < 127; ++k) {
        const char ch = char(rt::ld8(m, a + k, 0));
        if (!ch) break;
        name += ch;
    }
    return name.starts_with(kPrefix) ? name.substr(kPrefix.size()) : std::string();
}

// ---- The file

std::filesystem::path goals_file() {
    const std::string& folder = d3d_config().settings_folder;
    return folder.empty() ? std::filesystem::path() : native_path(folder) / "goals.txt";
}
std::filesystem::path beside(std::filesystem::path file, const char* end) { return file += end; }

// As the settings file is read: one that is damaged is kept aside and that of the last start is taken.
GoalsKept& kept() {
    if (g.kept) return *g.kept;
    g.kept.emplace();
    const auto file = goals_file();
    std::error_code ec;
    if (file.empty() || !std::filesystem::exists(file, ec)) return *g.kept;  // (deleted: the goals begin anew)
    std::string text, last;
    if (!platform::read_file(file, text)) {
        g.locked_out = true;
        std::printf("qilin_run: goals.txt can't be read; the goals of this run aren't kept\n");
        return *g.kept;
    }
    const auto before = beside(file, ".last");
    if (auto read = read_goals(text)) {
        *g.kept = std::move(*read);
        if (!platform::read_file(before, last) || last != text) platform::atomic_write(before, text);
        return *g.kept;
    }
    const bool aside = platform::atomic_write(beside(file, ".damaged"), text);
    auto read = platform::read_file(before, last) ? read_goals(last) : std::nullopt;
    std::printf("qilin_run: goals.txt was damaged%s; %s\n", aside ? " (kept as goals.txt.damaged)" : "",
                read ? "the goals of the last start are used" : "the goals begin anew");
    if (read) *g.kept = std::move(*read);
    g.changed = true;
    return *g.kept;
}

void write() {
    if (!g.changed || !g.kept || g.locked_out) return;
    const auto file = goals_file();
    if (file.empty()) return;
    if (platform::atomic_write(file, goals_text(*g.kept))) {
        g.changed = g.warned = false;
    } else if (!std::exchange(g.warned, true)) {
        std::printf("qilin_run: goals.txt can't be written; it is tried again\n");
    }
}

// ---- The game

// A run that plays by itself reaches nothing; QILIN_GOALS=1 lets it, to try the goals.
bool played_by_someone() {
    static const bool all = std::getenv("QILIN_GOALS") != nullptr;
    return all || (!scripted_ports() && !self_playing() && scene_tour_frame_number() == UINT64_MAX);
}

bool drawn(const rt::Mem& m, uint32_t actor) {
    if (rt::ld8(m, actor + kHidden, 0)) return false;
    for (uint32_t k = 0; k < kDrawLists; ++k)
        if (rt::ld32(m, actor + kDrawPlaces + 0xC * k, 0)) return true;
    return false;
}
bool reaper_there(const rt::Mem& m) {
    uint32_t left = 1024;
    for (uint32_t node = rt::ld32(m, kActors, 0); node && left; node = rt::ld32(m, node + 4, 0), --left)
        if (rt::ld16(m, node - kNode + kSide, 0) == kReaperSide && drawn(m, node - kNode)) return true;
    return false;
}

GoalLook look(const rt::Mem& m, const platform::Settings& s) {
    GoalLook now;
    // (As a scene is over the game asks for the next in the same frame: it is still the one that ran.)
    // Paused, it is the same one still: taken for a new one, a scene's hits and time were forgotten.
    const uint32_t state = rt::ld32(m, kLoaderState, 0);
    now.over = state == 1 && rt::ld32(m, kGoesOn, 0);
    if (now.over || (script_there(state) && !rt::ld8(m, kAskedFor, 0))) now.script = name_at(m, kLoader);
    if (now.script.empty()) return now;
    now.free = walks_about(m);
    now.seconds = walks_about(m, true) ? double(ldf(m, kTimeStep)) : 0;
    now.defeats = rt::ld32(m, kDefeats, 0);
    now.reaper = now.free && reaper_there(m);
    now.broken = rt::ld32(m, kBroken, 0);
    now.help.slow = s.game_speed < 100;
    now.help.fight = damage_share(m, s) < 100 || s.damage_dealt > 100 || s.fight_auto || other_ghouls::changed(now.script);
    const uint32_t node = rt::ld32(m, kPlayers, 0), who = node ? node - kPlayerNode : 0, body = who ? rt::ld32(m, who + kBody, 0) : 0;
    const uint32_t kind = who ? rt::ld16(m, who + 6, 0) : 0;
    if (kind && kind < kActorKinds) {
        const auto count = [&](uint32_t group, uint32_t by, uint32_t to) { return rt::ld32(m, kTable + group * kGroup + by * kRow + 4 * to, 0); };
        for (uint32_t k = 1; k < kActorKinds; ++k) now.beaten[k] = count(0, kind, k);
        now.hits_taken = count(1, 0, kind) + count(2, 0, kind);
        now.thing_hits = count(3, kind, 0);
    }
    if (body) {
        // (Not what the health roulette or a power-down does to it.)
        const uint32_t health = rt::ld16(m, body + kHealth, 0);
        now.hurt = body == g.body && health < g.health && now.free && !rt::ld32(m, body + kPoorly, 0) && !rt::ld32(m, kRoulette, 0);
        g.health = health;
        const uint32_t thing = rt::ld32(m, body + kInHand, 0);
        now.held = thing ? rt::ld16(m, thing + 6, 0) : 0;
    }
    g.body = body;
    return now;
}

void read_story(const rt::Mem& m, const std::string& script) {
    if (!played_part(script) || std::ranges::find(g.story, script) != g.story.end()) return;
    g.story.clear();
    uint32_t at = rt::ld32(m, kStory, 0);
    for (uint32_t k = 0; at && k < 512; ++k, at += 0x80) {
        std::string name = name_at(m, at);
        if (name.empty()) break;
        g.story.push_back(std::move(name));
    }
}

std::u16string save_name(const rt::Mem& m, uint32_t at) {
    std::u16string name;
    for (uint32_t k = 0; k < 64; ++k) {
        const auto letter = char16_t(rt::ld16(m, at + 2 * k, 0));
        if (!letter) break;
        name += letter;
    }
    return name;
}

// The chapters, books and medals of the save that is played.
void read_save(const rt::Mem& m, GoalsKept& to) {
    uint32_t found = 0, medals = 0, golds = 0, platinums = 0;
    for (const ChapterBooks& b : bonus_books(m)) found += b.found();
    for (uint32_t k = 0; k < kChallenges; ++k) {
        const uint32_t medal = rt::ld32(m, kMedals + 4 * k, 0);
        if (medal < 3 || medal > 6) continue;
        ++medals, golds += medal >= 5, platinums += medal == 6;
    }
    const uint32_t run = rt::ld32(m, kMedals + 4 * kChallenges, 0);
    uint32_t chapters = 0;
    const uint32_t saves = rt::ld32(m, kSaves, 0), list = saves ? rt::ld32(m, saves, 0) : 0, step = list ? rt::ld16(m, list, 0) : 0;
    if (step >= 8) {
        const uint32_t end = rt::ld32(m, list + 8, 0);
        uint32_t left = 64;
        for (uint32_t at = rt::ld32(m, list + 4, 0); at && at < end && left; at += step, --left)
            if (const uint32_t record = rt::ld32(m, at + 4, 0); record && save_name(m, record + 2) == g.save) {
                chapters = chapters_done(name_at(m, record + kSavedScript));
                break;
            }
    }
    g.changed |= to.most("chapters", chapters);
    g.changed |= to.most("books", found);
    g.changed |= to.most("medals", medals);
    g.changed |= to.most("golds", golds);
    g.changed |= to.most("platinums", platinums);
    g.changed |= to.most("run", run >= 3 && run <= 6);
}

// Those reached now: said one after another, or only counted.
void reached(GoalsKept& now, bool quiet) {
    const auto list = now.newly(quiet ? 0 : int64_t(std::time(nullptr)));
    for (const Goal* goal : list) {
        std::printf("qilin_run: goal %s: %s\n", quiet ? "known" : "reached", goal->id);
        if (quiet) ++g.known;
        else g.to_say.push_back(goal);
    }
    if (list.empty()) return;
    g.changed = true;
    write();
}

}  // namespace

GoalSaid goals_frame(const rt::Mem& m, bool room) {
    const platform::Settings* const s = d3d_config().settings;
    if (!s || !s->goals || japan_layout()) {
        if (std::exchange(g.on, false)) write(), g.scenes.forget(), g.buttons = {}, g.to_say.clear(), g.body = 0;
        return {};
    }
    GoalsKept& now = kept();
    if (!std::exchange(g.on, true)) g.quiet = true, g.frames = g.known = 0, g.save.clear(), reached(now, true);
    if (!played_by_someone()) return {};
    const GoalLook seen = look(m, *s);
    read_story(m, seen.script);
    g.changed |= g.scenes.frame(seen, g.story, now);
    reached(now, false);
    // (While the game loads; and as the player stops for something, so that little is lost with a program that is ended.
    // Where it couldn't be written, every 20 s in both: each try can hold the game half a second.)
    const auto at = clock::now();
    if (!seen.free && ((seen.script.empty() && !g.warned) || at - g.wrote >= std::chrono::seconds(20))) write(), g.wrote = at;

    if (g.frames++ % kLookAgain == 0) {
        std::u16string name = save_name(m, kSaveName);
        if (name != g.save) g.save = std::move(name), g.quiet = true, g.frames = 1;
        if (!g.save.empty()) read_save(m, now), reached(now, g.quiet);
    }
    GoalSaid said;
    if (g.quiet && g.frames > kSettled && seen.free) {
        g.quiet = false;
        if (room) said.known = std::exchange(g.known, 0);
    } else if (!g.quiet && g.known && room) {
        said.known = std::exchange(g.known, 0);
    }
    if (said.known) {
        g.said = at;
    } else if (room && !g.to_say.empty() && (g.said == clock::Clock::time_point{} || at - g.said >= kApart)) {
        said.name = g.to_say.front()->name;
        g.to_say.pop_front();
        g.said = at;
    }
    return said;
}

void goals_buttons_begin(uint32_t scene) { t_buttons = scene; }
void goals_buttons_end(const rt::Mem& m) {
    const uint32_t scene = std::exchange(t_buttons, 0u);
    if (!g.on || !scene || !d3d_config().settings || !played_by_someone()) return;
    const platform::Settings& s = *d3d_config().settings;
    ButtonsLook now{scene, rt::ld32(m, scene + kState, 0), rt::ld32(m, scene + kPressed, 0), rt::ld32(m, scene + kNeeded, 0), ldf(m, scene + kLocked), false};
    now.helped = s.button_time > 100 || s.button_auto || !s.button_penalty || !s.button_fail || s.game_speed < 100 || rt::ld32(m, kShockerBlocker, 0);
    if (g.buttons.look(now)) kept().add("buttons"), g.changed = true;
}

void keep_goals() { write(); }

std::vector<GoalShown> goals_shown() {
    std::vector<GoalShown> list;
    const GoalsKept& now = kept();
    for (const Goal& goal : kGoals) {
        GoalShown& shown = list.emplace_back(GoalShown{&goal, false, {}, std::min(now.value(goal.count), goal.needs)});
        const auto at = now.reached.find(goal.id);
        if (at == now.reached.end()) continue;
        shown.reached = true;
        if (!at->second) continue;
        const auto seconds = std::time_t(at->second);
        std::tm local{};
#ifdef _WIN32
        const bool dated = localtime_s(&local, &seconds) == 0;
#else
        const bool dated = localtime_r(&seconds, &local) != nullptr;
#endif
        char day[32];
        if (dated && std::strftime(day, sizeof day, "%Y-%m-%d", &local)) shown.when = day;
    }
    return list;
}

}  // namespace qilin::host
