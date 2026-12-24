// The rooms' cutscenes fast while Start is held (comfort.fast_cutscenes). The
// game lets Start skip the book's pages alone; in the rooms it can't be done,
// as what a scene does on its way (doors, ghouls bursting in, the camera
// handed back) is what the room goes on from. So nothing is left out: the
// scene plays whole, sooner.
//
// A script waits for the camera's way (0x4EFE0), for sounds and speech, for
// animations and for messages. They keep together because the whole machine
// runs faster, not the game in it: a frame of the game's follows the last at
// once, each is told the console's step of a 30th of a second, and the
// runtime's clock (clock.hpp), which the sound, the waits and the timers go
// by, is moved on by as much (d3d.cpp, fast_pacing). Not a longer step: the
// game holds that to a twelfth of a second, and things would go through each
// other. The sound is mixed as ever, so a line ends when it would and whoever
// waits for it hears so, but nothing of it is played (dsound.cpp).
//
// The scenes: the script's part is a cutscene (its kind at 0x51248C is 1) or
// a cutscene's camera is on (0x4E1C34 isn't -1). Not the book's pages (kind 3),
// which Start skips, a scary scene with its buttons, a film with sound, a
// message, the pause menu (the loader's state is 6 then), the game's error
// dialog or photo mode, nor once the scene is over and the next is loaded. The
// walk into a room is one, though it holds nobody and the scene's mode may be
// one of play by then (docs/runtime.md, "How the game stands"). There is no
// hook, and nothing is written into the game.
#include <algorithm>
#include <array>
#include <cstdint>

#include "clock.hpp"
#include "fast_hold.hpp"
#include "host.hpp"
#include "input.hpp"
#include "settings.hpp"

namespace qilin::host {
namespace {

// As in play_tools.cpp and comfort.cpp:
constexpr uint32_t kAskedFor = 0x510ED8, kLoaderState = 0x510F5C, kScriptDone = 0x50E788, kGoesOn = 0x50E78C;
constexpr uint32_t kSceneMode = 0x51248C, kMessage = 0x4EE1EC, kPauseMenu = 0x510CE8, kLevelOn = 0x5493E0, kCutscene = 0x4E1C34, kErrorDialog = 0x4DE9AC;
constexpr uint32_t kModeCutscene = 1, kModeBook = 3;

std::array<FastHold, platform::Input::kPorts> g_holds;
bool g_fast = false;
uint64_t g_buttons = 0;  // the frame after the last one with a scary scene; 0: none yet

bool wanted_at_all() {
    const platform::Settings* const s = d3d_config().settings;
    return s && s->fast_cutscenes && !japan_layout();
}

}  // namespace

void fast_scene_buttons() { g_buttons = frames_shown() + 1; }

bool cutscene_in_room(const rt::Mem& m) {
    if (rt::ld32(m, kLoaderState, 0) != 1 || rt::ld8(m, kAskedFor, 0) || rt::ld32(m, kScriptDone, 0) || rt::ld32(m, kGoesOn, 0)) return false;
    if (!rt::ld32(m, kLevelOn, 0) || rt::ld32(m, kErrorDialog, 0) || rt::ld32(m, kMessage, 0) || rt::ld32(m, kPauseMenu, 0) || photo_mode_on()) return false;
    const uint32_t mode = rt::ld32(m, kSceneMode, 0);
    if (mode == kModeBook || (mode != kModeCutscene && rt::ld32(m, kCutscene, 0) == ~0u)) return false;
    return !(g_buttons && frames_shown() - (g_buttons - 1) <= 2) && !film_heard();
}

void hold_for_fast(const rt::Mem& m, uint32_t port, platform::PadState& s) {
    if (port >= g_holds.size()) return;
    if (!wanted_at_all()) {
        g_holds[port] = {};
        return;
    }
    if (g_holds[port].look(clock::now(), frames_shown(), s.buttons & platform::kPadStart, cutscene_in_room(m))) s.buttons |= platform::kPadStart;
    else s.buttons = uint16_t(s.buttons & ~platform::kPadStart);
}

bool fast_scene_frame(const rt::Mem& m, bool menu_open) {
    const uint64_t frame = frames_shown();
    g_fast = wanted_at_all() && !menu_open && std::ranges::any_of(g_holds, [&](const FastHold& h) { return h.wanted(frame); }) && cutscene_in_room(m);
    return g_fast;
}

bool fast_scene_on() { return g_fast; }

}  // namespace qilin::host
