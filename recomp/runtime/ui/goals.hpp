// Goals (comfort.goals), which the console's game never had: what they are,
// when one is reached, and the file they are kept in. No game memory here:
// host/goals.cpp reads it, once a frame.
//
// Each goal is a number that has to be reached by something counted, so that
// one rule does for all: the chapters done, the books, the hits with a thing,
// the scenes that went without a hit. What the save tells (chapters, books,
// medals) is the best any one save had; the rest adds up over all of them, one
// file for the data folder, whoever plays.
#pragma once
#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "bonus_books.hpp"
#include "scene_clock.hpp"

namespace qilin {

// With which of the player's settings a goal doesn't count, as they do its work.
enum class GoalFair { Always, Fight, Buttons, Speed };
struct Goal {
    const char* id;    // in the file: never changed
    const char* name;
    const char* what;
    const char* count;  // what is counted, and how many are needed
    uint32_t needs;
    GoalFair fair;
    const char* group;  // the heading over it, on the first of each group
};
inline constexpr Goal kGoals[] = {
    {"chapter1", "Through the gates", "Finish chapter 1.", "chapters", 1, GoalFair::Always, "The story"},
    {"chapter2", "Upstairs, downstairs", "Finish chapter 2.", "chapters", 2, GoalFair::Always, nullptr},
    {"chapter3", "Fresh air", "Finish chapter 3.", "chapters", 3, GoalFair::Always, nullptr},
    {"chapter4", "One very short chapter", "Finish chapter 4.", "chapters", 4, GoalFair::Always, nullptr},
    {"story", "Safely home", "Finish the story.", "chapters", 5, GoalFair::Always, nullptr},
    {"books10", "Something to read", "Find 10 bonus books.", "books", 10, GoalFair::Always, nullptr},
    {"books50", "Half a library", "Find 50 bonus books.", "books", 50, GoalFair::Always, nullptr},
    {"books100", "Librarian", "Find all 100 bonus books.", "books", 100, GoalFair::Always, nullptr},
    {"medal1", "First of its kind", "Win a medal in a bonus challenge.", "medals", 1, GoalFair::Always, "Challenges"},
    {"gold1", "It glitters", "Win a gold medal, or better.", "golds", 1, GoalFair::Always, nullptr},
    {"platinum1", "Better than gold", "Win a platinum medal.", "platinums", 1, GoalFair::Always, nullptr},
    {"medals20", "A full cabinet", "Win a medal in each of the 20 challenges.", "medals", 20, GoalFair::Always, nullptr},
    {"golds20", "Heavy with gold", "Win gold or better in each of the 20 challenges.", "golds", 20, GoalFair::Always, nullptr},
    {"run", "All in one go", "Win a medal for the run of all the challenges.", "run", 1, GoalFair::Always, nullptr},
    {"unhurt1", "Not a scratch", "Finish a scene without being hurt, with five ghouls or more beaten in it.", "unhurt", 1, GoalFair::Fight, "Skill"},
    {"unhurt10", "Untouchable", "Do that ten times.", "unhurt", 10, GoalFair::Fight, nullptr},
    {"quick", "In a hurry", "Finish a scene in less than two minutes, with ten ghouls or more beaten in it.", "quick", 1, GoalFair::Fight, nullptr},
    {"burst", "Clearing the room", "Beat five ghouls within ten seconds.", "bursts", 1, GoalFair::Fight, nullptr},
    {"buttons1", "Steady nerves", "Come through a scary scene with every button right.", "buttons", 1, GoalFair::Buttons, nullptr},
    {"buttons10", "Nothing scares me", "Do that ten times.", "buttons", 10, GoalFair::Buttons, nullptr},
    {"reaper", "Not today", "Finish a scene with the Grim Reaper after you.", "reaper", 1, GoalFair::Speed, nullptr},
    {"again", "Never give up", "Finish a scene that beat you three times.", "again", 1, GoalFair::Always, nullptr},
    {"weapons10", "Whatever is at hand", "Hit ghouls with 10 different things.", "weapons", 10, GoalFair::Always, "Things of the house"},
    {"weapons40", "The whole inventory", "Hit ghouls with 40 different things.", "weapons", 40, GoalFair::Always, nullptr},
    {"furniture", "Interior decorator", "Hit ghouls with 5 different pieces of furniture.", "furniture", 5, GoalFair::Always, nullptr},
    {"food", "Food fight", "Hit ghouls with 5 different kinds of food.", "food", 5, GoalFair::Always, nullptr},
    {"brush", "Unhygienic", "Hit a ghoul with a toilet brush.", "brush", 1, GoalFair::Always, nullptr},
    {"bread", "Stale bread", "Hit a ghoul with a French stick.", "bread", 1, GoalFair::Always, nullptr},
    {"fish", "Something fishy", "Hit a ghoul with a swordfish.", "fish", 1, GoalFair::Always, nullptr},
    {"broken", "Bull in a china shop", "Break things worth 5,000 in one scene.", "broken", 5000, GoalFair::Always, nullptr},
    {"broken_all", "The bill, please", "Break things worth 25,000 in all.", "broken_all", 25000, GoalFair::Always, nullptr},
    {"ghouls100", "Ghoul grabber", "Beat 100 ghouls.", "ghouls", 100, GoalFair::Always, "Ghouls"},
    {"ghouls1000", "The ghouls grab back", "Beat 1,000 ghouls.", "ghouls", 1000, GoalFair::Always, nullptr},
    {"imps", "Pest control", "Beat 100 imps of any kind.", "imps", 100, GoalFair::Always, nullptr},
    {"skeletons", "Bone collector", "Beat 50 skeletons.", "skeletons", 50, GoalFair::Always, nullptr},
    {"zombies", "Back to bed", "Beat 50 zombies.", "zombies", 50, GoalFair::Always, nullptr},
    {"mummies", "Unwrapped", "Beat 25 mummies.", "mummies", 25, GoalFair::Always, nullptr},
    {"haunted", "Furniture that fights back", "Beat 25 pieces of haunted furniture.", "haunted", 25, GoalFair::Always, nullptr},
    {"chickens", "Fowl play", "Beat 10 vampire chickens.", "chickens", 10, GoalFair::Always, nullptr},
    {"kinds", "Know your ghouls", "Beat eight different kinds of ghoul.", "kinds", 8, GoalFair::Always, nullptr},
};
inline constexpr size_t kGoalCount = std::size(kGoals);

// What is said after the goal's own line.
inline const char* fair_words(GoalFair fair) {
    switch (fair) {
        case GoalFair::Fight: return "Not with less damage taken, more damage dealt, fighting by itself or a slower game.";
        case GoalFair::Buttons: return "Not with more time for the buttons, buttons that press themselves, wrong ones or failing off, or a slower game.";
        case GoalFair::Speed: return "Not with a slower game.";
        case GoalFair::Always: break;
    }
    return nullptr;
}

// The numbers of the game's kinds of actors and things ("objTag_...").
inline constexpr uint32_t kActorKinds = 61, kFirstThing = 119, kLastThing = 233;
struct GhoulKind {
    const char* count;
    uint32_t first, last;
};
inline constexpr GhoulKind kGhoulKinds[] = {{"haunted", 16, 21}, {"hunchbacks", 22, 22}, {"imps", 23, 29}, {"medusas", 31, 31}, {"mummies", 34, 35}, {"pirates", 36, 37},
                                            {"skeletons", 52, 53}, {"spiders", 54, 54}, {"vampires", 56, 56}, {"chickens", 57, 57}, {"warlocks", 58, 58}, {"zombies", 60, 60}};
inline const GhoulKind* ghoul_kind(uint32_t actor) {
    for (const GhoulKind& k : kGhoulKinds)
        if (actor >= k.first && actor <= k.last) return &k;
    return nullptr;
}
// The bath, chair, chest of drawers, hat stand, ironing board, mirror, picnic and snooker table, sofas, lamps, stool, table, television;
inline constexpr uint32_t kFurniture[] = {125, 137, 139, 171, 172, 179, 187, 204, 205, 206, 211, 212, 216, 217, 218};
// the burger, cake, Christmas pudding, egg, French stick, bowl of fruit, garlic, joint of meat, pumpkin, swordfish.
inline constexpr uint32_t kFood[] = {132, 133, 134, 140, 151, 152, 161, 162, 164, 173, 198, 213};
inline constexpr uint32_t kToiletBrush = 219, kFrenchStick = 161, kSwordfish = 213;

// ---- What is kept

inline constexpr uint32_t kGoalsVersion = 1;
struct GoalsKept {
    std::map<std::string, int64_t, std::less<>> reached;  // by the goal's id: when (seconds since 1970), 0 for one that was reached before the goals were on
    std::map<std::string, uint32_t, std::less<>> counts;
    std::set<uint32_t> things;                            // those ghouls were hit with
    std::vector<std::string> unknown;                     // a newer version's lines, written back as they were
    uint32_t version = kGoalsVersion;

    uint32_t value(std::string_view count) const {
        const auto of = [&](const auto& list) { return uint32_t(std::ranges::count_if(list, [&](uint32_t t) { return things.contains(t); })); };
        if (count == "weapons") return uint32_t(things.size());
        if (count == "furniture") return of(kFurniture);
        if (count == "food") return of(kFood);
        if (count == "brush") return things.contains(kToiletBrush);
        if (count == "bread") return things.contains(kFrenchStick);
        if (count == "fish") return things.contains(kSwordfish);
        if (count == "kinds") return uint32_t(std::ranges::count_if(kGhoulKinds, [&](const GhoulKind& k) { return counts.contains(k.count); }));
        const auto at = counts.find(count);
        return at == counts.end() ? 0 : at->second;
    }
    void add(std::string_view count, uint32_t n = 1) {
        if (!n) return;
        uint32_t& c = counts[std::string(count)];
        c = n > UINT32_MAX - c ? UINT32_MAX : c + n;
    }
    bool most(std::string_view count, uint32_t n) {
        if (n <= value(count)) return false;
        counts[std::string(count)] = n;
        return true;
    }
    // The goals that are reached now and weren't, marked as reached at `when`.
    std::vector<const Goal*> newly(int64_t when) {
        std::vector<const Goal*> now;
        for (const Goal& goal : kGoals)
            if (value(goal.count) >= goal.needs && reached.try_emplace(goal.id, when).second) now.push_back(&goal);
        return now;
    }
};

inline std::string goals_text(const GoalsKept& kept) {
    std::string text = "# The goals reached and what counts towards them (comfort.goals). A time of 0: reached before.\n";
    text += "version = " + std::to_string(kept.version) + "\n";
    for (const auto& [id, when] : kept.reached) text += "reached." + id + " = " + std::to_string(when) + "\n";
    for (const auto& [name, n] : kept.counts) text += "count." + name + " = " + std::to_string(n) + "\n";
    for (const uint32_t t : kept.things) text += "thing." + std::to_string(t) + " = 1\n";
    for (const std::string& line : kept.unknown) text += line + "\n";
    return text;
}

// The file as it was kept; nothing where it isn't one any more (empty, or with
// the zeros a computer that lost power leaves). Lines that can't be read are
// kept as a newer version's are: whatever they were, they aren't lost.
inline std::optional<GoalsKept> read_goals(std::string_view text) {
    if (text.empty() || text.find('\0') != std::string_view::npos) return std::nullopt;
    GoalsKept kept;
    bool version = false;
    const auto number = [](std::string_view digits, auto& value) {
        const auto r = std::from_chars(digits.data(), digits.data() + digits.size(), value);
        return r.ec == std::errc() && r.ptr == digits.data() + digits.size();
    };
    while (!text.empty()) {
        const size_t end = text.find('\n');
        std::string_view line = text.substr(0, end);
        text = end == std::string_view::npos ? std::string_view() : text.substr(end + 1);
        if (line.ends_with('\r')) line.remove_suffix(1);
        if (line.empty() || line.starts_with('#')) continue;
        const size_t equals = line.find(" = ");
        const std::string_view key = line.substr(0, equals), value = equals == std::string_view::npos ? std::string_view() : line.substr(equals + 3);
        int64_t when = 0;
        uint32_t n = 0;
        if (key == "version" && number(value, n) && n) {
            version = true, kept.version = std::max(n, kGoalsVersion);
        } else if (key.starts_with("reached.") && key.size() > 8 && number(value, when) && when >= 0) {
            kept.reached.try_emplace(std::string(key.substr(8)), when);
        } else if (key.starts_with("count.") && key.size() > 6 && number(value, n)) {
            uint32_t& c = kept.counts[std::string(key.substr(6))];
            c = std::max(c, n);
        } else if (key.starts_with("thing.") && value == "1" && number(key.substr(6), n) && n >= kFirstThing && n <= kLastThing) {
            kept.things.insert(n);
        } else {
            kept.unknown.emplace_back(line);
        }
    }
    if (!version && kept.reached.empty() && kept.counts.empty() && kept.things.empty()) return std::nullopt;  // (another file's words)
    return kept;
}

// ---- What the save tells

// How many chapters are done, with `script` the one the save goes on from
// ("ghoulies_chapter2a_scene10_1playcam").
inline uint32_t chapters_done(std::string_view script) {
    if (script == "ghoulies_chapter5_scene13_3book") return 5;  // (what a story that is over is left at)
    const std::string_view name = chapter_and_scene(story_scene(script)).first;
    for (const StoryChapter& c : kStoryChapters)
        if (c.name == name) return uint32_t(name[0] - '1');
    return 0;
}

// ---- What is done in a scene

// The player's settings that do a goal's work.
struct GoalHelp {
    bool fight = false;  // GoalFair::Fight
    bool slow = false;   // GoalFair::Speed
};
struct GoalLook {
    std::string script;    // the one that runs, "" while none does
    bool over = false;     // the game goes on from it
    bool free = false;     // the player is in control
    double seconds = 0;    // the frame's length
    uint32_t defeats = 0;  // in this scene, so far
    bool reaper = false;   // he is there
    bool hurt = false;     // the player has lost health since the last frame
    GoalHelp help;
    // As the game counts them, from the script's start on:
    std::array<uint32_t, kActorKinds> beaten{};  // by the player, of each kind
    uint32_t thing_hits = 0;                     // the player's, with a thing
    uint32_t hits_taken = 0;
    uint32_t broken = 0;                         // what the things broken are worth
    uint32_t held = 0;                           // the kind of thing in the player's hand, 0: none
};

class GoalScenes {
public:
    // Returns whether anything was counted.
    bool frame(const GoalLook& now, const std::vector<std::string>& story, GoalsKept& kept) {
        const auto done = clock_.frame(now.script, story, now.free ? now.seconds : 0, now.over);
        if (now.script.empty()) {
            loading_ = true;
            return false;
        }
        bool any = false;
        if (loading_ || now.script != script_) {
            // (The game's counts begin with the script; those there were as the goals were turned on aren't counted.)
            begin(now.script);
            before_ = now;
        }
        time_ += now.seconds;
        const auto more = [](uint32_t n, uint32_t was) { return n >= was ? n - was : n; };
        uint32_t beaten = 0;
        for (uint32_t k = 0; k < kActorKinds; ++k) {
            const uint32_t n = more(now.beaten[k], before_.beaten[k]);
            const GhoulKind* const kind = n ? ghoul_kind(k) : nullptr;
            if (!kind) continue;
            beaten += n, any = true;
            kept.add(kind->count, n), kept.add("ghouls", n);
        }
        if (now.help.fight || now.help.slow) burst_.clear();
        else for (uint32_t k = 0; k < std::min(beaten, 5u); ++k) burst_.push_back(time_);
        while (burst_.size() > 5) burst_.pop_front();
        if (burst_.size() == 5 && burst_.back() - burst_.front() <= 10) kept.add("bursts"), burst_.clear();
        // A thing thrown hits after it has left the hand.
        if (now.held >= kFirstThing && now.held <= kLastThing) held_ = now.held, held_at_ = time_;
        if (more(now.thing_hits, before_.thing_hits) && held_ && time_ - held_at_ <= 3) any |= kept.things.insert(held_).second;
        if (const uint32_t n = more(now.broken, before_.broken)) kept.add("broken_all", n), sum_.broken += n, any = true;
        any |= kept.most("broken", sum_.broken);
        sum_.beaten += beaten;
        sum_.hurt |= now.hurt || now.hits_taken != before_.hits_taken;
        sum_.reaper |= now.free && now.reaper;
        sum_.help.fight |= now.help.fight, sum_.help.slow |= now.help.slow;
        defeats_ = std::max(defeats_, now.defeats);
        before_ = now;
        if (!done) return any;
        const bool fight = !sum_.help.fight && !sum_.help.slow;
        if (fight && !sum_.hurt && sum_.beaten >= 5) kept.add("unhurt"), any = true;
        if (fight && done->ms < 120000 && sum_.beaten >= 10) kept.add("quick"), any = true;
        if (sum_.reaper && !sum_.help.slow) kept.add("reaper"), any = true;
        if (defeats_ >= 3) kept.add("again"), any = true;
        return any;
    }
    void forget() { *this = {}; }

private:
    struct Sum {
        uint32_t beaten = 0, broken = 0;
        bool hurt = false, reaper = false;
        GoalHelp help;
    };
    // A scene's parts add up, and a part begun again goes back to what there was before it, as the clock does.
    void begin(std::string_view script) {
        const bool part = clock_.running();
        if (!part) {
            // (A page of the book between two parts keeps the scene's; a challenge has its own.)
            if (story_scene(script).empty()) sum_ = from_ = {}, defeats_ = 0, part_.clear();
        } else if (!clock_.goes_on()) {
            if (script != part_) defeats_ = 0;
            sum_ = from_ = {};
        } else if (script == part_) {
            sum_ = from_;
        } else {
            from_ = sum_;
        }
        if (part) part_ = script;
        script_ = script, loading_ = false;
        burst_.clear(), held_ = 0;
    }

    SceneClock clock_;
    std::string script_, part_;  // the one that runs, and the last part that was played
    bool loading_ = true;
    Sum sum_, from_;             // the scene's so far, and as the part began
    GoalLook before_;
    double time_ = 0, held_at_ = 0;
    uint32_t held_ = 0, defeats_ = 0;
    std::deque<double> burst_;   // when the last ghouls were beaten
};

// A scene in which buttons are pressed in time, looked at each time the game
// has worked it out.
struct ButtonsLook {
    uint32_t scene = 0, state = 0, pressed = 0, needed = 0;
    float locked = 0;     // seconds for which a wrong button shuts the right ones out
    bool helped = false;  // GoalFair::Buttons
};
class GoalButtons {
public:
    // True once, as one is over with every button right.
    bool look(const ButtonsLook& now) {
        const bool awaits = now.state == 5 || now.state == 6;
        if (awaits) {
            if (now.scene != scene_ || now.pressed < pressed_) scene_ = now.scene, clean_ = true, locked_ = now.locked;
            if (now.locked > locked_ || now.helped) clean_ = false;
            locked_ = now.locked, pressed_ = now.pressed;
            return false;
        }
        const bool was = std::exchange(scene_, 0u) == now.scene && now.scene;
        pressed_ = 0;
        return was && clean_ && now.locked <= locked_ && now.state == 8 && now.needed && now.pressed == now.needed;
    }

private:
    uint32_t scene_ = 0, pressed_ = 0;
    float locked_ = 0;
    bool clean_ = false;
};

// For the menu's list.
struct GoalShown {
    const Goal* goal = nullptr;
    bool reached = false;
    std::string when;    // the day, "" for one reached before the goals were on
    uint32_t have = 0;
};

}  // namespace qilin
