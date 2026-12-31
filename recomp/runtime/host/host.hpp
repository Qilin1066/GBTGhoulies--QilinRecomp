// The runtime's host side: guest memory layout, the registry of native
// replacements for code that isn't lifted (kernel, XAPI, CRT, D3D and the
// other XDK libraries: HLE), and helpers for writing them.
//
// Lifted code reaches unlifted code through rt::call_unlifted: direct calls
// to a stub, indirect calls the function table doesn't know, and kernel
// imports, whose thunk slots hold 0x80000000 | ordinal. call_unlifted runs the
// registered replacement; there's no fallback, so anything not registered
// stops the game with a report naming it and its caller.
#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <initializer_list>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "../ui/bonus_books.hpp"
#include "../ui/room_rules.hpp"
#include "../ui/goals.hpp"
#include "../ui/run_clock.hpp"
#include "../ui/medal_reach.hpp"
#include "guest.hpp"
#include "spoken_text.hpp"

namespace qilin::platform {
class Window;
class Input;
class AudioOut;
struct Settings;
struct PadState;
}

namespace qilin::host {

// ---- Guest memory: RAM flat from address 0. 64 MB is the retail Xbox's;
// qilin_run --ram-mb raises it (the game reads the size from
// GlobalMemoryStatus and works with more). The top 128 KB holds the kernel's
// data-export objects and the main thread's KPCR and KTHREAD; the main
// stack sits below that, and the rest above the image is the guest's to
// allocate.
inline constexpr uint32_t kRetailRamMb = 64;
inline constexpr uint32_t kMaxRamMb = 1024;  // guest pointers stay below 0x80000000, where the kernel's addresses start
struct MemoryMap {
    uint32_t ram_size;
    uint32_t kernel_data() const { return ram_size - 0x10000; }  // objects behind the kernel's data exports, 256 bytes each
    uint32_t kpcr() const { return ram_size - 0x20000; }          // the main thread's processor control region (fs)
    uint32_t kthread() const { return kpcr() + 0x1000; }
    uint32_t stack_top() const { return kpcr(); }                // the main thread's stack grows down from here
    static constexpr uint32_t kStackSize = 1u << 20;
    uint32_t stack_bottom() const { return stack_top() - kStackSize; }
};
const MemoryMap& memory_map();
void set_memory_map(MemoryMap m);
inline constexpr uint32_t kReturnSentinel = 0xFFFFFFF0u;  // return address of the outermost call

// ---- Kernel exports (third_party/nxdk/xboxkrnl.exe.def).
struct KernelExport {
    uint16_t ordinal;
    const char* name;
    uint16_t arg_bytes;  // stdcall: what the callee pops
    bool data;           // a variable, not a function: its thunk slot gets the variable's address
    bool fastcall;
};
const KernelExport* kernel_export(uint32_t ordinal);  // nullptr if unknown
const KernelExport* kernel_export(std::string_view name);
inline constexpr uint32_t kernel_addr(uint32_t ordinal) { return 0x80000000u | ordinal; }

// ---- Replacements.
using HleFn = void (*)(rt::Context&);
void register_hle(uint32_t guest_addr, const char* name, HleFn fn);
size_t hle_count();

// stdcall: argument i (from 0) is at [esp + 4 + 4i]; returning pops the
// return address into ret_to and the callee's arguments, as `ret n` does.
uint32_t arg(const rt::Context& c, int i);
// Calls a lifted guest function (cdecl) from the runtime, e.g. a callback the
// game registered; esp is restored afterwards.
void call_guest(rt::Context& c, uint32_t fn, std::initializer_list<uint32_t> args);
void ret(rt::Context& c, uint32_t eax, uint32_t arg_bytes);

// ---- Guest virtual memory (the kernel's Nt*VirtualMemory and Mm*
// contiguous allocations) over the RAM between the end of the image and the
// main stack. As on the Xbox: 4 KB pages, reservations on 64 KB boundaries,
// pages committed inside a reservation, committed pages zeroed. The address
// space is flat (guest address = RAM offset), so a reservation is backed by
// RAM from the start; "committed" is bookkeeping, which the statistics and
// NtQueryVirtualMemory report.
class VirtualMemory {
public:
    static constexpr uint32_t kPage = 0x1000, kGranularity = 0x10000;
    static constexpr uint32_t kMemCommit = 0x1000, kMemReserve = 0x2000, kMemFree = 0x10000, kMemPrivate = 0x20000;
    struct Info {
        uint32_t base, allocation_base, allocation_protect, size, state, protect, type;
    };
    // lo, hi: 64 KB aligned. host_backed: the range is the guest's virtual
    // memory, whose host pages are made accessible on commit and given
    // back on decommit and release (commit_guest_pages, free_guest_pages).
    void init(uint8_t* ram, uint32_t lo, uint32_t hi, bool host_backed = false);
    // Reserves `size` bytes (rounded up to pages) at `base` (rounded down to
    // 64 KB), covering every page of the original base/size range. If base
    // is 0, choose anywhere free, lowest first or highest first.
    // Returns the base, or 0 if that range isn't free.
    // lowest/highest bound the whole reservation (contiguous allocations' limits).
    uint32_t reserve(uint32_t base, uint32_t size, uint32_t protect, bool top_down, uint32_t align = kGranularity,
                     uint32_t lowest = 0, uint32_t highest = 0xFFFFFFFFu);
    // Commits pages of one reservation, zeroing those not already committed.
    bool commit(uint32_t base, uint32_t size, uint32_t protect);
    bool decommit(uint32_t base, uint32_t size);
    bool release(uint32_t base);                         // a whole reservation, by its base
    std::optional<Info> query(uint32_t addr) const;      // nullopt outside the managed range
    uint32_t region_size(uint32_t base) const;           // a reservation's size, 0 if base isn't one
    uint32_t lo() const { return lo_; }
    uint32_t hi() const { return hi_; }
    uint64_t committed_bytes() const { return committed_; }
    uint64_t uncommitted_bytes(uint32_t base, uint32_t size) const;  // in [base, base + size), of one reservation
    uint64_t reserved_bytes() const { return reserved_; }

private:
    struct Region {
        uint32_t size, protect;
        std::vector<uint32_t> page_protect;  // 0: reserved only
    };
    uint8_t* ram_ = nullptr;
    uint32_t lo_ = 0, hi_ = 0;
    bool host_backed_ = false;
    uint64_t committed_ = 0;  // bytes in committed pages, kept as they change: every contiguous allocation asks (physical_room)
    uint64_t reserved_ = 0;   // bytes in regions_, as well
    std::map<uint32_t, Region> regions_;
    // Where the last searches from the top ended, by how many pages they were
    // for: no free place of `bytes` or more, at `align` or coarser, below
    // `limit`, begins higher than `start` (release raises it).
    struct Searched {
        uint64_t bytes = 0, align = 0, limit = 0, start = 0;  // bytes 0: none yet
    };
    std::array<Searched, 6> searched_{};
    const std::pair<const uint32_t, Region>* find(uint32_t addr) const;
};
// RAM: what the image, the main stack and the kernel leave, for the
// title's contiguous memory (reservations here are physical pages).
VirtualMemory& vm();
// The title's virtual memory, above RAM (NtAllocateVirtualMemory): its
// address space costs nothing, its committed pages come out of RAM.
VirtualMemory& virtual_memory();
// Whether `bytes` more of RAM can be used: the RAM range's size, less its
// reservations and the virtual memory's committed pages.
bool physical_room(uint64_t bytes);
// Says on the console that a guest allocation found no room (what, its size).
void out_of_memory(const char* what, uint32_t bytes);

// The replacements for Ghoulies' XAPI, registered by address (xapi.cpp).
void register_xapi();
// Natively replaced game functions with latent bugs (game_fixes.cpp).
void register_game_fixes();
// The projected shadows' fixes beside two lifted functions (game_fixes.cpp):
// whether fn is one of them.
bool shadow_fix_begin(rt::Context& c, uint32_t fn);
bool shadow_fix_end(rt::Context& c, uint32_t fn);
// The same for what goes by the frame in the scenes and their characters (time_world.cpp).
bool time_world_begin(rt::Context& c, uint32_t fn);
bool time_world_end(rt::Context& c, uint32_t fn);
// What the game's shakes, broken pieces, keys and sparks do by the frame made
// to go by time, beside the lifted functions (time_actors.cpp): whether fn is
// one of them.
bool time_actors_begin(rt::Context& c, uint32_t fn);
bool time_actors_end(rt::Context& c, uint32_t fn);
// The camera brought round by the game as fast as on the console: around
// 0x78840, which is comfort.cpp's (time_actors.cpp).
void camera_round_begin(const rt::Mem& m, uint32_t controller);
void camera_round_end(const rt::Mem& m);
// Shaking free, flickering lights, impact sounds, the shimmer and the health
// roulette made to go by time, beside the lifted functions (time_ui.cpp):
// whether fn is one of them.
bool time_ui_begin(rt::Context& c, uint32_t fn);
bool time_ui_end(rt::Context& c, uint32_t fn);
// Curtains drawn open or shut and the menus' pictures fading in made to go by
// time, beside the lifted functions (time_more.cpp): whether fn is one of them.
bool time_more_begin(rt::Context& c, uint32_t fn);
bool time_more_end(rt::Context& c, uint32_t fn);
// The [comfort] settings, beside the lifted functions they act at
// (comfort.cpp): whether fn is one of them. The frame's start isn't, though
// the game's speed is set there: time_actors.cpp has it too.
bool comfort_begin(rt::Context& c, uint32_t fn);
bool comfort_end(rt::Context& c, uint32_t fn);
// Whether keys and mouse are played with: the camera a mouse turns is left to it only then.
void comfort_by_keys(bool keys);
// Amber in Cooper's place through the story, beside the lifted functions that
// ask who is played (play_as.cpp): whether fn is one of them.
bool play_as_begin(rt::Context& c, uint32_t fn);
bool play_as_end(rt::Context& c, uint32_t fn);
// A scene's file read without waiting for frames, a movie that can't be opened
// left out, and the opening skipped, beside the lifted functions
// (loading.cpp): whether fn is one of them.
bool loading_begin(rt::Context& c, uint32_t fn);
bool loading_end(rt::Context& c, uint32_t fn);
// The heaviest loops of a scene's first frame done natively, in place of the
// lifted functions' own (scene_start.cpp): whether fn is one of them.
bool scene_start_begin(rt::Context& c, uint32_t fn);
bool scene_start_end(rt::Context& c, uint32_t fn);
// Small loops of that frame, each function whole (scene_setup.cpp): whether it
// was done, its return with it; if not, nothing was touched.
bool scene_setup_instead(rt::Context& c, uint32_t fn);
// The unpacking of the game's files likewise (unpack.cpp).
bool unpack_begin(rt::Context& c, uint32_t fn);
bool unpack_end(rt::Context& c, uint32_t fn);
// The cloths' heaviest loops done natively likewise (cloth.cpp).
bool cloth_begin(rt::Context& c, uint32_t fn);
bool cloth_end(rt::Context& c, uint32_t fn);
// A constant 0x64820 chooses the floor's cells by (`edge`, the game's at `address`).
float shadow_cell_edge(uint32_t address, float edge);
// The casters whose shadows the last scene drew, a line each, for a capture.
std::string shadow_report(rt::Context& c);
// Nanoseconds spent reading the game's files since the last call (the long-frame log's).
uint64_t take_file_read_ns();
// The files the game wrote are closed on a thread of their own (a close can
// wait seconds on an antivirus); this waits for every close and save-history
// copy under way, before the process ends (shutdown_player).
void finish_file_work();
// The disc's file the game opened last ("" before the first), for a crash's
// report: a plain buffer, so nothing locks.
const char* last_disc_file();
// The same from a fault handler or a crash, where nothing may lock: waits up
// to two seconds for that work, which another thread is doing, to be done; a
// save that waits for the disk is tried again meanwhile.
void settle_file_work();

// ---- A fault's report (guest_ram.cpp), for the handlers there and in crash.cpp.
// The lifted function a host code address is in: the guest address of the
// nearest one at or before `pc`, and how far past its start `pc` is; 0 if
// there's none near. Set by run.cpp, which is linked with the generated code.
inline uint32_t (*g_lifted_function_at)(uintptr_t pc, uintptr_t* offset) = nullptr;
// Lines for the report into `out` (at most `size` bytes; the count written):
// the code that faulted, as an offset in the program and as the game's
// function, then the guest's registers and thread. No locks, no allocation.
size_t describe_fault(char* out, size_t size, uintptr_t pc);
#if !defined(_WIN32)
uintptr_t fault_pc(const void* ucontext);  // the instruction a signal's third argument names, 0 if unknown
#endif
// Direct3D (d3d.cpp), over the Vulkan renderer.
struct D3dConfig {
    std::string dump_dir;     // write each presented frame there as frame_NNNNN.png (--dump-frames)
    uint64_t dump_every = 1;  // with dump_dir, only every this many frames (--dump-every)
    uint64_t max_frames = 0;  // stop after this many frames, 0 for never (--frames)
    int gpu = -1;             // Vulkan device index, -1 for the best one (--gpu)
    std::string pipeline_cache;  // the renderer's compiled pipelines between runs, in the data directory
    platform::Window* window = nullptr;  // where frames are shown; none with --headless
    platform::Input* input = nullptr;    // controllers, whose events the window's pump passes on
    platform::Settings* settings = nullptr;  // ghoulies.ini (the settings menu changes and saves it)
    std::string settings_folder;             // where it's kept
    // --prepare-shaders: the run ends once the game's pipelines are found and
    // made, or at this time at the latest.
    std::optional<std::chrono::steady_clock::time_point> prepare_until;
    uint64_t dump_scene_from = 0, dump_scene_frames = 0;  // with dump_dir, and frames not 0: only these of each scene visited (--dump-scene)
};
void register_d3d(const D3dConfig& config);
// The Direct3D device destroyed (the menu, then the renderer: the GPU idle,
// the pipeline cache saved, the surface gone before the window). Safe to
// call again, and before any device.
void shutdown_d3d();
// The player's orderly end, on every way a run stops (the window or the
// menu's Quit, --frames, the game leaving through HalReturnToFirmware, main
// returning) before the process ends with `exit_code`: the controllers'
// motors stopped, the mixer joined and a --dump-audio file finished
// (shutdown_dsound), the files the game wrote closed (finish_file_work),
// then begin_leaving and shutdown_d3d; the window, controllers and sound
// device go after it. Safe to call again.
void shutdown_player(int exit_code = 0);
// Everything the player keeps is written: from here a crash, or a graphics
// driver that doesn't come back within half a minute (`watch`), is put in
// the log and ends the process with `exit_code` (crash.cpp, fatal.hpp's
// g_leaving).
void begin_leaving(int exit_code, bool watch);
// A file on the hard disk's save partition the game has changed and not
// closed yet: a save half made.
bool save_being_written();
// The player's progress the disk didn't take: kept, and tried again until it
// is written (kernel_io.cpp's LateSaves).
bool save_waits_for_disk();
const D3dConfig& d3d_config();

// The console's audio setting the game reads (ExQueryNonVolatileSetting):
// surround with Dolby Digital when the output is 5.1, else stereo.
void set_audio_surround(bool surround);
bool audio_surround();
// The console's language the game reads (XC_LANGUAGE: 1 English, 3 German,
// 4 French, 5 Spanish, 6 Italian).
void set_console_language(uint32_t language);
uint32_t console_language();
// The console's widescreen setting (16:9) the game reads.
void set_console_widescreen(bool widescreen);
// The shape the game draws for (aspect.cpp): 4:3 is the console's 4:3
// setting; anything wider widens the game's 16:9 cameras to it (the same
// vertical view, more at the sides), up to kMaxGameAspect. Before the game
// starts (running false) it sets what the game will read; while it runs
// (from its own thread, between frames) it switches the game over.
constexpr float kMaxGameAspect = 4.0f;
void camera_distance_begin(rt::Context& c, unsigned multiplier);
void camera_distance_end(rt::Context& c);
float game_aspect_ratio(float requested);  // what set_game_aspect makes of it: 0 → 16:9, clamped to 4:3–4
void set_game_aspect(const rt::Mem& m, float aspect, bool running, float view = 1.0f);  // `view`: 1 the game's own angle, more: a wider one
bool on_pause_page(const rt::Context& c);  // the game's pause menu is up, its picture drawn for the page of its book
bool screen_model_begin(rt::Context& c, uint32_t fn);  // the button scenes' bat, a model at a place on the screen (aspect.cpp)
bool screen_model_end(rt::Context& c, uint32_t fn);
bool drawing_screen_model();  // between the two: what is drawn goes with the flat pieces
float pause_page_aspect(float camera, float screen);  // the shape of a camera on that page, `camera` on the whole screen
float cinema_aspect(float aspect, float cinema);  // the cut scenes' shape on a screen of `aspect`, theirs being `cinema`
float page_widening(float aspect, float wide_aspect, float widening);  // a grabbed comic page's stretch to the frame's width (aspect.cpp)
// The volume of what's played (0 to 2: over 1 through a limiter), and pausing the sound with the game
// (the settings menu): nothing is mixed and the audio clock stands still.
void set_output_volume(float volume);
void pause_audio(bool paused);
void unheard_audio(bool on);  // mixed as ever, but not played (a cutscene that runs fast)
bool film_heard();            // a film with sound plays
// The sound settings changed while the game runs: the output opened again on
// the device named (empty: the system's default), or with 2 or 6 channels
// (0: the device's own). Nothing without sound output (--mute).
void set_audio_device(const std::string& device);
void set_audio_channels(uint32_t channels);
// The player's options (docs/audio.md, "The player's options"); as they start
// the sound is the console's.
struct SoundOptions {
    // 0-1, on top of the game's own volumes (movies: the cutscenes' sound too).
    float music = 1, effects = 1, movies = 1, speech = 1;
    float balance = 0;                         // -1 left ... 1 right
    bool mono = false, night = false, headphones = false;
    uint32_t cushion_ms = 60;                  // sound kept ahead of the device
    bool show = false;                         // sounds_heard: where the sounds in the world are
    bool console = false;                      // a sound cut off ends where its wave is, as the console's voices are told to (frame_rate = original)
};
void set_sound_options(const SoundOptions& options);
// A short tone from each speaker in turn, while the sound is paused (the menu).
void test_speakers();
// How the sound is going, for the menu: the device playing (empty: none), its
// rate and channels (0: not known), the sound kept ready, and how many times it ran out.
struct SoundStatus {
    std::string device;
    uint32_t rate = 0, channels = 0, kept_ms = 0;
    uint64_t ran_dry = 0;
};
SoundStatus sound_status();
// The sounds in the world to be heard now, with SoundOptions::show: degrees
// from straight ahead (-180 to 180, positive to the right) and how loud, 0-1.
std::vector<SoundHeard> sounds_heard();
// Which way the game's camera looks, in degrees, growing to the right, and
// whether a scene is there (a storybook page and the game's menus are scenes
// too) and no pause menu over it, no error dialog either, and the player is in
// control (comfort.cpp; Japan's build: these as they stand).
struct PlayerView {
    float turned = 0;
    bool in_room = true, goes_on = false, in_play = false;
};
PlayerView player_view(const rt::Context& c);
// Where the ghouls' heads were in the game's picture as it drew its last
// frame, with mark_ghouls or ghoul_health (comfort.cpp): given once.
struct GhoulMark {
    float x, y;    // 0-1 across and down the picture
    bool reaper;   // the Grim Reaper
    bool arrow = true;   // marked (mark_ghouls)
    float health = -1;   // 0-1 of its whole health is left (ghoul_health); below 0: not shown
};
std::vector<GhoulMark> take_ghoul_marks();
// What a hit takes from the player now, in percent of the game's own:
// damage_taken, and less by defeat_help for the defeats in this part of the
// story. Not in the challenges.
uint32_t damage_share(const rt::Mem& m, const platform::Settings& s);
// What a locked room asks (room_rules.cpp): as it stands; for this frame, with
// the setting room_rules, given once; and for the log.
std::vector<RoomRule> room_rules(const rt::Mem& m);
void rules_frame(const rt::Mem& m, bool shown);
std::vector<RoomRule> take_room_rules();
std::string room_rules_log(const rt::Mem& m);
// Where what the scene waits for is in the game's picture, with show_way
// (way.cpp): given once.
struct WayMark {
    float x, y;    // 0-1 across and down the picture; past them, the direction to turn to
    bool outside;  // not in the picture
};
std::optional<WayMark> take_way_mark();
void way_frame(const rt::Mem& m, const platform::Settings& s, bool shown);
// The same for the scene's bonus book while it isn't found, with show_book
// (books.cpp); the place of that book, or of what it is in; and how many are
// found, by chapter (nothing without a save).
std::optional<WayMark> take_book_mark();
void book_frame(const rt::Mem& m, bool shown);
std::optional<std::array<float, 3>> missing_book(const rt::Mem& m);
std::vector<ChapterBooks> bonus_books(const rt::Mem& m);
// (self_play.cpp:) a place the scene's script or its rules want the player at,
// the one that moves it on first; with `stuck` also what gives a hiding place
// away. And how things stand in it, as a number: another once anything moved on.
std::optional<std::array<float, 3>> scene_waits_for(const rt::Mem& m, bool stuck);
uint64_t scene_standing(const rt::Mem& m);
// The game's last messages in words, the newest first (comfort.cpp; Japan's build: none).
const std::vector<std::string>& last_messages();
// The words of the message that is up, "" without one.
std::string message_shown(const rt::Mem& m);
// A message's page of its own is up: the room is wiped away under it.
bool message_page_up(const rt::Mem& m);

// DirectSound (dsound.cpp), over the software mixer; dump_wav non-empty
// writes everything mixed there (--dump-audio).
void shutdown_dsound(); // join the mixer and finalise captures before platform audio is destroyed
void register_dsound(const std::string& dump_wav, platform::AudioOut* out);
// For runs that look at the sound: a line in `log` for every sound the game
// starts (--log-sounds, sound_log.hpp), and in `heard` what the speakers get,
// the player's settings on it, 2 or 6 channels (--dump-heard; with no device only).
// Either may be empty. Before DirectSoundCreate.
void follow_sounds(const std::string& log, const std::string& heard, uint32_t channels);
// A line in the sound log, at the mix's time (nothing without one).
void note_sound_log(const std::string& what);
// Brings the mix up to now (DirectSound calls do this too); Swap calls it, so
// sound keeps playing while the game doesn't reach DirectSound.
void pump_audio(rt::Context& c);
// The host's housekeeping while the game waits without swapping (its busy
// loops read QueryPerformanceCounter), at most every 16 ms: what each
// library added (D3D the window's events, DirectSound the mix).
void idle(rt::Context& c);
// The Xbox's time-stamp counter (rdtsc, 733 MHz), from the host's clock: what
// XAPI's QueryPerformanceCounter reads.
// With virtual time, `work` is what the read costs (clock.hpp).
uint64_t tsc_now(std::chrono::nanoseconds work = {});
// The game's clocks stand still under the settings menu: the time-stamp
// counter and KeTickCount (the game's frame timer and its waits' times)
// leave out the time from game_clock_pause(true) to (false), so the game
// sees no jump when the menu closes. game_clock_stopped: the time left out
// up to `now` (tsc.cpp).
void game_clock_pause(bool on);
std::chrono::nanoseconds game_clock_stopped(std::chrono::steady_clock::time_point now);
bool game_clock_paused();
// The time the computer slept is left out too. game_clock_look: the
// scheduler's clock thread, each millisecond (a gap of seconds between two
// looks is a sleep). game_clock_slept: the sleep left out up to `now`, for the
// clocks kept elsewhere (the display's vblanks).
// `boot_ahead`: how far the system's clock that runs on in a sleep is ahead of
// the steady one where that stands still (Linux, Android), else 0.
std::chrono::nanoseconds boot_clock_ahead();
void game_clock_look(std::chrono::steady_clock::time_point now, std::chrono::nanoseconds boot_ahead = boot_clock_ahead());
std::chrono::nanoseconds game_clock_slept(std::chrono::steady_clock::time_point now);
// How often the computer has slept in this run, on every system (under the
// menu too, but not while a phone's app is out of the front), and whether it
// woke within the last minute: drives and networks take their time to be back.
uint32_t times_slept(std::chrono::steady_clock::time_point now);
bool woke_lately(std::chrono::steady_clock::time_point now);
// The time no one was at the game up to `now`, whether or not it stood still
// under the menu then: the computer's sleep, and on a phone another app in
// front (game_left, from true to false). For the clock of a whole run.
void game_left(bool on);
std::chrono::nanoseconds game_clock_away(std::chrono::steady_clock::time_point now);
void add_idle_hook(void (*hook)(rt::Context&));

// XInput (xinput.cpp): the controller ports, over `input` (null: nothing plugged in).
void register_xinput(platform::Input* input);

// Scripted controller presses (qilin_run --press), on a port over whatever
// a real controller there does: comma-separated FRAME:BUTTONS[/FRAMES],
// BUTTONS one or more of a b x y black white lt rt up down left right
// start back ls rs, or a thumbstick pushed fully (lu ld ll lr, ru rd rl
// rr), joined by +, held from frame FRAME (counted as frames
// are shown) for FRAMES (default 6). False, with why, if it doesn't parse.
// Prefix the whole script with "ms:" for elapsed milliseconds instead
// of frames, starting at the port's first poll (default hold: 100 ms).
// `port`: 0 to 3 (--press-port N is port N - 1).
bool set_input_script(std::string_view script, std::string* why, uint32_t port = 0);
// Port `port`'s state with the script's presses for the frame now shown
// added, and the ports the script plugs in (bit n: port n).
platform::PadState with_script(uint32_t port, platform::PadState s);
uint32_t scripted_ports();
float scripted_turn();  // the camera's, by a mouse of the script's ("ml", "mr"), in degrees to the right
// The same with the player's own mouse, since the last call (xinput.cpp).
float take_mouse_turn();
uint64_t scripted_connection_id(uint32_t port);
// Controllers, keys and a mouse for platform::Input itself (qilin_run
// --devices, device_script.cpp; docs/runtime.md has the script's form).
bool set_device_script(std::string_view script, std::string* why);
bool device_script_on();
void device_script_only();  // SDL finds no real controllers (before Input::start)
void device_script_frame(platform::Input& input);  // what the script does now, once a frame or so
bool device_script_by_keys();                      // the last thing used was a key or the mouse
void device_script_given(const rt::Mem& m, uint32_t port, const platform::PadState& s);  // for the log: what the game was given,
void device_script_buttons(const rt::Mem& m, uint32_t scene);                            // ... and how a scary scene stands
uint32_t scene_tour_number();  // which of --visit's scenes runs, from 1
// Frames shown so far, for the script; the Direct3D layer counts each
// with frame_shown().
uint64_t frames_shown();
void frame_shown();
// The start has come to a picture: not at the first frame, which the render
// thread may still have to draw (what it can't do ends the run a frame or two later).
inline constexpr uint64_t kStartedFrames = 10;
inline std::atomic<void (*)()> g_start_over{nullptr};  // called then (start_up.cpp)
// A held on any controller (the keyboard's too, and --press's), as the
// game would read it now.
bool a_held_anywhere();
platform::PadState held_anywhere();  // every controller's together, in the same way
// This scene again, photo mode and the scene's clock (play_tools.cpp), once a
// frame before it is shown; not while the settings menu is up.
struct PlayAsk {
    bool again = false;      // start this scene again (the menu's button, asked about there)
    bool again_key = false;  // F6: twice within three seconds
    bool photo = false;      // photo mode, or its end
};
// The script that runs, as the clocks see it.
struct SceneLook {
    std::string script;    // "ghoulies_chapter1_scene6_1playcam", "" while none runs
    bool over = false;     // the game goes on from it
    bool shown = false;    // it is played, and nothing of the game's is up over it
    double seconds = 0;    // the frame's length, 0 while the player isn't in control
};
struct PlayNow {
    SceneLook scene;
    bool photo = false;         // the game stands still for a picture:
    bool words = false;         // ... say how it works
    bool take_picture = false;  // ... this frame is wanted as one
    const char* said = nullptr;         // for the player (menu_phrases.inc), with {0} and {1} in it:
    std::array<std::string, 2> values;
    std::string clock, best;  // "1:23.4": the scene's time so far ("": none to show) and its best
    bool part_only = false;   // ... entered in its middle: no time to keep
    MedalShown medal;         // the medal in reach in a challenge
};
PlayNow play_frame(rt::Context& c, PlayAsk ask);
bool photo_mode_on();  // (the HUD isn't drawn then: comfort.cpp)
// Photo mode let the game go on for a frame: once that is worked out (after
// 0x48F90, the last of it) the picture is drawn from the photo's camera again.
void photo_moment_done(const rt::Mem& m);
// The scene loader's state (0x510F5C) while a script is there: 1 as it runs, 6
// as it stands under the pause menu. 3 to 5 from one asked for to its start.
constexpr bool script_there(uint32_t loader_state) { return loader_state == 1 || loader_state == 6; }
// The player is in control and nothing else is up; `standstill`: also while the game holds still for a moment, as a hit lands.
bool walks_about(const rt::Mem& m, bool standstill = false);
// A save not yet on the disk: its file open (save_being_written), or waiting
// for its turn, as the game leaves three seconds between two. One that waits
// is let go at the game's next frame.
bool save_unfinished(const rt::Mem& m);
// The fighting button (PadState::fight): the right stick towards the nearest ghoul (fight_nearest.cpp).
void fight_nearest(const rt::Mem& m, platform::PadState& s, uint32_t port = 0);
// One of the game's own menus is up: the pause menu, a message, its error
// dialog, a challenge's end, or, with no cutscene, a scene that is a menu (the
// saves, the book's pages) or none at all (comfort.cpp).
bool game_menu_up(const rt::Mem& m);
// Start pressed twice to skip a cutscene: the second press, once the first
// has ended it, isn't the pause menu's too (xinput.cpp).
void hold_back_start(const rt::Mem& m, uint32_t port, platform::PadState& s);
// The rooms' cutscenes fast while Start is held (fast_scene.cpp,
// comfort.fast_cutscenes). What the game is given of Start, before
// hold_back_start; once a frame, whether the next is to follow at once
// (fast_scene_on: as it said last); and a scary scene's buttons, each frame
// they are looked at (comfort.cpp). cutscene_in_room: one that may run fast.
void hold_for_fast(const rt::Mem& m, uint32_t port, platform::PadState& s);
bool fast_scene_frame(const rt::Mem& m, bool menu_open);
bool fast_scene_on();
void fast_scene_buttons();
bool cutscene_in_room(const rt::Mem& m);
// The nearest ghoul to the actor `who` that he may hit by the rules of the room or the challenge, 0: none `within` (self_play.cpp).
uint32_t ghoul_to_hit(const rt::Mem& m, uint32_t who, float within);
std::vector<std::pair<std::string, SceneTime>> best_scene_times();  // "chapter1_scene2"; in the story's order
bool forget_scene_times();
// The goals (goals.cpp, comfort.goals), once a frame after play_frame. For the
// player: a goal's name (goals.hpp), or how many the save had reached already;
// nothing while there is no `room` for it, another line being said.
struct GoalSaid {
    const char* name = nullptr;
    uint32_t known = 0;
};
GoalSaid goals_frame(const rt::Mem& m, bool room);
void goals_buttons_begin(uint32_t scene);  // around the game's look at a scene where buttons are pressed in time (comfort.cpp)
void goals_buttons_end(const rt::Mem& m);
void keep_goals();  // what isn't in their file yet, as the game is left
std::vector<GoalShown> goals_shown();
// The scripts that go one after another now (0x511B64): the story's, or those of what is played again (play_tools.cpp).
std::vector<std::string> story_scripts(const rt::Mem& m);
// The clock for a whole run (run_clock.cpp, comfort.run_clock), once a frame
// after play_frame: what is said of it (menu_phrases.inc, with {0} to {2} in it) and shown.
bool plays_with_help(const rt::Mem& m, const platform::Settings& s, std::string_view script);  // what keeps a run from being the best one is on (run_clock.hpp's notes)
struct RunNow {
    const char* said = nullptr;
    std::array<std::string, 3> values;
    RunShown shown;
};
RunNow run_frame(const rt::Mem& m, const SceneLook& scene);
void keep_runs();  // as keep_goals
RunsShown runs_shown();
bool give_up_run();  // the one that is played; false: the file couldn't be written, as for the next
bool forget_runs();  // those that are over
std::string write_livesplit(bool* written);  // the best run as a splits file: where
// The storybook's skip (story_skip.cpp), once a frame: A three times within
// a second on a story page shows the prompt, once more skips the story.
// True while the prompt shows.
bool story_skip_frame(rt::Context& c, bool a_held);
bool story_skipping();  // its pages go by, skipped
// Visiting scenes (scene_tour.cpp, --visit): the list, as "SCENE[/FRAMES],…"
// (a scene's name or how it starts, or "all"), from the disc's folder; false
// says why not. Then once a frame: false when the last one is done.
bool set_scene_tour(std::string_view list, const std::filesystem::path& disc, std::string* why);
bool scene_tour_frame(rt::Context& c);
uint64_t scene_tour_frame_number();  // frames the scene visited has run, UINT64_MAX between two
platform::PadState scene_tour_presses(platform::PadState s);  // with what the tour presses itself on controller 1
// The scenes visited, played by themselves (self_play.cpp, --play): for so many
// seconds of the computer's time in all. A scene's start, its end and how, once
// a frame, what it holds on controller 1, and the button a button scene waits for (comfort.cpp).
enum class SelfPlay { GoesOn, Stuck, Over, OutOfTime };  // Over: a challenge has its medal
void self_play(double seconds);
bool self_playing();
void self_play_scene(const std::string& name);
void self_play_ends(const char* how);
void self_play_report();
SelfPlay self_play_frame(rt::Context& c);
platform::PadState self_play_presses(platform::PadState s);
void self_play_buttons(const rt::Mem& m, uint32_t scene);
// The calling thread's CPU time in ms (its work, not its waits).
double thread_cpu_ms();
// The kernel replacements, registered at kernel_addr(ordinal) (kernel.cpp).
void register_kernel();
// The build's line (build_line.hpp: "<title> QilinRecomp <version> (<system>
// <processor>)") made and written to stdout and stderr (the launcher's
// run.log and run-errors.log; iPadOS: stdout only, the one log.txt): first,
// before anything else is logged (crash.cpp). Only the first call does it.
void announce_build(const char* title);
// A crash in native code, or an exception nobody caught, said on stderr
// before the program ends as it would have (crash.cpp): once, at the start,
// before guest RAM is mapped (its fault handler passes faults outside guest
// memory on to the one before it). The build's line comes before it.
void report_crashes();
// Room on the calling thread's stack for that line after a stack overflow
// (Windows; nothing elsewhere). Every guest thread's host thread calls it.
void guard_thread_stack();
void register_kernel_crypto();  // XcSHA*, XcHMAC (kernel_crypto.cpp); register_kernel calls it
// The I/O manager (kernel_io.cpp): \\Device\\CdRom0 is `disc` (read-only), the
// hard disk's partitions are data/partition1..6.
struct IoConfig {
    std::filesystem::path disc, data;
    bool warm_disc = false;  // read the disc's files through once in the background, so the system has them in memory
    uint64_t warm_limit = UINT64_MAX;  // at most this many bytes of them
    bool know_disc = false;  // ask for the disc's names and sizes once, in the background, so opening a file asks the system nothing
};
void register_kernel_io(const IoConfig& cfg);
// Whether the game is reading a file, or waited for the disk to within the
// last 50 ms: what the runtime reads in the background stands aside then.
bool game_reading();
bool disc_names_known();  // they are all there
// The read of a movie under way for this handle (kernel_io.cpp's MovieReader)
// is for nobody any more: told as done, its bytes never written. For the
// game's thread, as it frees the movie; any other handle's is left alone.
void drop_movie_read(uint32_t handle);
// The status of the reads other threads have finished, written to guest memory
// by the calling guest thread, which would come to it at its next preemption.
void tell_finished_file_reads();
// A wait on a file's handle, which is over once its reads are: true then.
// `block` false: false if they aren't yet. Nothing for a handle that is no file's.
std::optional<bool> wait_for_file(uint32_t handle, bool block);
// Fills in the object behind a kernel data export (XeImageFileName,
// HalDiskCachePartitionCount …) at `addr`, which its thunk slot points to.
void init_kernel_data(rt::Context& c, uint32_t ordinal, uint32_t addr);
// What the game last printed (OutputDebugStringA, DbgPrint) is kept for the stop its own failed checks end in
// (DbgBreakPoint), whose words these are.
void note_guest_message(const std::string& text);
std::string failed_check_text(uint32_t caller);
// DbgPrint's message, from its arguments on the guest's stack.
std::string debug_print_text(const rt::Context& c);
// The XBE's sections, for XeLoadSection and XeUnloadSection, which take the
// section header's guest address. Those not preloaded ($$XTIMAGE and the
// like) keep their file data in `bytes` and are read in on the first load.
struct DemandSection {
    uint32_t header, va, vsize;
    std::vector<uint8_t> bytes;  // the section's file data
};
void set_demand_sections(std::vector<DemandSection> sections);
// Counts a preloaded section as loaded, as the kernel's loader does at boot.
void preload_section(rt::Context& c, uint32_t header);

// Contiguous memory (MmAllocateContiguousMemory and the runtime's own guest
// objects): committed, top-down, below kPhysicalLimit; 0 if there's no room.
inline constexpr uint32_t kPhysicalLimit = 0x10000000u;
// report_failure false: a failure the caller expects and handles (it frees a
// cache and asks again) isn't logged.
uint32_t contiguous(uint32_t bytes, uint32_t lowest, uint32_t highest, uint32_t align, uint32_t protect,
                    bool report_failure = true);

// ---- Threads. fs points at the KPCR, whose PrcbData.CurrentThread (+0x28)
// is the running thread's KTHREAD (kernel.cpp).
inline constexpr uint32_t kKThreadSize = 0x200;
// tls_size: the thread's TLS block, at the top of its stack (KTHREAD.TlsData).
void init_main_thread(rt::Context& c, uint32_t kpcr, uint32_t kthread, uint32_t stack_top, uint32_t stack_size,
                      uint32_t tls_size);
uint32_t current_thread(const rt::Context& c);

// ---- Guest RAM (guest_ram.cpp): ram_size bytes, seen at 0 and again at
// rt::kRamCachedAlias and rt::kRamWriteCombinedAlias, in a 4 GB host
// reservation whose base is returned (the guest's address 0). Pages start
// zero and cost nothing until touched. Null with the reason in *error.
uint8_t* map_guest_ram(uint32_t ram_size, std::string* error);
// The host pages under the guest's virtual memory [at, at + size): made
// accessible, or given back (only those the range covers whole).
void commit_guest_pages(uint32_t at, uint32_t size);
void free_guest_pages(uint32_t at, uint32_t size);
// The host pages wholly inside guest RAM [at, at + size), at address 0 (not
// the kernel's windows), made read-only: a write there then stops the
// runtime, naming the address and saying it is read-only data. False with
// the reason in *error.
bool protect_guest_pages(uint32_t at, uint32_t size, std::string* error);

// ---- Device registers lifted code reads or writes (rt::mmio_read32 and
// rt::mmio_write32). An unregistered register stops the runtime, named.
using MmioRead = uint32_t (*)();
void register_mmio_read(uint32_t addr, const char* name, MmioRead fn);

// ---- XDK library symbols: the functions and variables of the Microsoft
// libraries linked into the game (D3D8, DSOUND, XACT …), by address.
struct XdkSymbol {
    uint32_t address;
    const char* library;
    const char* name;
};
const XdkSymbol* xdk_symbol(uint32_t guest_addr);
// The first symbol of that name. (With the tests' tables, a name not there
// is given a made-up address unless `made_up` is false.)
const XdkSymbol* xdk_symbol(std::string_view name, bool made_up = true);
// The build's tables, from what `qilin lift` found in it (gen::kXdkSymbols
// and gen::kBuildAddresses, set by the start-up before anything registers):
// the XDK symbols, and the addresses the runtime hooks or calls by name.
struct BuildAddress {
    std::string name;
    uint32_t address;
};
void set_build_tables(std::vector<XdkSymbol> symbols, std::vector<BuildAddress> addresses, bool japan_layout = false);
bool japan_layout();  // Japan's and Asia's build: layout_address stops at a reference its table lacks
// (Read at every use of D3D's variables, many times a draw: the other
// builds' answer, the reference itself, without a call.)
extern bool g_japan_layout;  // set_build_tables'
uint32_t japan_layout_address(uint32_t reference);
uint32_t japan_device_offset(uint32_t reference);
inline uint32_t layout_address(uint32_t reference) { return !g_japan_layout ? reference : japan_layout_address(reference); }
inline uint32_t device_offset(uint32_t reference) { return !g_japan_layout ? reference : japan_device_offset(reference); }
// That address in this build; a name the lift didn't find stops the runtime, named.
uint32_t build_address(std::string_view name);
// The tests' tables, without a lifted build: every XDK name the replacements
// look up, at made-up function addresses from 0x00F00000 (D3D's variables at
// the pinned build's addresses, which the tests' memory has room for), and
// the build addresses at the pinned build's.
void use_test_build_tables();
// The argument bytes a named library function pops when it returns in this
// build (xdk_ret_bytes.inc, read from its code by tools/gen/xdk_ret_bytes.py),
// or -1 where that isn't known: what a replacement registered by name must
// pop too.
int xdk_ret_bytes(std::string_view name);

// ---- Reports.
struct Region {
    uint32_t lo, hi;
    std::string name;
};
void set_regions(std::vector<Region> regions);  // the loader's map of code regions, for describe()
std::string describe(uint32_t guest_addr);      // "kernel NtCreateFile (ordinal 190)", "D3D8 D3DDevice_Clear (00176970)", "XAPI code at ..."
rt::Context* current_context();
void set_current(rt::Context* c);               // the context trap() reports registers from

}  // namespace qilin::host
