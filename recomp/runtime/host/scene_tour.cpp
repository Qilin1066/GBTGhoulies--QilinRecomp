// Visiting scenes (--visit): a developer's way into any of the game's rooms,
// for hidden runs that look at pictures and logs. Off unless asked for.
//
// The game runs each part of a scene as a script, asked for by name: 0x11EB30
// copies the name (in eax) to the scene loader and clears what is left of the
// scene before; it is what the game calls to go on to the next scene, to start
// one from its lists and to go back to its opening (0x11EAD0). It only writes
// the loader's globals, so it can be called between two frames. Each scene
// asked for is left to run for so many frames, then the next one is asked for.
//
// No save is loaded, and the run's hard disk is one of its own, emptied each
// time (run.cpp), as a self test's is: a player's saves are out of reach.
#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <system_error>
#include <vector>

#include "clock.hpp"
#include "host.hpp"
#include "input.hpp"
#include "path.hpp"
#include "settings.hpp"
#include "strf.hpp"

namespace qilin::host {
namespace {

constexpr uint32_t kAskForScript = 0x11EB30;   // eax: the script's name; one argument, as every caller gives it: 1
constexpr uint32_t kScriptName = 0x510ED9;     // the script last asked for, after its first byte (story_skip.cpp)
constexpr uint32_t kLoaderState = 0x510F5C;    // 1: a script runs; 3 to 5: one is asked for, loaded and started
constexpr uint32_t kCutscene = 0x4E1C34, kMessage = 0x4EE1EC, kHeld = 0x50E768, kSceneMode = 0x51248C, kModeInPlay = 0x30F144;  // (comfort.cpp)
constexpr uint32_t kStory = 0x511B64;          // (play_tools.cpp)
constexpr uint32_t kReadsLeft = 0x506624, kSceneReading = 0x4DEDAC, kScreen = 0x54632C;  // (loading.cpp)
constexpr uint32_t kPageText = 0x546328 + 0x3044;  // a chapter's page's text on that screen: its state first, 2 while it waits for A
constexpr std::string_view kPrefix = "aid_script_";
constexpr uint32_t kFrames = 300, kGiveUp = 1200;  // frames in a scene; frames until one asked for has to run
// Frames here are the console's, thirtieths of a second on the runtime's
// clock: at 60 or more a second a list and its presses last as long.

struct Visit {
    std::string name;  // without kPrefix
    uint32_t frames = kFrames;
};
struct Tour {
    std::vector<Visit> visits;
    size_t next = 0;
    bool asked = false, running = false;
    bool left = false;     // its frames are over, the next one waits for the loader
    clock::Clock::time_point from{};
    uint32_t since = 0;    // frames since it was asked for, or runs (from)
    std::string moved_to;  // the scene the game went on to by itself
    uint32_t played = 0;   // frames with the player in control
    bool press_a = false, press_start = false;
    uint32_t stands = 0;   // a message up (1), a cutscene (2), the player held (4), as the sound log last had it
};
Tour g;

std::string script_name(const rt::Mem& m) {
    std::string name = "a";  // (the loader zeroes the first byte once it has it)
    for (uint32_t k = 0; k < 126; ++k) {
        const char ch = char(rt::ld8(m, layout_address(kScriptName) + k, 0));
        if (!ch) break;
        name += ch;
    }
    return name.starts_with(kPrefix) ? name.substr(kPrefix.size()) : name;
}

// At once in the log, which a run that is ended or crashes would lose.
template <typename... T>
void say(const char* format, const T&... values) {
    const std::string line = strf(format, values...);
    std::printf("qilin_run: visit: %s\n", line.c_str());
    std::fflush(stdout);
    note_sound_log(line);
}

// The story's scene after this one (0x511B64: their names, 0x80 bytes each); "" if it has none.
std::string next_in_story(const rt::Mem& m, const std::string& name) {
    uint32_t at = rt::ld32(m, layout_address(kStory), 0);
    bool here = false;
    for (uint32_t k = 0; at && k < 512; ++k, at += 0x80) {
        std::string s;
        for (uint32_t n = 0; n < 127; ++n) {
            const char ch = char(rt::ld8(m, at + n, 0));
            if (!ch) break;
            s += ch;
        }
        if (!s.starts_with(kPrefix)) break;
        s = s.substr(kPrefix.size());
        if (here) return s;
        here = s == name;
    }
    return {};
}

// Numbers in a name by their value: scene2 before scene10.
bool in_order(std::string_view a, std::string_view b) {
    const auto digit = [](char ch) { return ch >= '0' && ch <= '9'; };
    size_t i = 0, k = 0;
    while (i < a.size() && k < b.size()) {
        if (digit(a[i]) && digit(b[k])) {
            uint32_t x = 0, y = 0;
            i = size_t(std::from_chars(a.data() + i, a.data() + a.size(), x).ptr - a.data());
            k = size_t(std::from_chars(b.data() + k, b.data() + b.size(), y).ptr - b.data());
            if (x != y) return x < y;
        } else if (a[i] != b[k]) {
            return a[i] < b[k];
        } else {
            ++i, ++k;
        }
    }
    return a.size() - i < b.size() - k;
}

void ask_for(rt::Context& c, const std::string& name) {
    const rt::Mem m{c.mem, c.mem_size};
    const std::string whole = std::string(kPrefix) + name;
    const uint32_t esp = c.esp, eax = c.eax, ecx = c.ecx, edx = c.edx;
    c.esp -= 256;  // the name on the guest's stack, as the game's callers have it
    for (size_t k = 0; k <= whole.size(); ++k) rt::st8(m, c.esp + uint32_t(k), uint8_t(whole.c_str()[k]), 0);
    c.eax = c.esp;
    call_guest(c, layout_address(kAskForScript), {1});
    c.esp = esp, c.eax = eax, c.ecx = ecx, c.edx = edx;
}

}  // namespace

bool set_scene_tour(std::string_view list, const std::filesystem::path& disc, std::string* why) {
    // The scripts on the disc: bundles/aid_script/<name>.bnl.
    std::vector<std::string> scripts;
    std::error_code ec;
    for (std::filesystem::directory_iterator at(existing_any_case(disc / "bundles" / "aid_script"), ec), end; !ec && at != end; at.increment(ec))
        if (at->path().extension() == ".bnl") scripts.push_back(utf8_path(at->path().stem()));
    if (scripts.empty()) {
        *why = "the scenes are listed from an extracted disc's folder, and " + utf8_path(disc) + " has none";
        return false;
    }
    std::ranges::sort(scripts, in_order);
    std::vector<Visit> visits;
    while (!list.empty()) {
        const size_t comma = list.find(',');
        std::string_view item = list.substr(0, comma);
        list = comma == std::string_view::npos ? std::string_view() : list.substr(comma + 1);
        uint32_t frames = kFrames;
        if (const size_t slash = item.find('/'); slash != std::string_view::npos) {
            const std::string_view n = item.substr(slash + 1);
            const auto r = std::from_chars(n.data(), n.data() + n.size(), frames);
            if (r.ec != std::errc() || r.ptr != n.data() + n.size() || !frames) {
                *why = strf("\"%.*s\" isn't SCENE[/FRAMES]", int(item.size()), item.data());
                return false;
            }
            item = item.substr(0, slash);
        }
        const size_t before = visits.size();
        for (const std::string& s : scripts) {
            const std::string_view name = s;
            const std::string_view in_game = name.starts_with("ghoulies_") ? name.substr(9) : name;
            if (!item.empty() && (item == "all" || in_game.starts_with(item))) visits.push_back({s, frames});
        }
        if (visits.size() == before) {
            *why = strf("no scene's name starts with \"%.*s\"", int(item.size()), item.data());
            return false;
        }
    }
    if (visits.empty()) {
        *why = "it needs a scene";
        return false;
    }
    g = {};
    g.visits = std::move(visits);
    // A controller for scene_tour_presses, where --press gives none.
    return (scripted_ports() & 1u) || set_input_script("scene:4000000000:back", why);
}

uint32_t scene_tour_number() { return uint32_t(g.next) + 1; }
uint64_t scene_tour_frame_number() { return g.running ? g.since : UINT64_MAX; }

// Now and then: A between two scenes, which a chapter's first page waits for,
// and under a message; with skip_cutscenes, Start in a cutscene.
platform::PadState scene_tour_presses(platform::PadState s) {
    if (g.asked && g.since % 20 < 4) {
        if (g.press_a) s.analog[platform::kPadA] = 255;
        if (g.press_start) s.buttons |= 0x10;
    }
    return self_play_presses(s);
}

bool scene_tour_frame(rt::Context& c) {
    if (g.visits.empty()) return true;
    const rt::Mem m{c.mem, c.mem_size};
    const uint32_t state = rt::ld32(m, layout_address(kLoaderState), 0);
    const auto tick = clock::now();
    const uint32_t before = g.since;
    g.since = uint32_t(std::chrono::duration_cast<std::chrono::milliseconds>(tick - g.from).count() * 30 / 1000);
    // (What the player may do, as comfort.cpp has it.)
    const bool message = rt::ld32(m, layout_address(kMessage), 0) != 0, cutscene = rt::ld32(m, layout_address(kCutscene), 0) != ~0u;
    if (g.running && state == 1 && !message && !cutscene && !rt::ld32(m, layout_address(kHeld), 0) &&
        rt::ld8(m, layout_address(kModeInPlay) + rt::ld32(m, layout_address(kSceneMode), 0), 0))
        g.played += g.since - before;
    if (const uint32_t stands = uint32_t(message) | uint32_t(cutscene) << 1 | uint32_t(rt::ld32(m, layout_address(kHeld), 0) != 0) << 2; stands != g.stands) {
        g.stands = stands;
        note_sound_log(strf("frame %u:%s%s%s%s", g.since, message ? " a message" : "", cutscene ? " a cutscene" : "", stands & 4 ? " held" : "", stands ? "" : " in play"));
    }
    // (The bonus pictures' page is up before its script runs, and A leaves it.)
    const bool pictures = g.asked && !g.left && g.visits[g.next].name.ends_with("unlockableart");
    g.press_a = (!g.running || g.left || (message && !device_script_on())) && !pictures;  // (--devices answers a message itself)
    g.press_start = g.running && cutscene && !message && d3d_config().settings && d3d_config().settings->skip_cutscenes;
    const std::string now = state == 1 ? script_name(m) : std::string();
    if (g.running) {
        Visit& v = g.visits[g.next];
        if (self_playing()) {
            const auto over = [&](const char* how) { g.left = true, g.press_a = true, self_play_ends(how); };
            if (!g.left) switch (self_play_frame(c)) {
                case SelfPlay::OutOfTime:
                    self_play_report();
                    g.visits.clear();
                    return false;
                case SelfPlay::Stuck: over("STUCK"); break;
                case SelfPlay::Over: over("over"); break;  // (a challenge: said there)
                case SelfPlay::GoesOn: break;
            }
            if (!g.left && !now.empty() && now != v.name) {
                // Won: the game goes on by itself, and so does the visit.
                self_play_ends(v.name.ends_with("book") ? "read" : "won");
                if (g.next + 1 < g.visits.size() && g.visits[g.next + 1].name == now) ++g.next;
                else v.name = now;
                self_play_scene(now);
                g.from = tick, g.since = g.played = 0;
                return true;
            }
            if (!g.left && g.since >= v.frames) over("given up");
            if (!g.left) return true;
        }
        if (g.moved_to.empty() && !now.empty() && now != v.name) {
            g.moved_to = now;
            say("%s went on to %s after %u frames", v.name.c_str(), now.c_str(), g.since);
        }
        if (g.since < v.frames && !self_playing()) return true;
        if (!g.left) say("%s left at frame %llu, played for %u", v.name.c_str(), (unsigned long long)frames_shown(), g.played);
        g.left = true;  // (a chapter's page the game went on to waits for A before the loader is free)
    } else if (g.asked) {
        const Visit& v = g.visits[g.next];
        if (now == v.name) {
            say("%s runs at frame %llu, %u after it was asked for", v.name.c_str(),
                        (unsigned long long)frames_shown(), g.since);
            g.running = true, g.from = tick, g.since = 0;
            self_play_scene(v.name);
            return true;
        }
        if (g.since < kGiveUp) return true;
        const uint32_t text = rt::ld32(m, layout_address(kPageText), 0);
        const char* const why = rt::ld32(m, layout_address(kSceneReading), 0) || rt::ld32(m, layout_address(kReadsLeft), 0) ? "its files are still being read"
                                : rt::ld32(m, layout_address(kScreen), 0) == 1 && text && rt::ld32(m, text, 0) == 2         ? "a chapter's page waits for A"
                                                                                                                            : "its files are read";
        say("%s didn't start in %u frames (the loader's state is %u: %s)", v.name.c_str(), kGiveUp, state, why);
    } else if (state != 1) {
        g.from = tick, g.since = 0;
        return true;  // the game's own first scene isn't there yet
    }
    if (state != 1 && g.since < (g.left ? g.visits[g.next].frames : 0) + kGiveUp) return true;  // (not while the game loads another by itself)
    // Under a message the screen between scenes isn't drawn, and keeps black
    // for the room's last picture (story_skip.cpp): A (press_a) ends it first.
    if (g.left && message && state == 1 && g.since < g.visits[g.next].frames + kGiveUp / 4) return true;
    if (g.asked) ++g.next;
    if (self_playing() && g.next && g.next == g.visits.size()) {  // the story's next
        const Visit last = g.visits.back();
        if (const std::string next = next_in_story(m, last.name); !next.empty()) g.visits.push_back({next, last.frames});
    }
    if (g.next >= g.visits.size()) {
        self_play_report();
        say("all %zu done", g.visits.size());
        g.visits.clear();
        return false;
    }
    ask_for(c, g.visits[g.next].name);
    g.asked = true, g.running = g.left = false, g.from = tick, g.since = g.played = 0;
    g.moved_to.clear();
    return true;
}

}  // namespace qilin::host
