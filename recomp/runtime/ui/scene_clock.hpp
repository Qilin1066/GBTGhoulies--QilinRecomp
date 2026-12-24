// How long the player takes for each scene of the story, and their best times
// (comfort.scene_clock): what is counted, when it is a time worth keeping, and
// the file they are kept in. No game memory here: play_tools.cpp reads it.
//
// The game runs a scene as one or more scripts, in the order of its own list:
// "chapter1_scene7_1playcam", "chapter1_scene7_2book", "chapter1_scene7_3playcam".
// Those that end in "playcam" are played, the others are read or watched. The
// time of a scene is that of its played parts together, counted only while the
// player is in control. Beaten, or started again, a part's time goes back to
// what it was as the part began: the best time is that of an attempt that went
// well. A scene entered in its middle (a save made there) has no time to keep.
#pragma once
#include <algorithm>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace qilin {

// "chapter2a_scene10" of "ghoulies_chapter2a_scene10_1playcam"; "" for what
// isn't a scene of the story.
inline std::string_view story_scene(std::string_view script) {
    if (script.starts_with("ghoulies_")) script.remove_prefix(9);
    if (!script.starts_with("chapter")) return {};
    const size_t scene = script.find("_scene");
    if (scene == std::string_view::npos) return {};
    const size_t end = script.find('_', scene + 6);
    return end == std::string_view::npos ? std::string_view() : script.substr(0, end);
}
// A part of the story the player plays (not a page of the book, nor a view of a room).
inline bool played_part(std::string_view script) { return script.ends_with("playcam") && !story_scene(script).empty(); }

// A time in milliseconds; `helped`: with settings that do some of the player's work (run_clock.hpp's notes).
struct SceneTime {
    uint32_t ms = 0;
    bool helped = false;
    constexpr SceneTime(uint32_t time = 0, bool help = false) : ms(time), helped(help) {}
    bool operator==(const SceneTime&) const = default;
    // Whether it takes the place of `best` (0: none). One without help goes before any with it.
    bool better_than(const SceneTime& best) const { return !best.ms || (helped == best.helped ? ms < best.ms : best.helped); }
};
using SceneTimes = std::map<std::string, SceneTime>;  // "chapter2a_scene10": the best

class SceneClock {
public:
    struct Finished {
        std::string scene;
        uint32_t ms = 0;
        bool helped = false;
    };
    // A frame of the script `script` ("" while none runs), with `story` the
    // scripts in the story's order. `seconds`: the frame's length, 0 while the
    // player isn't in control. `finished`: the game has gone on from it. Gives
    // the scene and its time once, as a scene played from its start is done.
    // `helped`: the settings do some of the player's work in this frame.
    std::optional<Finished> frame(std::string_view script, const std::vector<std::string>& story, double seconds, bool finished, bool helped = false) {
        if (script.empty()) {  // between two scripts, or the same one loading again
            loading_ = true, missed_ = false;
            return std::nullopt;
        }
        if (loading_ || missed_ || script != part_) begin(script, story);
        if (missed_ && !part_.empty()) whole_ = false;
        loading_ = missed_ = false;
        if (part_.empty() || done_) return std::nullopt;
        now_ += seconds;
        if (seconds > 0) helped_ |= helped;
        if (!finished || !(now_ > from_)) return std::nullopt;  // (a part that has only begun isn't over: the word is the last one's)
        done_ = true;
        if (!last_ || !whole_) return std::nullopt;
        return Finished{std::string(story_scene(part_)), ms(), helped_};
    }
    // A frame of `script` that wasn't counted, the clock being off. Turned on
    // again in the middle of a part, it doesn't know the part's time: that is
    // no time for the scene, until the part is loaded again. Nor for the
    // part after one played (again) in that while.
    void missed(std::string_view script) {
        part_.clear(), missed_ = true;
        if (played_part(script) && (done_ || script != before_)) before_.clear();
    }
    bool running() const { return !part_.empty(); }
    bool whole() const { return whole_; }  // played from the scene's start
    bool goes_on() const { return from_ > 0; }  // the part that runs isn't the scene's first
    uint32_t ms() const { return uint32_t(std::min(now_ * 1000 + 0.5, 4e9)); }
    std::string scene() const { return std::string(story_scene(part_)); }

private:
    void begin(std::string_view script, const std::vector<std::string>& story) {
        part_.clear();  // (a page, a view, a menu, a challenge: no clock, and the scene's time waits)
        if (!played_part(script)) return;
        // Its place among the scene's played parts.
        std::string_view previous, last;
        bool found = false;
        for (const std::string& s : story) {
            if (!played_part(s) || story_scene(s) != story_scene(script)) continue;
            if (s == script) found = true;
            else if (!found) previous = s;
            last = s;
        }
        if (found && previous.empty()) {
            now_ = from_ = 0, whole_ = true, helped_ = helped_from_ = false;
        } else if (script == before_ && !done_) {
            now_ = from_, helped_ = helped_from_;  // the same part again
        } else if (found && before_ == previous && done_) {
            from_ = now_, helped_from_ = helped_;  // on from the part before
        } else {
            now_ = from_ = 0, whole_ = false, helped_ = helped_from_ = false;
        }
        part_ = before_ = script;
        last_ = found && script == last;
        done_ = false;
    }

    std::string part_, before_;  // the played part that runs ("": none), and the last one that did
    double now_ = 0, from_ = 0;  // seconds: the scene's so far, and as the part began
    bool loading_ = true, missed_ = false, done_ = false, whole_ = false, last_ = false;
    bool helped_ = false, helped_from_ = false;  // ... with help so far, and as the part began
};

// "1:23.4"
inline std::string clock_words(uint32_t ms) {
    char text[32];
    const uint32_t tenths = ms / 100;
    std::snprintf(text, sizeof text, "%u:%02u.%u", tenths / 600, tenths / 10 % 60, tenths % 10);
    return text;
}

// The file: a line for each scene, "chapter2a_scene10 = 83421", with " with
// help" after a time that had some (a version that doesn't know it leaves that
// line out). Lines that aren't one are left out.
inline constexpr std::string_view kWithHelp = " with help";
inline SceneTimes read_scene_times(std::string_view text) {
    SceneTimes times;
    while (!text.empty()) {
        const size_t end = text.find('\n');
        std::string_view line = text.substr(0, end);
        text = end == std::string_view::npos ? std::string_view() : text.substr(end + 1);
        if (line.ends_with('\r')) line.remove_suffix(1);
        const size_t equals = line.find(" = ");
        if (equals == std::string_view::npos) continue;
        const std::string_view scene = line.substr(0, equals), number = line.substr(equals + 3);
        uint32_t ms = 0;
        const auto r = std::from_chars(number.data(), number.data() + number.size(), ms);
        const std::string_view after = r.ec == std::errc() ? number.substr(size_t(r.ptr - number.data())) : std::string_view();
        if (r.ec != std::errc() || (!after.empty() && after != kWithHelp) || !ms) continue;
        if (story_scene(std::string(scene) + "_") != scene) continue;
        times[std::string(scene)] = SceneTime(ms, !after.empty());
    }
    return times;
}
inline std::string scene_times_text(const SceneTimes& times) {
    std::string text = "# The best time for each scene of the story (comfort.scene_clock), in milliseconds.\n";
    for (const auto& [scene, time] : times) text += scene + " = " + std::to_string(time.ms) + std::string(time.helped ? kWithHelp : "") + "\n";
    return text;
}

// "2a" and "10" of "chapter2a_scene10", for a list; and that list's order.
inline std::pair<std::string_view, std::string_view> chapter_and_scene(std::string_view scene) {
    const size_t at = scene.find("_scene");
    if (!scene.starts_with("chapter") || at == std::string_view::npos) return {};
    return {scene.substr(7, at - 7), scene.substr(at + 6)};
}
inline std::vector<std::pair<std::string, SceneTime>> in_story_order(const SceneTimes& times) {
    std::vector<std::pair<std::string, SceneTime>> list(times.begin(), times.end());
    std::ranges::stable_sort(list, [](const auto& a, const auto& b) {
        const auto [ca, sa] = chapter_and_scene(a.first);
        const auto [cb, sb] = chapter_and_scene(b.first);
        if (ca != cb) return ca < cb;
        return sa.size() != sb.size() ? sa.size() < sb.size() : sa < sb;
    });
    return list;
}
}  // namespace qilin
