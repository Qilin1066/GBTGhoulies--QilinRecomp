// The story played as Amber (the settings' play_as_amber), as the game's own
// last challenge has it, beside the lifted originals (rt::before_entry,
// rt::after_return).
//
// In that challenge the game runs the story with Amber in Cooper's place: a mark
// of the save's or bit 0x200000 of 0x50EA9C says so. The functions that ask are
// few, and each gets the answer here only while it runs: other code asks the
// same bit whether to keep the challenge's score, and must not see it.
//
// Who is played is asked in 0x123A30: 1 is Cooper, 2 Amber, 3 the cook, 0 where
// the script isn't among the four with someone of their own. It is asked as a
// scene's files are read, as its actor is made, by the scenes where buttons are
// pressed, and by the cutscenes, which take Amber's model for Cooper's where she
// is played. All must hear the same in one scene, since only the one's files are
// read: so the setting counts as a scene's files are read (0x124420). The story
// pages of the book have models of their own and keep Cooper.
#include <cstdint>
#include <string_view>
#include <utility>

#include "host.hpp"
#include "settings.hpp"

namespace qilin::host {
namespace {

constexpr uint32_t kSceneFiles = 0x124420, kWho = 0x123A30, kMapFigure = 0x46F40, kHead = 0x576D0, kVoice = 0x57B00;
constexpr uint32_t kScript = 0x510E58, kFlags = 0x50EA9C, kAsAmber = 0x200000, kAmber = 2;
constexpr std::string_view kStory = "aid_script_ghoulies_chapter";

thread_local bool t_amber = false;   // in the scene whose files were read last
thread_local bool t_marked = false;  // the bit is set here, for the call under way

bool wanted() {
    const auto* s = d3d_config().settings;
    return s && s->play_as_amber && s->frame_rate != platform::Settings::FrameRate::Original && !japan_layout();
}

bool in_story(const rt::Mem& m) {
    for (uint32_t k = 0; k < kStory.size(); ++k)
        if (rt::ld8(m, kScript + k, 0) != uint8_t(kStory[k])) return false;
    return true;
}

void mark(const rt::Mem& m, bool amber) {
    const uint32_t flags = rt::ld32(m, kFlags, 0);
    if (!amber || flags & kAsAmber) return;
    rt::st32(m, kFlags, flags | kAsAmber, 0);
    t_marked = true;
}

void unmark(const rt::Mem& m) {
    if (std::exchange(t_marked, false)) rt::st32(m, kFlags, rt::ld32(m, kFlags, 0) & ~kAsAmber, 0);
}

}  // namespace

bool play_as_begin(rt::Context& c, uint32_t fn) {
    const rt::Mem m{c.mem, c.mem_size};
    switch (fn) {
        case kSceneFiles: t_amber = wanted() && in_story(m); return true;
        case kMapFigure: mark(m, wanted()); return true;  // (the map comes before its scene, and after a save is chosen)
        case kHead: case kVoice: mark(m, t_amber); return true;
        case kWho: return true;
        default: return false;
    }
}

bool play_as_end(rt::Context& c, uint32_t fn) {
    switch (fn) {
        case kWho: if (t_amber && !c.eax) c.eax = kAmber; return true;  // (the cook's scene stays the cook's)
        case kMapFigure: case kHead: case kVoice: unmark({c.mem, c.mem_size}); return true;
        case kSceneFiles: return true;
        default: return false;
    }
}

}  // namespace qilin::host
