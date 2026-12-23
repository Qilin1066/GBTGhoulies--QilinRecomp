// What the game waits for between the pieces of play: a scene's file read a
// little at each frame, the opening before the first menu, and the disc-error
// screen. Beside the lifted functions (rt::before_entry, rt::after_return),
// which qilin lift hooks from game.hpp's kLoadingHooks.
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>

#include "clock.hpp"
#include "host.hpp"
#include "settings.hpp"
#include "strf.hpp"
#include "trouble.hpp"

namespace qilin::host {
namespace {

// ---- A scene's file

// 0xE9E60, once a frame, looks which reads are done (0x506624: how many
// aren't), and what was waiting for one asks for the next 128 KB. The DVD
// needed longer than a frame for that many, but a disk has them at once: a
// scene's 5 MB took 38 frames whatever it was read from. So while a scene's
// file is being read (0x4DEDAC) it looks again, for a few milliseconds: more
// with a screen between scenes up (0x54632C: its state) than in play, where a
// room is read ahead and the frame has better uses for its time.
constexpr uint32_t kReadsDone = 0xE9E60, kReadsLeft = 0x506624, kSceneReading = 0x4DEDAC, kScreen = 0x54632C;
// The first scene of a run, before there is any picture to keep moving, gets
// most of its time (0x510F60: the loader's step, 0 until then).
constexpr uint32_t kLoaderStep = 0x510F60;
constexpr auto kUnderScreen = std::chrono::microseconds(4000), kInPlay = std::chrono::microseconds(1000), kAtTheStart = std::chrono::microseconds(50000);

void read_on(rt::Context& c, const rt::Mem& m) {
    static thread_local bool within = false;
    static bool first_scene = true;
    if (first_scene && rt::ld32(m, kLoaderStep, 0)) first_scene = false;
    if (within || clock::is_virtual()) return;
    const auto* settings = d3d_config().settings;
    if (!settings || settings->frame_rate == platform::Settings::FrameRate::Original) return;
    const uint32_t ret_to = c.ret_to;
    within = true;
    const auto until = std::chrono::steady_clock::now() + (first_scene ? kAtTheStart : rt::ld32(m, kScreen, 0) ? kUnderScreen : kInPlay);
    while (rt::ld32(m, kSceneReading, 0) && rt::ld32(m, kReadsLeft, 0) && std::chrono::steady_clock::now() < until) call_guest(c, kReadsDone, {});
    within = false;
    c.ret_to = ret_to;
}

// ---- The disc-error screen

// 0x32700 ([esp + 4]: the error) draws "There's a problem with the disc" and
// stays there for good. With 0x4DD8F8 set, which the game does as it shuts
// down, it returns at once.
constexpr uint32_t kDiscError = 0x32700, kNoDiscError = 0x4DD8F8;

void disc_error(const rt::Context& c, const rt::Mem& m) {
    if (rt::ld32(m, kNoDiscError, 0)) return;
    const std::string what = strf("error %u, the file opened last: %s", rt::ld32(m, c.esp + 4, 0), last_disc_file());
    note_event("the game's disc-error screen", what);
    std::fprintf(stderr, "qilin: the game stops at its disc-error screen (%s). A file named above as missing or unreadable is the likely cause: extract the whole disc again.\n",
                 what.c_str());
}

// ---- A movie that can't be opened

// 0x1071A0 opens a movie (its name and flags on the stack) and returns its
// object, or that screen for a file that is missing or damaged. A movie read
// into memory first and found damaged then is only marked as ended (+0x28),
// and its users go on without it; so they do here with an object made as
// that one is left: no Bink (+8), nothing to free (+0x34, +0x38), last in
// the list that starts at 0x50E0B4.
constexpr uint32_t kOpenMovie = 0x1071A0, kMovies = 0x50E0B4, kAllocate = 0xF72D0, kMovieSize = 0x3C;
thread_local uint32_t t_no_disc_error = 0, t_movie_name = 0, t_movie_flags = 0;

void movie_begin(const rt::Context& c, const rt::Mem& m) {
    t_movie_name = rt::ld32(m, c.esp + 4, 0), t_movie_flags = rt::ld32(m, c.esp + 8, 0);
    t_no_disc_error = rt::ld32(m, kNoDiscError, 0);
    rt::st32(m, kNoDiscError, 1, 0);
}

void movie_end(rt::Context& c, const rt::Mem& m) {
    rt::st32(m, kNoDiscError, t_no_disc_error, 0);
    if (c.eax) return;
    std::string name;
    for (uint32_t at = t_movie_name; name.size() < 64; ++at) {
        const char letter = char(rt::ld8(m, at, 0));
        if (!letter) break;
        name += letter;
    }
    note_event("a movie left out", name);
    std::fprintf(stderr, "qilin: the movie %s is missing or damaged: the game goes on without it\n", name.c_str());
    const uint32_t ret_to = c.ret_to;
    call_guest(c, kAllocate, {kMovieSize});
    c.ret_to = ret_to;
    const uint32_t movie = c.eax;
    if (!movie) return;
    for (uint32_t k = 0; k < kMovieSize; k += 4) rt::st32(m, movie + k, 0, 0);
    rt::st32(m, movie + 0x10, t_movie_flags, 0);
    rt::st32(m, movie + 0x28, 1, 0);
    rt::st32(m, movie + 0x34, 1, 0);
    rt::st32(m, movie + 0x38, 1, 0);
    uint32_t last = kMovies;
    while (const uint32_t next = rt::ld32(m, last + 4, 0)) last = next;
    rt::st32(m, last + 4, movie, 0);
    rt::st32(m, movie, last, 0);
}

// ---- The opening

// 0x1431B0 tells the opening sequence (0x80CB0, its one caller) whether Start
// or A was just pressed, which takes it to the book where a save is picked.
// With skip_intro it says so by itself, once a run, as soon as the opening
// runs (0x510F5C: the scene loader's state, 1) with no screen over it. The
// opening the game goes back to when nobody plays is left alone.
constexpr uint32_t kStartPressed = 0x1431B0, kLoaderState = 0x510F5C;
bool g_opening_over = false;

void opening(rt::Context& c, const rt::Mem& m) {
    if (g_opening_over) return;
    const auto* settings = d3d_config().settings;
    if (c.eax || !settings || !settings->skip_intro) {
        g_opening_over = true;
        return;
    }
    if (rt::ld32(m, kLoaderState, 0) != 1 || rt::ld32(m, kScreen, 0)) return;
    g_opening_over = true;
    c.eax = 1;
}

}  // namespace

bool loading_begin(rt::Context& c, uint32_t fn) {
    const rt::Mem m{c.mem, c.mem_size};
    switch (fn) {
        case kDiscError: disc_error(c, m); return true;
        case kOpenMovie: movie_begin(c, m); return true;
        case kReadsDone: case kStartPressed: return true;
        default: return false;
    }
}

bool loading_end(rt::Context& c, uint32_t fn) {
    const rt::Mem m{c.mem, c.mem_size};
    switch (fn) {
        case kReadsDone: read_on(c, m); return true;
        case kOpenMovie: movie_end(c, m); return true;
        case kStartPressed: opening(c, m); return true;
        case kDiscError: return true;
        default: return false;
    }
}

}  // namespace qilin::host
