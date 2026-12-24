// What the game waits for between the pieces of play: a scene's file read a
// little at each frame, the opening before the first menu, the book's pages
// turned on the way, and the disc-error screen. Beside the lifted functions
// (rt::before_entry, rt::after_return), which qilin lift hooks from game.hpp's
// kLoadingHooks.
#include <algorithm>
#include <bit>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>

#include "clock.hpp"
#include "host.hpp"
#include "mods.hpp"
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
// room is read ahead and the frame has better uses for its time. A screen that
// is closed and only waits for the scene (state 2) stands still, as 0x12C340
// steps it in states 1 and 3 alone: most of a frame's time at 60 a second.
constexpr uint32_t kReadsDone = 0xE9E60, kReadsLeft = 0x506624, kSceneReading = 0x4DEDAC, kScreen = 0x54632C;
// The first scene of a run, before there is any picture to keep moving, gets
// most of its time (0x510F60: the loader's step, 0 until then).
constexpr uint32_t kLoaderStep = 0x510F60;
constexpr uint32_t kScreenWaits = 2;
constexpr auto kScreenStands = std::chrono::microseconds(12000), kUnderScreen = std::chrono::microseconds(4000), kInPlay = std::chrono::microseconds(1000), kAtTheStart = std::chrono::microseconds(50000);

void read_on(rt::Context& c, const rt::Mem& m) {
    static thread_local bool within = false;
    static bool first_scene = true;
    if (first_scene && rt::ld32(m, kLoaderStep, 0)) first_scene = false;
    if (within || clock::is_virtual()) return;
    const auto* settings = d3d_config().settings;
    if (!settings || settings->frame_rate == platform::Settings::FrameRate::Original) return;
    const uint32_t ret_to = c.ret_to;
    within = true;
    const uint32_t screen = rt::ld32(m, kScreen, 0);
    const auto until = std::chrono::steady_clock::now() + (first_scene ? kAtTheStart : screen == kScreenWaits ? kScreenStands : screen ? kUnderScreen : kInPlay);
    while (rt::ld32(m, kSceneReading, 0) && rt::ld32(m, kReadsLeft, 0) && std::chrono::steady_clock::now() < until) {
        tell_finished_file_reads();
        call_guest(c, kReadsDone, {});
    }
    within = false;
    c.ret_to = ret_to;
}

// ---- The disc-error screen

// 0x32700 ([esp + 4]: the error) draws "There's a problem with the disc" and
// stays there for good. With 0x4DD8F8 set, which the game does as it shuts
// down, it returns at once.
constexpr uint32_t kDiscError = 0x32700, kNoDiscError = 0x4DD8F8;

// Error 2 with "push 2" before the call is no file's: so say the hundred places
// that ask for a resource by its name (0x35E90) and get none. Each goes from
// there to the screen at once, so the look-up's own stack is still below: the
// last it pushed was the record it made (0x35F7C), which begins with the name.
std::string missing_resource(const rt::Context& c, const rt::Mem& m) {
    constexpr uint32_t kRecord = 0x20, kLongest = 0x80;
    const uint32_t from = rt::ld32(m, c.esp, 0);
    if (rt::ld8(m, from - 7, 0) != 0x6A || rt::ld8(m, from - 6, 0) != 2) return {};
    const uint32_t record = rt::ld32(m, c.esp - kRecord, 0);
    std::string name;
    for (uint32_t k = 0; k < kLongest; ++k) {
        const char letter = char(rt::ld8(m, record + k, 0));
        if (!letter) break;
        name += letter;
    }
    return name.starts_with("aid_") ? name : std::string();
}

void disc_error(const rt::Context& c, const rt::Mem& m) {
    if (rt::ld32(m, kNoDiscError, 0)) return;
    const std::string missing = missing_resource(c, m);
    const std::string what = strf("error %u, the file opened last: %s", rt::ld32(m, c.esp + 4, 0), last_disc_file()) +
                             (missing.empty() ? missing : strf(", no file that is loaded has %s (asked for at 0x%X)", missing.c_str(), rt::ld32(m, c.esp, 0)));
    note_event("the game's disc-error screen", what);
    std::fprintf(stderr, "qilin: the game stops at its disc-error screen (%s). A file named above as missing or unreadable is the likely cause: extract the whole disc again.\n",
                 what.c_str());
    mods::disc_error(last_disc_file());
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

// ---- A movie freed while it is read

// 0x1072B0 (eax the movie, which every other use of it is over with) frees
// one. One read into memory whose read isn't done (+0x34) goes round in
// 0xEA850 until it is, for bytes the next lines free: a page of the book left
// as it opened waited for its eight. The read is told as done first, and the
// game goes on as it does with one that was: it closes the file (its object at
// +0x2C: a read pending at +0x110, the handle at +8), then frees the memory.
// Not one whose memory outlives it (+0x38), which the next movie by that name is
// played from.
constexpr uint32_t kFreeMovie = 0x1072B0;

void movie_freed(const rt::Context& c, const rt::Mem& m) {
    const uint32_t movie = c.eax;
    if (!movie || rt::ld32(m, movie + 0x34, 0) || rt::ld32(m, movie + 0x38, 0)) return;
    tell_finished_file_reads();  // one that is done but not told of yet
    const uint32_t file = rt::ld32(m, movie + 0x2C, 0);
    if (file && rt::ld32(m, file + 0x110, 0) == 1) drop_movie_read(rt::ld32(m, file + 8, 0));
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

// ---- The book's animations, with quick_transitions

// Between most scenes a book closes over the last picture and opens on the
// next; nothing but its animation holds the screen once the scene is read.
// The same model turns the pages of the menus, and the pause menu opens and
// closes one. Their steps are the time step times the game's speed at
// 0x4312C4, which is three times as much for these calls, while the book
// moves: where it waits for a button or for the scene, and where a page is
// read, everything goes at its own speed. (A step of 1/30 s becomes one of
// 1/10 s: the animation acts on all it passed.)
constexpr uint32_t kBetweenScenes = 0x12B370, kPageTurn = 0x83D90, kPauseMenu = 0x11CFB0;
constexpr uint32_t kSpeed = 0x4312C4, kStep = 0x5096C0, kPauseState = 0x510CF4;
// A book (0x48260 makes it): not 0 when it has come to its end or its stop;
// 1 while a page of it is read.
constexpr uint32_t kStopped = 0x10, kReading = 0xCC;
// The frames (30 a second) left until the picture goes under the text, of 15.
constexpr uint32_t kUnderText = 0x546348;
constexpr float kQuick = 3;
thread_local uint32_t t_speed = 0, t_quick_speed = 0;  // as it was, and as set here (0: not)
thread_local float t_under_text = 0;

bool book_moves(const rt::Mem& m, uint32_t book) { return book && !rt::ld32(m, book + kStopped, 0) && rt::ld32(m, book + kReading, 0) != 1; }

// 0x12B370 ([esp + 4] the screen: its state at +4, 1 closing, 2 waiting for
// the scene, 3 opening; its book at +0x1034).
bool screen_moves(const rt::Mem& m, uint32_t screen) {
    const uint32_t state = rt::ld32(m, screen + 4, 0);
    return state == 3 || (state == 1 && book_moves(m, rt::ld32(m, screen + 0x1034, 0)));
}
// The pause menu's state: 2 opening, 6 closing, 7 and 9 to another page and back.
bool pause_moves(uint32_t state) { return state == 2 || state == 6 || state == 7 || state == 9; }

void quick_begin(const rt::Context& c, const rt::Mem& m, uint32_t fn) {
    const auto* settings = d3d_config().settings;
    if (!settings || !settings->quick_transitions || t_quick_speed) return;
    const uint32_t screen = fn == kBetweenScenes ? rt::ld32(m, c.esp + 4, 0) : 0;
    const bool moves = fn == kBetweenScenes ? screen_moves(m, screen)
                       : fn == kPageTurn    ? book_moves(m, rt::ld32(m, c.esi + 0x120, 0))
                                            : pause_moves(rt::ld32(m, kPauseState, 0));
    if (!moves) return;
    t_speed = rt::ld32(m, kSpeed, 0);
    const float speed = std::bit_cast<float>(t_speed);
    if (!(speed > 0)) return;
    t_quick_speed = std::bit_cast<uint32_t>(speed * kQuick);
    rt::st32(m, kSpeed, t_quick_speed, 0);
    // The count too, or the book would have closed before it is done. (The
    // game takes the last one off itself: that is when it acts.)
    if (const uint32_t count = rt::ld32(m, kUnderText, 0); fn == kBetweenScenes && rt::ld32(m, screen + 4, 0) == 1 && count > 1) {
        t_under_text += std::clamp(std::bit_cast<float>(rt::ld32(m, kStep, 0)), 0.0f, 0.1f) * 30 * (kQuick - 1);
        const auto more = uint32_t(t_under_text);
        t_under_text -= float(more);
        rt::st32(m, kUnderText, count - std::min(more, count - 1), 0);
    }
}

void quick_end(const rt::Mem& m) {
    const uint32_t set = std::exchange(t_quick_speed, 0);
    if (set && rt::ld32(m, kSpeed, 0) == set) rt::st32(m, kSpeed, t_speed, 0);
}

}  // namespace

bool loading_begin(rt::Context& c, uint32_t fn) {
    const rt::Mem m{c.mem, c.mem_size};
    switch (fn) {
        case kDiscError: disc_error(c, m); return true;
        case kOpenMovie: movie_begin(c, m); return true;
        case kFreeMovie: movie_freed(c, m); return true;
        case kBetweenScenes: case kPageTurn: case kPauseMenu: quick_begin(c, m, fn); return true;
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
        case kBetweenScenes: case kPageTurn: case kPauseMenu: quick_end(m); return true;
        case kDiscError: case kFreeMovie: return true;
        default: return false;
    }
}

}  // namespace qilin::host
