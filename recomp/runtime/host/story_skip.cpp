// Skipping the storybook: A three times within a second while a story page
// is up shows a prompt (the game's A button with its bat); A once more while
// it shows skips to the end of the story.
//
// The game runs each part of a scene as a script, by name (the scene
// loader at 0x510E58 copies the name asked for to +0x80, 0x510ED8, and
// zeroes its first byte once it has it, so the rest stays: "id_script_…").
// The storybook's are named …_<n>book (chapter1_scene0_1book, then
// chapter1_scene1_1book, before chapter1_scene1_2playcam, the Grand
// Hallway). The loader's state (+0x104) is 1 while a script runs (3, 4 and
// 5 while one is asked for, loaded and started). When a script is done the
// game sets 0x50E788, and its per-frame update (0x117176) then asks for the
// next script in the scene's order (0x35960, then 0x11EB30): the way every
// story page ends. Skipping sets it for each book script in turn as it runs,
// until a script that isn't a book is asked for; the game does the rest as
// at the end of the story (the loading screen, then play).
//
// The presses are timed by the runtime's clock (clock.hpp), so under
// --virtual-time a scripted skip lands the same way every run.
#include <chrono>
#include <cstdio>
#include <cstring>
#include <deque>

#include "clock.hpp"
#include "host.hpp"

namespace qilin::host {
namespace {

constexpr uint32_t kScriptName = 0x510ED9;      // the script last asked for, after its first byte
constexpr uint32_t kLoaderState = 0x510F5C;     // the scene loader's state (0x510E58 + 0x104): 1 running
constexpr uint32_t kScriptFinished = 0x50E788;  // set: the script is done, the next is asked for
constexpr uint32_t kMessage = 0x4EE1EC, kNextState = 0x584D0;  // the message's state, 0 with none up, and what sets it (comfort.cpp)
constexpr auto kGesture = std::chrono::milliseconds(1000);  // three presses within this
constexpr auto kPromptFor = std::chrono::milliseconds(4000);

using Time = clock::Clock::time_point;

struct State {
    bool held = false;  // A, last frame
    std::deque<Time> presses;
    Time prompt_until{};
    bool skipping = false;
};
State g;

bool story_page_up(const rt::Mem& m) {
    if (rt::ld32(m, host::layout_address(kLoaderState), 0) != 1) return false;
    char name[96] = {};
    for (uint32_t k = 0; k + 1 < sizeof name; ++k)
        if (!(name[k] = char(rt::ld8(m, host::layout_address(kScriptName) + k, 0)))) break;
    const size_t n = std::strlen(name);
    return std::strncmp(name, "id_script_", 10) == 0 && n > 4 && std::strcmp(name + n - 4, "book") == 0;
}

// The page's script is done, with nothing left over it.
void end_page(rt::Context& c, const rt::Mem& m) {
    if (!japan_layout() && rt::ld32(m, kMessage, 0)) {
        const uint32_t esp = c.esp, eax = c.eax, ecx = c.ecx, edx = c.edx;
        call_guest(c, kNextState, {0});
        c.esp = esp, c.eax = eax, c.ecx = ecx, c.edx = edx;
    }
    if (!rt::ld32(m, host::layout_address(kScriptFinished), 0)) rt::st32(m, host::layout_address(kScriptFinished), 1, 0);
}

}  // namespace

bool story_skipping() { return g.skipping; }

bool story_skip_frame(rt::Context& c, bool a_held) {
    const rt::Mem m{c.mem, c.mem_size};
    const Time now = clock::now();
    const bool pressed = a_held && !g.held;
    g.held = a_held;
    if (g.skipping) {
        // Each book script in turn as it runs; a script that isn't a book ends it.
        const uint32_t state = rt::ld32(m, host::layout_address(kLoaderState), 0);
        if (state == 1 && !story_page_up(m)) g.skipping = false;
        else if (state == 1) end_page(c, m);
        return false;
    }
    if (!story_page_up(m)) {
        g.presses.clear();
        g.prompt_until = {};
        return false;
    }
    const bool prompt = now < g.prompt_until;
    if (pressed && prompt) {
        g.skipping = true;
        g.prompt_until = {};
        g.presses.clear();
        std::printf("qilin_run: the story skipped (A three times, then once more)\n");
        end_page(c, m);
        return false;
    }
    if (pressed) {
        g.presses.push_back(now);
        while (!g.presses.empty() && now - g.presses.front() > kGesture) g.presses.pop_front();
        if (g.presses.size() >= 3) {
            g.prompt_until = now + kPromptFor;
            g.presses.clear();
            return true;
        }
    }
    return prompt;
}

}  // namespace qilin::host
