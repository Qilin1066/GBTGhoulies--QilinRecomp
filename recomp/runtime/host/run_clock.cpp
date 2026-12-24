// The clock for a run through the whole story (comfort.run_clock): what the
// game says of it once a frame, by way of the scene's clock (play_tools.cpp),
// and the file beside the settings the runs are kept in (ui/run_clock.hpp has
// the rules). The game's memory and its saves are only ever read, and there is
// no hook.
//
// Which scripts go one after another is the list at 0x511B64. In the story it
// is the whole of it; the game puts another there for a scene or a page seen
// again (0xE5680, 0xE8520) and for its last challenge, so a run knows its own.
// A new save goes on from the script after the menu's in that list, which is
// the story's first page (0x10E9D0). The save's name (0x506C90) is there from
// its choice on, and is emptied as the player leaves for the first screen
// (0x11EAD0).
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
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
#include "mods.hpp"
#include "other_ghouls.hpp"
#include "path.hpp"
#include "run_clock.hpp"
#include "settings.hpp"

namespace qilin::host {
namespace {

constexpr uint32_t kSaveName = 0x506C90;  // (goals.cpp)
constexpr auto kWriteAgain = std::chrono::seconds(20);

struct State {
    std::optional<RunsKept> kept;  // read as it is first needed
    bool locked_out = false;       // the file is there and can't be read: it isn't written over
    bool changed = false, warned = false;
    RunClock clock;
    bool on = false;
    bool story = false;            // the scripts that go one after another are the whole story's
    clock::Clock::time_point at{}, wrote{};
    std::chrono::nanoseconds away{0};  // game_clock_away and clock::ahead at `at`
};
State g;

// ---- The file

std::filesystem::path in_folder(const char* name) {
    const std::string& folder = d3d_config().settings_folder;
    return folder.empty() ? std::filesystem::path() : native_path(folder) / name;
}

// As goals.txt is read (goals.cpp): one that is damaged is kept aside and that of the last start is taken.
RunsKept& kept() {
    if (g.kept) return *g.kept;
    g.kept.emplace();
    const auto file = in_folder("runs.txt");
    std::error_code ec;
    if (file.empty() || !std::filesystem::exists(file, ec)) return *g.kept;
    std::string text, last;
    if (!platform::read_file(file, text)) {
        g.locked_out = true;
        std::printf("qilin_run: runs.txt can't be read; the runs of this start aren't kept\n");
        return *g.kept;
    }
    const auto before = in_folder("runs.txt.last");
    if (auto read = read_runs(text)) {
        *g.kept = std::move(*read);
        if (!platform::read_file(before, last) || last != text) platform::atomic_write(before, text);
        return *g.kept;
    }
    const bool aside = platform::atomic_write(in_folder("runs.txt.damaged"), text);
    auto read = platform::read_file(before, last) ? read_runs(last) : std::nullopt;
    std::printf("qilin_run: runs.txt was damaged%s; %s\n", aside ? " (kept as runs.txt.damaged)" : "",
                read ? "the runs as they were at the last start are used" : "the list of runs begins anew");
    if (read) *g.kept = std::move(*read);
    g.changed = true;
    return *g.kept;
}

bool write() {
    if (!g.changed || !g.kept) return true;
    const auto file = in_folder("runs.txt");
    if (g.locked_out || file.empty()) return false;
    if (platform::atomic_write(file, runs_text(*g.kept))) {
        g.changed = g.warned = false;
        return true;
    }
    if (!std::exchange(g.warned, true)) std::printf("qilin_run: runs.txt can't be written; it is tried again\n");
    return false;
}

// ---- The game

// A run that plays by itself is none; QILIN_RUN_CLOCK=1 lets it be one, to try the clock.
bool played_by_someone() {
    static const bool all = std::getenv("QILIN_RUN_CLOCK") != nullptr;
    return all || (!scripted_ports() && !self_playing() && scene_tour_frame_number() == UINT64_MAX);
}

// As UTF-8, a letter at a time; what isn't one is left as a mark, so that a name keeps to its line.
std::string save_name(const rt::Mem& m) {
    std::string name;
    for (uint32_t k = 0; k < 64; ++k) {
        const uint32_t letter = rt::ld16(m, kSaveName + 2 * k, 0);
        if (!letter) break;
        if (letter < 0x20) name += '?';
        else if (letter < 0x80) name += char(letter);
        else if (letter < 0x800) name += {char(0xC0 | letter >> 6), char(0x80 | (letter & 0x3F))};
        else name += {char(0xE0 | letter >> 12), char(0x80 | (letter >> 6 & 0x3F)), char(0x80 | (letter & 0x3F))};
    }
    return name;
}

uint32_t notes_now(const rt::Mem& m, const platform::Settings& s, std::string_view script) {
    uint32_t notes = 0;
    if (damage_share(m, s) < 100 || s.damage_dealt > 100 || s.fight_auto) notes |= kNoteFight;
    if (s.button_time > 100 || s.button_auto || !s.button_penalty || !s.button_fail) notes |= kNoteButtons;
    if (s.game_speed < 100) notes |= kNoteSlow;
    if (s.reaper_time > 100) notes |= kNoteReaper;
    if (s.skip_cutscenes || story_skipping() || fast_scene_on()) notes |= kNoteCutscenes;
    if (s.quick_transitions) notes |= kNoteQuick;
    if (mods::active()) notes |= kNoteMods;
    if (other_ghouls::changed(script)) notes |= kNoteGhouls;
    return notes;
}

std::string behind_words(int64_t behind) { return (behind < 0 ? "-" : "+") + run_words(apart(behind)); }

void say(const RunEvent& event, RunNow& now) {
    const std::string played = run_words(event.played), real = run_words(event.real);
    switch (event.kind) {
        case RunEvent::None: return;
        case RunEvent::Begun: now.said = "A new run: its clock is running."; break;
        case RunEvent::Resumed: now.said = "The run goes on at {0}.", now.values = {played}; break;
        case RunEvent::Split:
            if (!event.behind) now.said = "The run so far: {0}.", now.values = {played};
            else now.said = *event.behind <= 0 ? "Run: {0}, {1} ahead of the best run." : "Run: {0}, {1} behind the best run.", now.values = {played, run_words(apart(*event.behind))};
            break;
        case RunEvent::Done:
            now.said = event.is_best ? "The run is over: {0} played, {1} real time. It is the best run."
                       : event.best  ? "The run is over: {0} played, {1} real time. The best run took {2}."
                                     : "The run is over: {0} played, {1} real time.";
            now.values = {played, real, run_words(event.best)};
            break;
    }
    static constexpr const char* kKinds[] = {"", "begins", "goes on", "so far", "is over"};
    std::printf("qilin_run: the run %s: %s played, %s real time%s\n", kKinds[event.kind], played.c_str(), real.c_str(),
                event.behind ? (", " + behind_words(*event.behind)).c_str() : "");
}

std::string day_of(int64_t when) {
    const auto seconds = std::time_t(when);
    std::tm local{};
#ifdef _WIN32
    const bool dated = localtime_s(&local, &seconds) == 0;
#else
    const bool dated = localtime_r(&seconds, &local) != nullptr;
#endif
    char day[32];
    return dated && std::strftime(day, sizeof day, "%Y-%m-%d", &local) ? day : std::string();
}

RunsShown::Line line_of(const Run& run, int64_t when) {
    return {day_of(when), run_words(Run::ms(run.played)), run_words(Run::ms(run.real)), run.sittings, run.notes, false};
}

}  // namespace

bool plays_with_help(const rt::Mem& m, const platform::Settings& s, std::string_view script) {
    Run with;
    with.notes = notes_now(m, s, script);
    return with.easier();
}

RunNow run_frame(const rt::Mem& m, const SceneLook& scene) {
    RunNow now;
    const platform::Settings* const s = d3d_config().settings;
    if (!s || japan_layout()) return now;
    const bool begins = g.clock.begins(scene.script);
    if (begins) g.story = whole_story(story_scripts(m));
    const auto at = clock::now();
    // (Not the computer's sleep, nor a phone's time with another app in front: a night was in the run.)
    // Nor what a cutscene that ran fast moved the clock on by: that is time the player was spared.
    const auto away = game_clock_away(at) + clock::ahead();
    const double real = std::max(std::chrono::duration<double>(at - std::exchange(g.at, at) - (away - std::exchange(g.away, away))).count(), 0.0);
    if (!s->run_clock || !played_by_someone()) {
        g.clock.missed(scene.script, g.story && !s->run_clock, save_name(m));
        if (std::exchange(g.on, false)) write();
        return now;
    }
    g.on = true;
    RunsKept& runs = kept();
    const auto when = int64_t(std::time(nullptr));
    if (begins) say(g.clock.begin(scene.script, story_scripts(m), save_name(m), when, runs), now), g.changed |= g.clock.playing();
    const RunEvent event = g.clock.frame(scene.script, scene.over, scene.seconds, real, notes_now(m, *s, scene.script), when, runs);
    if (event.kind != RunEvent::None) say(event, now), g.changed = true;
    g.changed |= g.clock.playing();
    // (As something is said; and as the player stops, so that little is lost with a program that is ended.)
    if (now.said || (g.changed && scene.seconds <= 0 && at - g.wrote >= kWriteAgain)) write(), g.wrote = at;
    const Run* const run = g.clock.in_story() && scene.shown ? runs.of(g.clock.save()) : nullptr;
    if (!run) return now;
    now.shown = {run_words(Run::ms(run->played)), run_words(Run::ms(run->real)), {}};
    if (const auto& behind = g.clock.behind()) now.shown.behind = behind_words(*behind);
    return now;
}

void keep_runs() { write(); }

RunsShown runs_shown() {
    RunsShown shown;
    RunsKept& runs = kept();
    const Run* const best = runs.best();
    for (const Run& run : runs.done) {
        shown.done.push_back(line_of(run, run.ended));
        shown.done.back().best = &run == best;
    }
    if (best) {
        uint32_t before = 0;
        for (const RunSplit& split : best->splits) {
            shown.best.emplace_back(run_words(split.played - std::min(before, split.played)), split);
            before = split.played;
        }
    }
    if (const Run* const run = g.clock.playing() ? runs.of(g.clock.save()) : nullptr) shown.now = line_of(*run, run->began);
    return shown;
}

bool give_up_run() {
    if (!g.clock.playing()) return true;
    kept().give_up(g.clock.save());
    g.changed = true;
    std::printf("qilin_run: the run is given up\n");
    return write();
}

bool forget_runs() {
    kept().done.clear();
    g.changed = true;
    return write();
}

std::string write_livesplit(bool* written) {
    *written = false;
    const Run* const best = kept().best();
    // LiveSplit keeps the player's own attempts in the file it opened: only one that is still as it was
    // written here is written over, else the next free name is taken.
    const auto as_written = [](const std::filesystem::path& there) {
        std::string text;
        return platform::read_file(there, text) && std::ranges::any_of(kept().done, [&](const Run& run) { return livesplit_text(run) == text; });
    };
    std::filesystem::path file;
    for (int n = 1; n < 100; ++n) {
        file = in_folder(n == 1 ? "ghoulies.lss" : ("ghoulies-" + std::to_string(n) + ".lss").c_str());
        if (!best || file.empty()) break;
        std::error_code ec;
        const bool there = std::filesystem::exists(file, ec) || ec;
        if (there && !as_written(file)) continue;
        *written = there ? platform::atomic_write(file, livesplit_text(*best)) : platform::atomic_create(file, livesplit_text(*best));
        break;
    }
    return utf8_path(file);
}

}  // namespace qilin::host
