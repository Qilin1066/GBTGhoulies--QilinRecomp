// The clock for a run through the whole story (comfort.run_clock): what is
// counted, what is noted with it, and the file the runs are kept in. No game
// memory here: host/run_clock.cpp reads it. The scenes, their played parts and
// the time counted are those of the scene's clock (scene_clock.hpp).
//
// A run has two times. The played one is the scene clock's, the player in
// control, but it goes on over defeats and scenes begun again: what was lost
// there was lost. The real one is all the time the run's save is played, with
// loading, cutscenes, pages, menus and pauses. It stands while the save isn't:
// the game closed, or left for its first screen. How often that was is kept
// (the sittings).
//
// A run belongs to a save, by its name. It begins with the first page of a new
// story in it and ends as the last part that is played is won.
#pragma once
#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "scene_clock.hpp"

namespace qilin {

// What is noted with a run. `easier`: it does the player's work, or some of
// the run is missing, so the run isn't held up as the best one. The others
// only change its real time.
struct RunNote {
    const char* id;  // in the file: never changed
    const char* words;
    bool easier;
};
inline constexpr RunNote kRunNotes[] = {
    {"fight", "less damage taken, more damage dealt or fighting by itself", true},
    {"buttons", "help with the buttons of the scary scenes", true},
    {"slow", "a slower game", true},
    {"reaper", "more time before the Grim Reaper", true},
    {"gap", "a part played without this clock", true},
    {"cutscenes", "cutscenes or pages of the book skipped", false},
    {"quick", "quicker screens between scenes", false},
    {"mods", "mods in place of the disc's files", true},  // (whatever they change)
    {"ghouls", "other ghouls in the rooms", true},
};
enum RunNotes : uint32_t { kNoteFight = 1, kNoteButtons = 2, kNoteSlow = 4, kNoteReaper = 8, kNoteGap = 16, kNoteCutscenes = 32, kNoteQuick = 64, kNoteMods = 128, kNoteGhouls = 256 };

// The run's times, in milliseconds, as a scene ended.
struct RunSplit {
    std::string scene;  // "chapter2a_scene10"
    uint32_t played = 0, real = 0;
    bool operator==(const RunSplit&) const = default;
};
struct Run {
    std::string save;                      // its name, while the run is under way
    int64_t began = 0, ended = 0;          // seconds since 1970
    double played = 0, real = 0;           // seconds
    uint32_t sittings = 1;
    uint32_t notes = 0;                    // RunNotes
    std::vector<RunSplit> splits;          // in the story's order
    std::vector<std::string> other_notes;  // a newer version's
    std::vector<std::string> unknown;      // ... and its lines, written back as they were

    static uint32_t ms(double seconds) { return uint32_t(std::min(seconds * 1000 + 0.5, 4e9)); }
    bool gap() const { return (notes & kNoteGap) != 0; }
    bool easier() const {
        if (!other_notes.empty()) return true;  // (whatever they are)
        for (size_t k = 0; k < std::size(kRunNotes); ++k)
            if ((notes >> k & 1) && kRunNotes[k].easier) return true;
        return false;
    }
    const RunSplit* split(std::string_view scene) const {
        const auto at = std::ranges::find(splits, scene, &RunSplit::scene);
        return at == splits.end() ? nullptr : &*at;
    }
};

inline constexpr uint32_t kRunsVersion = 1;
inline constexpr size_t kRunsDone = 10, kRunsUnderWay = 8;  // how many are kept
struct RunsKept {
    std::vector<Run> done;       // the least played time first
    std::vector<Run> under_way;  // one for a save, the one begun last at the end
    std::vector<std::string> unknown, sections;  // a newer version's lines before the runs, and its parts of the file
    uint32_t version = kRunsVersion;

    // The run the others are held against: the quickest by its played time that
    // had no help; without one, the quickest that is whole.
    const Run* best() const {
        for (const Run& run : done)
            if (!run.easier()) return &run;
        for (const Run& run : done)
            if (!run.gap()) return &run;
        return nullptr;
    }
    Run* of(std::string_view save) {
        const auto at = std::ranges::find(under_way, save, &Run::save);
        return at == under_way.end() ? nullptr : &*at;
    }
    void give_up(std::string_view save) { std::erase_if(under_way, [&](const Run& run) { return run.save == save; }); }
    void finish(Run run) {
        run.save.clear();
        done.insert(std::ranges::upper_bound(done, run.played, {}, &Run::played), std::move(run));
        // (The best one stays, however many were quicker with help.)
        while (done.size() > kRunsDone) done.erase(&done.back() == best() ? done.end() - 2 : done.end() - 1);
    }
};

// ---- The clock

inline constexpr std::string_view kNewStory = "ghoulies_chapter1_scene0_1book";

// Whether these scripts are the whole story. The game puts others in their
// place for a scene, a page or a chapter played again, and for the challenge
// that is all of the story's rooms in a row, which has none of its pages.
inline bool whole_story(const std::vector<std::string>& scripts) {
    return std::ranges::find(scripts, kNewStory) != scripts.end() &&
           std::ranges::any_of(scripts, [](const std::string& s) { return played_part(s) && s.find("_chapter5_") != std::string::npos; });
}

struct RunEvent {
    enum Kind : uint8_t { None, Begun, Resumed, Split, Done } kind = None;
    uint32_t played = 0, real = 0;
    std::optional<int64_t> behind = {};  // milliseconds behind the best run at this scene's end; below 0: ahead of it
    bool is_best = false;  // Done: this run is the best one now;
    uint32_t best = 0;     // ... if not, the best one's played time, 0 without one
};

class RunClock {
public:
    // Whether `script` ("": none runs) begins with this frame: begin() is then to be called first.
    bool begins(std::string_view script) const { return !script.empty() && (loading_ || script != script_); }

    // `story`: the scripts that go one after another now. `save`: the name of
    // the save played, "" without one; its run then ends as the story is left.
    RunEvent begin(std::string_view script, const std::vector<std::string>& story, std::string_view save, int64_t when, RunsKept& kept) {
        const bool whole = whole_story(story), of_story = whole && !story_scene(script).empty();
        const bool went_on = playing_ && save_ == save;
        if (playing_ && save_.empty() && (!of_story || !save.empty())) kept.give_up(save_), playing_ = false;
        script_ = script, loading_ = false, fresh_ = true;
        part_ = last_ = final_ = done_ = ran_ = false, counted_ = 0;
        story_ = of_story;
        if (whole && script == kNewStory) {
            kept.give_up(save);
            while (kept.under_way.size() >= kRunsUnderWay) kept.under_way.erase(kept.under_way.begin());
            Run& run = kept.under_way.emplace_back();
            run.save = save, run.began = when;
            std::erase(missed_, save);
            save_ = save, playing_ = true, behind_.reset();
            return {RunEvent::Begun};
        }
        Run* const run = save.empty() && !went_on ? nullptr : kept.of(save);
        playing_ = run != nullptr, save_ = save;
        if (!run) return {};
        if (of_story && std::erase(missed_, save)) run->notes |= kNoteGap;
        if (of_story && played_part(script)) begin_part(*run, story);
        if (went_on) {
            fresh_ = false;
            if (of_story && part_) behind_ = behind(kept, *run);
            return {};
        }
        ++run->sittings;
        behind_ = behind(kept, *run);
        return {RunEvent::Resumed, Run::ms(run->played), Run::ms(run->real), behind_};
    }

    // A frame: `played` its length where the player is in control, `real` the
    // time since the last one, `over` the game goes on from the script.
    RunEvent frame(std::string_view script, bool over, double played, double real, uint32_t notes, int64_t when, RunsKept& kept) {
        if (script.empty()) loading_ = true;
        Run* const run = playing_ ? kept.of(save_) : nullptr;
        if (!run) {
            playing_ = false;
            return {};
        }
        if (!std::exchange(fresh_, false)) run->real += real;
        if (script.empty()) return {};
        if (story_) run->notes |= notes;
        if (!part_ || done_) return {};
        run->played += played, counted_ += played;
        // (A part that has only begun isn't over: the word is the last one's. One that the player is never
        // in control of is done as well: without its split every run would lack a scene.)
        ran_ |= !over;
        if (!over || !(ran_ || counted_ > 0)) return {};
        done_ = true;
        if (!last_) return {};
        run->splits.push_back({std::string(story_scene(script)), Run::ms(run->played), Run::ms(run->real)});
        behind_ = behind(kept, *run);
        RunEvent said{RunEvent::Split, run->splits.back().played, run->splits.back().real, behind_};
        if (!final_) return said;
        said.kind = RunEvent::Done;
        Run whole = *run;
        kept.give_up(save_), playing_ = false;
        whole.ended = when;
        const int64_t began = whole.began;
        kept.finish(std::move(whole));
        const Run* const best = kept.best();
        said.is_best = best && best->began == began && best->ended == when;
        if (best && !said.is_best) said.best = Run::ms(best->played);
        return said;
    }
    // A frame that wasn't counted, the clock being off: `story`, it was one of
    // the whole story's. The save's run then lacks something, if it has one.
    void missed(std::string_view script, bool story, std::string_view save) {
        script_ = script, loading_ = script.empty();
        part_ = playing_ = false;
        if (story && played_part(script) && std::ranges::find(missed_, save) == missed_.end()) missed_.emplace_back(save);
    }

    bool playing() const { return playing_; }
    bool in_story() const { return playing_ && story_; }
    const std::string& save() const { return save_; }
    const std::optional<int64_t>& behind() const { return behind_; }  // as the last scene ended

private:
    static std::optional<int64_t> behind(const RunsKept& kept, const Run& run) {
        const Run* const best = run.splits.empty() ? nullptr : kept.best();
        const RunSplit* const then = best ? best->split(run.splits.back().scene) : nullptr;
        return then ? std::optional(int64_t(run.splits.back().played) - int64_t(then->played)) : std::nullopt;
    }
    // A played part begins: its scene and what follows it are still to come
    // (an older save, or chapter 5 begun again), and what came before is done.
    void begin_part(Run& run, const std::vector<std::string>& story) {
        part_ = true;
        const std::string_view scene = story_scene(script_);
        std::vector<std::string_view> before;
        bool here = false;
        std::string_view last, last_of_all;
        for (const std::string& s : story) {
            if (!played_part(s)) continue;
            if (story_scene(s) == scene) here = true, last = s;
            else if (!here && (before.empty() || before.back() != story_scene(s))) before.push_back(story_scene(s));
            last_of_all = s;
        }
        std::erase_if(run.splits, [&](const RunSplit& split) { return std::ranges::find(before, split.scene) == before.end(); });
        if (run.splits.size() < before.size()) run.notes |= kNoteGap;
        last_ = script_ == last, final_ = script_ == last_of_all;
    }

    std::string script_, save_;
    std::vector<std::string> missed_;  // the saves whose story was played with the clock off
    bool loading_ = true, playing_ = false;
    bool fresh_ = false;  // the time up to its first frame isn't the run's
    bool story_ = false, part_ = false, last_ = false, final_ = false, done_ = false;
    bool ran_ = false;  // it was seen running, with the game not going on from it yet
    double counted_ = 0;
    std::optional<int64_t> behind_;
};

// "1:02:03.4", and below an hour the scene clock's "2:03.4"
inline std::string run_words(uint32_t ms) {
    if (ms < 3600000) return clock_words(ms);
    char text[32];
    const uint32_t tenths = ms / 100;
    std::snprintf(text, sizeof text, "%u:%02u:%02u.%u", tenths / 36000, tenths / 600 % 60, tenths / 10 % 60, tenths % 10);
    return text;
}
inline uint32_t apart(int64_t behind) { return uint32_t(std::min<int64_t>(behind < 0 ? -behind : behind, UINT32_MAX)); }

// ---- The file

inline std::string runs_text(const RunsKept& kept) {
    std::string text = "# The runs through the story (comfort.run_clock). Times in milliseconds: the played one, then the real one.\n";
    text += "version = " + std::to_string(kept.version) + "\n";
    const auto lines = [&](const std::vector<std::string>& list) { for (const std::string& line : list) text += line + "\n"; };
    lines(kept.unknown);
    const auto put = [&](const Run& run, const char* head) {
        text += std::string("\n[") + head + "]\n";
        if (!run.save.empty()) text += "save = " + run.save + "\n";
        text += "began = " + std::to_string(run.began) + "\n";
        if (run.ended) text += "ended = " + std::to_string(run.ended) + "\n";
        text += "time = " + std::to_string(Run::ms(run.played)) + " " + std::to_string(Run::ms(run.real)) + "\n";
        text += "sittings = " + std::to_string(run.sittings) + "\n";
        for (size_t k = 0; k < std::size(kRunNotes); ++k)
            if (run.notes >> k & 1) text += std::string("note = ") + kRunNotes[k].id + "\n";
        for (const std::string& note : run.other_notes) text += "note = " + note + "\n";
        for (const RunSplit& s : run.splits) text += "split." + s.scene + " = " + std::to_string(s.played) + " " + std::to_string(s.real) + "\n";
        lines(run.unknown);
    };
    for (const Run& run : kept.done) put(run, "done");
    for (const Run& run : kept.under_way)
        if (!run.save.empty()) put(run, "under way");  // (without a save it can't go on)
    if (!kept.sections.empty()) text += "\n";
    lines(kept.sections);
    return text;
}

// The file as it was kept; nothing where it isn't one any more (empty, or with
// the zeros a computer that lost power leaves). Lines that aren't known are
// kept as they were: a newer version's.
inline std::optional<RunsKept> read_runs(std::string_view text) {
    if (text.empty() || text.find('\0') != std::string_view::npos) return std::nullopt;
    RunsKept kept;
    bool version = false, elsewhere = false;
    Run* run = nullptr;
    const auto number = [](std::string_view digits, auto& value) {
        const auto r = std::from_chars(digits.data(), digits.data() + digits.size(), value);
        return r.ec == std::errc() && r.ptr == digits.data() + digits.size();
    };
    const auto times = [&](std::string_view value, uint32_t& played, uint32_t& real) {
        const size_t space = value.find(' ');
        return space != std::string_view::npos && number(value.substr(0, space), played) && number(value.substr(space + 1), real);
    };
    while (!text.empty()) {
        const size_t end = text.find('\n');
        std::string_view line = text.substr(0, end);
        text = end == std::string_view::npos ? std::string_view() : text.substr(end + 1);
        if (line.ends_with('\r')) line.remove_suffix(1);
        if (line.empty() || line.starts_with('#')) continue;
        if (line.starts_with('[')) {
            run = nullptr, elsewhere = false;
            if (line == "[done]") run = &kept.done.emplace_back();
            else if (line == "[under way]") run = &kept.under_way.emplace_back();
            else kept.sections.emplace_back(line), elsewhere = true;
            continue;
        }
        const size_t equals = line.find(" = ");
        const std::string_view key = line.substr(0, equals), value = equals == std::string_view::npos ? std::string_view() : line.substr(equals + 3);
        uint32_t n = 0, played = 0, real = 0;
        int64_t when = 0;
        if (!run) {
            if (elsewhere) kept.sections.emplace_back(line);
            else if (key == "version" && number(value, n) && n) version = true, kept.version = std::max(n, kRunsVersion);
            else kept.unknown.emplace_back(line);
        } else if (key == "save") {
            run->save = value;
        } else if (key == "began" && number(value, when) && when >= 0) {
            run->began = when;
        } else if (key == "ended" && number(value, when) && when >= 0) {
            run->ended = when;
        } else if (key == "time" && times(value, played, real)) {
            run->played = played / 1000.0, run->real = real / 1000.0;
        } else if (key == "sittings" && number(value, n) && n) {
            run->sittings = n;
        } else if (key == "note" && !value.empty()) {
            const auto* const note = std::ranges::find(kRunNotes, value, [](const RunNote& k) { return std::string_view(k.id); });
            if (note != std::end(kRunNotes)) run->notes |= 1u << (note - std::begin(kRunNotes));
            else run->other_notes.emplace_back(value);
        } else if (key.starts_with("split.") && story_scene(std::string(key.substr(6)) + "_") == key.substr(6) && !run->split(key.substr(6)) && times(value, played, real)) {
            run->splits.push_back({std::string(key.substr(6)), played, real});
        } else {
            run->unknown.emplace_back(line);
        }
    }
    if (!version && kept.done.empty() && kept.under_way.empty()) return std::nullopt;  // (another file's words)
    // A run without its time or its save's name is none; of two for one save, the later one counts.
    std::erase_if(kept.done, [](const Run& r) { return !(r.played > 0); });
    std::erase_if(kept.under_way, [](const Run& r) { return r.save.empty(); });
    std::vector<Run> one_each;
    for (Run& r : kept.under_way) {
        std::erase_if(one_each, [&](const Run& before) { return before.save == r.save; });
        one_each.push_back(std::move(r));
    }
    kept.under_way = std::move(one_each);
    std::ranges::stable_sort(kept.done, {}, &Run::played);
    return kept;
}

// ---- For LiveSplit

// A run as LiveSplit's own splits file (.lss, its XML of version 1.7.0): a
// segment for each scene, the game time being the played one.
inline std::string livesplit_text(const Run& run) {
    const auto time = [](uint32_t ms) {
        char text[40];
        const uint32_t hours = ms / 3600000;
        const int day = hours >= 24 ? std::snprintf(text, sizeof text, "%u.", hours / 24) : 0;
        std::snprintf(text + day, sizeof text - size_t(day), "%02u:%02u:%02u.%03u0000", hours % 24, ms / 60000 % 60, ms / 1000 % 60, ms % 1000);
        return std::string(text);
    };
    const auto both = [&](uint32_t played, uint32_t real) { return "<RealTime>" + time(real) + "</RealTime><GameTime>" + time(played) + "</GameTime>"; };
    const auto date = [](int64_t when) {
        const std::chrono::sys_seconds at{std::chrono::seconds(when)};
        const auto day = std::chrono::floor<std::chrono::days>(at);
        const std::chrono::year_month_day ymd(day);
        const std::chrono::hh_mm_ss clock(at - day);
        char text[96];
        std::snprintf(text, sizeof text, "%02u/%02u/%04d %02d:%02d:%02d", unsigned(ymd.month()), unsigned(ymd.day()), int(ymd.year()), int(clock.hours().count()),
                      int(clock.minutes().count()), int(clock.seconds().count()));
        return std::string(text);
    };
    std::string with;
    for (size_t k = 0; k < std::size(kRunNotes); ++k)
        if (run.notes >> k & 1) with += (with.empty() ? " (with " : ", ") + std::string(kRunNotes[k].words);
    if (!with.empty()) with += ")";
    std::string text = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<Run version=\"1.7.0\">\n  <GameIcon />\n  <GameName>Grabbed by the Ghoulies</GameName>\n  <CategoryName>The story" + with +
                       "</CategoryName>\n  <Metadata>\n    <Run id=\"\" />\n    <Platform usesEmulator=\"False\"></Platform>\n    <Region></Region>\n    <Variables />\n  </Metadata>\n"
                       "  <Offset>00:00:00</Offset>\n  <AttemptCount>1</AttemptCount>\n  <AttemptHistory>\n    <Attempt id=\"1\" started=\"" +
                       date(run.began) + "\" isStartedSynced=\"False\" ended=\"" + date(run.ended) + "\" isEndedSynced=\"False\">" + both(Run::ms(run.played), Run::ms(run.real)) +
                       "</Attempt>\n  </AttemptHistory>\n  <Segments>\n";
    uint32_t played = 0, real = 0;
    for (const RunSplit& s : run.splits) {
        const auto [chapter, scene] = chapter_and_scene(s.scene);
        const std::string took = both(s.played - std::min(played, s.played), s.real - std::min(real, s.real));
        text += "    <Segment>\n      <Name>Chapter " + std::string(chapter) + ", scene " + std::string(scene) + "</Name>\n      <Icon />\n      <SplitTimes>\n        <SplitTime name=\"Personal Best\">" +
                both(s.played, s.real) + "</SplitTime>\n      </SplitTimes>\n      <BestSegmentTime>" + took + "</BestSegmentTime>\n      <SegmentHistory>\n        <Time id=\"1\">" + took +
                "</Time>\n      </SegmentHistory>\n    </Segment>\n";
        played = s.played, real = s.real;
    }
    return text + "  </Segments>\n  <AutoSplitterSettings />\n</Run>\n";
}

// ---- For the screen and the menu's list

struct RunShown {
    std::string played, real;  // "": nothing to show
    std::string behind;        // "-0:03.2" ahead of the best run as the last scene ended, "+0:03.2" behind it
};
struct RunsShown {
    struct Line {
        std::string day;
        std::string played, real;
        uint32_t sittings = 1, notes = 0;
        bool best = false;
    };
    std::vector<Line> done;
    std::vector<std::pair<std::string, RunSplit>> best;  // its scenes: what each took, and the run's times as it ended
    std::optional<Line> now;                             // the run of the save that is played
};

}  // namespace qilin
