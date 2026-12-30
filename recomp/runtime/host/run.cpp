#include "qilin/host/thread_priority.hpp"
#include "start_began.hpp"
#include "command_line.hpp"
// qilin_run: loads default.xbe into guest memory and runs the game's lifted
// main() until it returns or reaches something the runtime doesn't provide
// yet, which it names. Built with the generated code (-DQILIN_GEN_DIR=...).
//
// Ghoulies' XBE entry point (0x14FAE9) is XAPI start-up code. It creates the
// main thread, whose procedure (0x14FA75) initialises XAPI, runs the
// initializer tables (0x15172C, 0x1516D4) and then calls the game's
// main(0, 0, 0) at 0x32390. (Those are the USA build's addresses; the main
// function and XAPI's process initialisation are taken from what `qilin
// lift` found in the build it lifted: gen::kBuildAddresses.) The runtime replaces XAPI's part: it sets up
// memory, the stack and the thread information block. The C runtime is lifted,
// so its initializers run as XAPI ran them, in the same order; entries that
// belong to libraries replaced natively (XGRPH, DSOUND) are skipped, their
// work done by the native replacements.
#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <iterator>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string_view>
#include <utility>
#include <vector>

#include "build.hpp"
#include "file_store.hpp"
#include <SDL3/SDL_cpuinfo.h>
#include "clock.hpp"
#include "disc_image.hpp"
#include "driver_ahead.hpp"
#include "fatal.hpp"
#include "game_file.hpp"
#include "host.hpp"
#include "mods.hpp"
#include "other_ghouls.hpp"
#include "ready_pipelines.hpp"
#include "settings.hpp"
#include "sched.hpp"
#include "sha256.hpp"
#include "short_memory.hpp"
#include "start_up.hpp"
#include "threads.hpp"
#include "trouble.hpp"
#include "xbe.hpp"
#include "audio.hpp"
#include "audio_out.hpp"
#include "input.hpp"
#include "log_thread.hpp"
#include "window.hpp"

#if defined(__ANDROID__)
#include <SDL3/SDL_main.h>
#endif

using namespace qilin;

namespace {

void push(rt::Context& c, uint32_t v) {
    c.esp -= 4;
    rt::st32(rt::Mem{c.mem, c.mem_size}, c.esp, v, 0);
}

// Where the hard disk's partitions live: the platform's per-user data
// directory, under qilin/ghoulies.
std::filesystem::path default_data_dir() {
    auto env = [](const char* n) -> std::filesystem::path {
#ifdef _WIN32
        const std::wstring key(n, n + std::strlen(n));
        const wchar_t* v = _wgetenv(key.c_str());
#else
        const char* v = std::getenv(n);
#endif
        return v && *v ? std::filesystem::path(v) : std::filesystem::path();
    };
    if (const auto managed = env("QILIN_SAVE_DIR"); !managed.empty()) return managed;
#if defined(_WIN32)
    std::filesystem::path base = env("LOCALAPPDATA");
#elif defined(__APPLE__)
    std::filesystem::path base = env("HOME");
    if (!base.empty()) base /= "Library/Application Support";
#else
    std::filesystem::path base = env("XDG_DATA_HOME");
    if (base.is_relative()) base.clear();  // (as the XDG rules say, and as the launcher has it: the saves are in one place)
    if (base.empty() && !env("HOME").empty()) base = env("HOME") / ".local/share";
#endif
    if (base.empty()) base = ".";
    return base / "qilin" / "ghoulies";
}

using host::call_guest;

constexpr const char* kValued[] = {"--ram-mb", "--game-dir", "--game-image-fd", "--data-dir", "--dump-frames", "--dump-every", "--dump-scene", "--virtual-rate", "--dump-audio", "--dump-heard", "--log-sounds", "--frames", "--visit", "--play", "--press", "--devices",
                                   "--press-port", "--audio-channels", "--gpu", "--prepare-shaders", "--export-saves", "--import-saves", "--restore-saves"};
constexpr const char* kSwitches[] = {"--headless", "--mute", "--fullscreen", "--windowed", "--virtual-time", "--any-build", "--reset-settings",
                                     "--list-saves", "--help", "--version"};

void usage(std::FILE* to) {
    std::fprintf(to,
                 "usage: qilin_run [options] [--] <game>\n"
                 "       qilin_run --list-saves | --export-saves FILE | --import-saves FILE | --restore-saves N  [--data-dir DIR]\n"
                 "  <game>           the disc's image, an extracted disc's folder, or its default.xbe\n"
                 "Playing:\n"
                 "  --game-dir DIR   the extracted disc (default: default.xbe's directory)\n"
                 "  --game-image-fd N  the disc's image as an open file (not on Windows), for the files beside default.xbe\n"
                 "  --data-dir DIR   the hard disk: saves and caches (default: %s)\n"
                 "  --fullscreen     start fullscreen (F11 or Alt+Enter switches); --windowed: in a window, whatever the settings say\n"
                 "  --reset-settings start with the default settings (the earlier ones are kept beside them)\n"
                 "  --gpu N          the Vulkan device to use, by index (default: the best one)\n"
                 "  --mute           no sound output (--headless implies it; --dump-audio still writes)\n"
                 "  --audio-channels 2 or 6 (5.1); by default 5.1 where the sound device has six or more speakers\n"
                 "The saves (the game isn't started):\n"
                 "  --list-saves     the saves, and the backups made of them\n"
                 "  --export-saves FILE.zip  all of them in one file, to keep or to take to another computer\n"
                 "  --import-saves FILE.zip  put in place the saves of such a file, or of a folder (another data folder); the ones\n"
                 "                   here are backed up first, and those it doesn't have stay\n"
                 "  --restore-saves N  the same from backup N of --list-saves\n"
                 "Testing:\n"
                 "  --ram-mb N       guest RAM in MB (%u by default, as the retail Xbox)\n"
                 "  --dump-frames DIR  write every frame shown there as a PNG\n"
                 "  --dump-every N   with --dump-frames, only every Nth frame\n"
                 "  --dump-scene FROM/FRAMES  with --dump-frames and --visit, only these of each scene, counted 30 a second\n"
                 "  --dump-audio FILE.wav  write everything the mixer plays there\n"
                 "  --dump-heard FILE.wav  the same as the speakers get it: the sound settings on it, --audio-channels of them; for runs\n"
                 "                   without a sound device\n"
                 "  --log-sounds FILE.tsv  a line there for every sound the game starts: which, how, from when to when and why it ended\n"
                 "  --frames N       stop after N frames\n"
                 "  --visit SCENE[/FRAMES],...  start these scenes of an extracted disc one after another, each for FRAMES (300) of 30 a second,\n"
                 "                   then stop; a scene as its file in bundles/aid_script (chapter1_scene2_1viewcam), how several start\n"
                 "                   (chapter2a_) or all. On an empty hard disk of its own: no save is read or written\n"
                 "  --play SECONDS   with --visit: the scenes are played by themselves, one after another as the story has them, for so\n"
                 "                   many seconds of the computer's time; then how far each came. FRAMES is the most a scene gets.\n"
                 "                   Nothing is drawn but with --dump-frames\n"
                 "  --press SCRIPT   controller presses on port 1 by frame: FRAME:BUTTONS[/FRAMES],... (e.g. 2100:start/8,2400:lu/60);\n"
                 "                   \"ms:\" before the script times it in milliseconds instead, \"scene:\" in frames of each scene of --visit\n"
                 "  --press-port N SCRIPT  the same for controller port N (1 to 4)\n"
                 "  --devices SCRIPT without a window: controllers, keys and a mouse worked as real ones, through the settings that act on\n"
                 "                   them (docs/runtime.md), e.g. scene:30:lu.50/60,90:key.W+mouse.left; the log says what the game was given\n"
                 "  --virtual-time   time moves as the game runs, not by the host's clock: a run goes the same way every\n"
                 "                   time, however fast the host (for --press scripts and frame comparisons; implies --mute)\n"
                 "  --virtual-rate N the same with N frames a second (30 to 480) in place of the console's 30\n"
                 "  --headless       no window (frames are still drawn, for --dump-frames)\n"
                 "  --prepare-shaders DIR  what a first start looks for and makes, done ahead of it: without a window or sound, on the empty\n"
                 "                   folder DIR as the hard disk, for 14 seconds at the most (the launcher's, after a build)\n"
                 "  --any-build      run an executable that is not the supported build\n"
                 "  --help, --version  this text; the version\n",
                 qilin::utf8_path(default_data_dir()).c_str(), host::kRetailRamMb);
}

// For a crash's report (host::g_lifted_function_at): the lifted function
// starting nearest at or before a host code address. Past 256 KB it's some
// other code, linked after the game's.
uint32_t lifted_function_at(uintptr_t pc, uintptr_t* offset) {
    uintptr_t best = 0;
    uint32_t function = 0;
    for (size_t k = 0; k < gen::kFunctionCount; ++k)
        if (const auto at = reinterpret_cast<uintptr_t>(gen::kFunctions[k].fn); at <= pc && at > best) best = at, function = gen::kFunctions[k].addr;
    *offset = pc - best;
    return best && pc - best < 0x40000 ? function : 0;
}

// The lifted function a guest code address is in (host::g_guest_function_at):
// the table is sorted by address. Past 64 KB it's something else.
uint32_t guest_function_at(uint32_t address) {
    const gen::Entry* const end = gen::kFunctions + gen::kFunctionCount;
    const gen::Entry* const next = std::upper_bound(gen::kFunctions, end, address, [](uint32_t a, const gen::Entry& e) { return a < e.addr; });
    if (next == gen::kFunctions) return 0;
    const uint32_t start = next[-1].addr;
    return address - start < 0x10000 ? start : 0;
}

// One initializer table, [lo, hi): null and -1 entries are empty slots.
void run_table(rt::Context& c, uint32_t lo, uint32_t hi) {
    const rt::Mem m{c.mem, c.mem_size};
    for (uint32_t a = lo; a < hi; a += 4) {
        const uint32_t fn = rt::ld32(m, a, 0);
        if (fn == 0 || fn == 0xFFFFFFFFu) continue;
        if (!rt::is_lifted(fn)) {
            std::printf("qilin_run: initializer %08X (%s) skipped: its library is replaced natively\n", fn, host::describe(fn).c_str());
            continue;
        }
        call_guest(c, fn, {});
    }
}

// The XBE's TLS directory (header +0x12C): StartAddressOfRawData,
// EndAddressOfRawData, AddressOfIndex, AddressOfCallBacks, SizeOfZeroFill.
// A thread's TLS block is a pointer to its data, then the data: the template
// and the zero fill, rounded up to 16 bytes, as the entry point sizes it.
uint32_t tls_directory(const rt::Mem& m) { return rt::ld32(m, 0x1012C, 0); }
uint32_t tls_size(const rt::Mem& m) {
    const uint32_t dir = tls_directory(m);
    if (!dir) return 0;
    auto ld = [&](uint32_t a) { return rt::ld32(m, a, 0); };
    return ((ld(dir + 16) - ld(dir) + ld(dir + 4) + 15) & ~15u) + 4;
}

// What the XBE entry point (0x14FAE9) does before it starts the main thread:
// fix up the certificate's size field, then store the TLS block's size
// (0x549528) and the TLS index, which makes [StackBase + 4 * index] the block.
void entry_prologue(rt::Context& c) {
    const rt::Mem m{c.mem, c.mem_size};
    auto ld = [&](uint32_t a) { return rt::ld32(m, a, 0); };
    const uint32_t cert = ld(0x10118);
    const uint32_t need = ld(0x10108) - cert + 0x10000;
    if (need < ld(cert)) rt::st32(m, cert, need, 0);
    const uint32_t tls = tls_size(m);
    rt::st32(m, host::layout_address(0x549528), tls, 0);
    rt::st32(m, ld(tls_directory(m) + 8), uint32_t(int32_t(tls) / -4), 0);
}

// What XAPI's thread start routine (0x14BB4D) does first, on the TLS block the
// kernel put at the top of the thread's stack (KTHREAD.TlsData): point its
// first word at the data after it, copy the template there and zero the fill.
void init_tls(rt::Context& c, uint32_t tls_data) {
    const rt::Mem m{c.mem, c.mem_size};
    auto ld = [&](uint32_t a) { return rt::ld32(m, a, 0); };
    const uint32_t dir = tls_directory(m);
    const uint32_t start = ld(dir), raw = ld(dir + 4) - start, zero = ld(dir + 16);
    rt::st32(m, tls_data, tls_data + 4, 0);
    for (uint32_t k = 0; k < raw; ++k) rt::st8(m, tls_data + 4 + k, rt::ld8(m, start + k, 0), 0);
    for (uint32_t k = 0; k < zero; ++k) rt::st8(m, tls_data + 4 + raw + k, 0, 0);
}

// Start-up, as XAPI's main-thread procedure (0x14FA75) does it: XAPI's
// process initialisation (0x151011: heap, drive letters; its kernel-patching
// step 0x1517B9 is left out), then the C runtime (0x14FAC1).
void crt_startup(rt::Context& c) {
    const rt::Mem m{c.mem, c.mem_size};
    entry_prologue(c);
    call_guest(c, host::build_address("XapiInitProcess"), {});
    run_table(c, host::layout_address(0x32C800), host::layout_address(0x32C80C));                            // _mtinit, _ioinit
    if (const uint32_t fpinit = rt::ld32(m, host::layout_address(0x337A88), 0))        // _FPinit: float formatting, x87 set-up
        call_guest(c, fpinit, {1});                                // XAPI's `call eax` leaves a non-zero word there
    run_table(c, host::layout_address(0x32C838), host::layout_address(0x32C84C));
    run_table(c, host::layout_address(0x32C810), host::layout_address(0x32C834));
}

}  // namespace

#if defined(QILIN_IOS)
// iPadOS: main is host/ios_main.cpp's (SDL's UIKit start, the game's folder
// found in Documents), which calls this with the command line it makes.
int qilin_game_main(int argc, char** argv) {
#else
int main(int argc, char** argv) {
    qilin::start_began();
#endif
    host::announce_build(std::string(game::kTitle).c_str());  // the log's first line (iPadOS: made already)
    host::report_crashes();
    host::watch_memory();
    host::g_lifted_function_at = lifted_function_at;
    host::g_guest_function_at = guest_function_at;
    const qilin::CommandLine command_line(argc, argv);
    // "--data-dir=DIR" as "--data-dir DIR".
    std::vector<std::string> words;
    for (int k = 0; k < command_line.count(); ++k) {
        const std::string_view word = command_line.values()[k];
        const size_t equals = word.find('=');
        const bool split = k && !std::ranges::contains(words, "--") && equals != std::string_view::npos &&
                           std::ranges::contains(kValued, word.substr(0, equals), [](const char* o) { return std::string_view(o); });
        words.emplace_back(split ? word.substr(0, equals) : word);
        if (split) words.emplace_back(word.substr(equals + 1));
    }
    std::vector<char*> pointers;
    for (std::string& word : words) pointers.push_back(word.data());
    argc = int(pointers.size());
    argv = pointers.data();
    host::raise_through_desktop();  // (Linux: where the player has no right to one)
    host::sched::run_above_background();
    host::keep_timer_resolution();
    const char* path = nullptr;
    const char* game_dir = nullptr;
    const char* data_dir = nullptr;
    int image_fd = -1;
    host::D3dConfig d3d;
    std::string dump_audio, dump_heard, log_sounds;
    const char* visit = nullptr;  // --visit
    const char* prepare_disk = nullptr;  // --prepare-shaders
    bool headless = false, fullscreen = false, windowed = false, mute = false, any_build = false, reset = false;
    host::SavesCommand saves_command;
    uint32_t audio_channels = 0;  // the device's own
    uint32_t ram_mb = host::kRetailRamMb;
    // Options strictly: an unknown one, a missing value or a number that
    // isn't one stops with the reason, rather than being taken for the game's
    // path or read as 0. After "--" everything is the path.
    bool options = true;
    std::vector<std::string_view> given;  // the options seen, each allowed once
    std::array<bool, 4> pressed{};        // the ports a --press script was given for
    const auto number = [](const char* text, auto& value) {
        const std::string_view input(text);
        const auto [end, error] = std::from_chars(input.data(), input.data() + input.size(), value);
        return !input.empty() && error == std::errc{} && end == input.data() + input.size();
    };
    for (int k = 1; k < argc; ++k) {
        const std::string_view a = argv[k];
        if (options && a == "--") {
            options = false;
            continue;
        }
        if (!options || !a.starts_with('-')) {
            if (path || a.empty()) {
                std::fprintf(stderr, "qilin_run: expected one game path\n");
                return 2;
            }
            path = argv[k];
            continue;
        }
        if (a == "-h" || a == "-?" || a == "--help") {
            usage(stdout);
            return 0;
        }
        const auto is_one_of = [a](const auto& names) { return std::ranges::any_of(names, [a](const char* o) { return a == o; }); };
        const bool valued = is_one_of(kValued);
        if (!valued && !is_one_of(kSwitches)) {
            std::vector<const char*> all(std::begin(kValued), std::end(kValued));
            all.insert(all.end(), std::begin(kSwitches), std::end(kSwitches));
            const std::string closest(host::nearest_option(a, all));
            std::fprintf(stderr, "qilin_run: unknown option %s%s%s (--help lists them)\n", argv[k], closest.empty() ? "" : ": did you mean ", closest.c_str());
            return 2;
        }
        // (--press "" too: an empty variable in a script would run with no presses, unsaid.)
        if (valued &&
            (k + 1 >= argc || std::string_view(argv[k + 1]).starts_with("--") || std::string_view(argv[k + 1]).empty())) {
            std::fprintf(stderr, "qilin_run: missing value for %s\n", argv[k]);
            return 2;
        }
        // An option given twice: the second used to replace the first, unsaid
        // (--frames twice, --data-dir twice).
        if (a != "--press" && a != "--press-port") {
            if (std::ranges::contains(given, a)) {
                std::fprintf(stderr, "qilin_run: %s given twice\n", argv[k]);
                return 2;
            }
            given.push_back(a);
        }
        if (a == "--ram-mb") {
            if (!number(argv[++k], ram_mb) || ram_mb < host::kRetailRamMb || ram_mb > host::kMaxRamMb || ram_mb % 4) {
                std::fprintf(stderr, "qilin_run: --ram-mb takes a multiple of 4 from %u to %u\n", host::kRetailRamMb, host::kMaxRamMb);
                return 2;
            }
        } else if (a == "--game-dir") {
            game_dir = argv[++k];
        } else if (a == "--game-image-fd") {
            if (!number(argv[++k], image_fd) || image_fd < 0) {
                std::fprintf(stderr, "qilin_run: --game-image-fd takes an open file's number\n");
                return 2;
            }
        } else if (a == "--data-dir") {
            data_dir = argv[++k];
        } else if (a == "--dump-frames") {
            d3d.dump_dir = argv[++k];
        } else if (a == "--dump-every") {
            if (!number(argv[++k], d3d.dump_every) || !d3d.dump_every) {
                std::fprintf(stderr, "qilin_run: --dump-every takes a positive number\n");
                return 2;
            }
        } else if (a == "--dump-scene") {
            const std::string_view v = argv[++k];
            const size_t slash = v.find('/');
            if (slash == std::string_view::npos || !number(std::string(v.substr(0, slash)).c_str(), d3d.dump_scene_from) ||
                !number(std::string(v.substr(slash + 1)).c_str(), d3d.dump_scene_frames) || !d3d.dump_scene_frames) {
                std::fprintf(stderr, "qilin_run: --dump-scene takes FROM/FRAMES, counted 30 a second in each scene visited\n");
                return 2;
            }
        } else if (a == "--virtual-rate") {
            uint32_t rate = 0;
            if (!number(argv[++k], rate) || rate < 30 || rate > 480) {
                std::fprintf(stderr, "qilin_run: --virtual-rate takes 30 to 480 frames a second\n");
                return 2;
            }
            host::clock::use_virtual(rate);
            mute = true;
        } else if (a == "--dump-audio") {
            dump_audio = argv[++k];
        } else if (a == "--dump-heard") {
            dump_heard = argv[++k];
        } else if (a == "--log-sounds") {
            log_sounds = argv[++k];
        } else if (a == "--frames") {
            if (!number(argv[++k], d3d.max_frames) || !d3d.max_frames) {  // (0 would mean never stopping)
                std::fprintf(stderr, "qilin_run: --frames takes a positive whole number\n");
                return 2;
            }
        } else if (a == "--visit") {
            visit = argv[++k];
        } else if (a == "--play") {
            uint32_t seconds = 0;
            if (!number(argv[++k], seconds) || !seconds) {
                std::fprintf(stderr, "qilin_run: --play takes a number of seconds\n");
                return 2;
            }
            host::self_play(seconds);
        } else if (a == "--press" || a == "--press-port") {
            uint32_t port = 0;
            if (a == "--press-port") {
                const std::string_view value = argv[++k];
                if (value.size() != 1 || value.front() < '1' || value.front() > '4' || k + 1 >= argc) {
                    std::fprintf(stderr, "qilin_run: --press-port takes a controller port from 1 to 4, then a script\n");
                    return 2;
                }
                port = uint32_t(value.front() - '1');
            }
            if (!*argv[k + 1]) {
                std::fprintf(stderr, "qilin_run: controller presses need a script\n");
                return 2;
            }
            if (std::exchange(pressed[port], true)) {
                std::fprintf(stderr, "qilin_run: two scripts for controller port %u: give one\n", port + 1);
                return 2;
            }
            std::string why;
            if (!host::set_input_script(argv[++k], &why, port)) {
                std::fprintf(stderr, "qilin_run: --press (port %u): %s\n", port + 1, why.c_str());
                return 2;
            }
        } else if (a == "--devices") {
            std::string why;
            if (!host::set_device_script(argv[++k], &why)) {
                std::fprintf(stderr, "qilin_run: --devices: %s\n", why.c_str());
                return 2;
            }
        } else if (a == "--prepare-shaders") {
            prepare_disk = argv[++k];
        } else if (a == "--headless") {
            headless = true;
        } else if (a == "--mute") {
            mute = true;
        } else if (a == "--virtual-time") {
            if (!host::clock::is_virtual()) host::clock::use_virtual();
            mute = true;  // a sound device plays in real time
        } else if (a == "--any-build") {
            any_build = true;
        } else if (a == "--audio-channels") {
            if (!number(argv[++k], audio_channels) || (audio_channels != 2 && audio_channels != 6)) {
                std::fprintf(stderr, "qilin_run: --audio-channels takes 2 or 6\n");
                return 2;
            }
        } else if (a == "--fullscreen") {
            fullscreen = true;
        } else if (a == "--windowed") {
            windowed = true;
        } else if (a == "--reset-settings") {
            reset = true;
        } else if (a == "--version") {
            return 0;  // (announce_build has said it)
        } else if (a == "--list-saves" || a == "--export-saves" || a == "--import-saves" || a == "--restore-saves") {
            using What = host::SavesCommand::What;
            if (saves_command.what != What::None) {
                std::fprintf(stderr, "qilin_run: one of the saves' options at a time\n");
                return 2;
            }
            saves_command.what = a == "--list-saves" ? What::List : a == "--export-saves" ? What::Export : a == "--import-saves" ? What::Import : What::Restore;
            if (saves_command.what != What::List) saves_command.value = argv[++k];
        } else if (a == "--gpu") {
            if (!number(argv[++k], d3d.gpu) || d3d.gpu < 0) {
                std::fprintf(stderr, "qilin_run: --gpu takes a device index from 0\n");
                return 2;
            }
        }
    }
    if (d3d.dump_every > 1 && d3d.dump_dir.empty()) {
        std::fprintf(stderr, "qilin_run: --dump-every goes with --dump-frames DIR\n");
        return 2;
    }
    if (d3d.dump_scene_frames && (d3d.dump_dir.empty() || !visit)) {
        std::fprintf(stderr, "qilin_run: --dump-scene goes with --dump-frames DIR and --visit\n");
        return 2;
    }
    if (host::self_playing() && !visit) {
        std::fprintf(stderr, "qilin_run: --play goes with --visit\n");
        return 2;
    }
    if (host::device_script_on() && !headless) {
        std::fprintf(stderr, "qilin_run: --devices goes with --headless\n");
        return 2;
    }
    if (fullscreen && windowed) {
        std::fprintf(stderr, "qilin_run: --fullscreen or --windowed, not both\n");
        return 2;
    }
    if (prepare_disk && (visit || d3d.max_frames || !d3d.dump_dir.empty())) {
        std::fprintf(stderr, "qilin_run: --prepare-shaders goes without --visit, --frames and --dump-frames\n");
        return 2;
    }
    if (prepare_disk) {
        headless = mute = true, reset = false;
        if (!host::clock::is_virtual()) host::clock::use_virtual();
        // (Of the launcher's 18 seconds, with time left to write the caches.)
        d3d.prepare_until = std::chrono::steady_clock::now() + std::chrono::seconds(14);
    }
    if (saves_command.what != host::SavesCommand::What::None)
        return host::run_saves_command(saves_command, data_dir ? qilin::native_path(data_dir) : default_data_dir());
    const std::filesystem::path data_folder = data_dir ? qilin::native_path(data_dir) : default_data_dir();
    // What a player can act on is shown in a box too, but for a run nobody watches.
    std::error_code selftest_ec;
    const bool selftest = std::filesystem::exists(data_folder / "selftest.txt", selftest_ec);  // (it plays on a disk of its own, below)
    // The hard disk of --prepare-shaders: an empty folder that isn't the player's.
    if (prepare_disk) {
        if (selftest) {
            std::printf("qilin_run: a test run waits in the data folder: nothing is made ready before it\n");
            return 0;
        }
        std::error_code ec;
        const std::filesystem::path disk = qilin::native_path(prepare_disk);
        if (!std::filesystem::is_directory(disk, ec) || !std::filesystem::is_empty(disk, ec) || ec || std::filesystem::equivalent(disk, data_folder, ec)) {
            std::fprintf(stderr, "qilin_run: --prepare-shaders takes an empty folder that isn't the data folder\n");
            return 2;
        }
    }
    const bool boxes = !headless && !d3d.max_frames && !selftest;
    host::watch_start(data_folder, boxes);
    if (!path) {
        usage(stderr);
        host::say_no_start(host::NoStart::NoGame, {});
        return 2;
    }
    // The executable, and that it is the one the lifted code was made from.
    const bool image = is_disc_image(path);
    if (game_dir && (image || image_fd >= 0)) {
        std::fprintf(stderr, "qilin_run: a disc image or --game-dir, not both\n");
        return 2;
    }
    auto file = load_game_executable(path);
    qilin::start_step("the game's program read");
    if (!file) {
        std::fprintf(stderr, "qilin_run: %s\n", file.error().c_str());
        host::say_no_start(host::NoStart::Disc, file.error());
        return 2;
    }
    // The lift records the SHA-256 of what it lifted (gen/build.cpp): the
    // pinned USA build, or a release lifted unchecked (build.hpp's kBuilds,
    // named in kBuildName). A lift made with --any-build (no name) runs only
    // with --any-build here too.
    if (const std::string hash = sha256_hex(*file); (hash != gen::kBuildSha256 || !gen::kBuildName[0]) && !any_build) {
        const std::string lifted =
            gen::kBuildName[0] ? std::string(game::kTitle) + " (" + gen::kBuildName + ")" : std::string("an executable lifted with --any-build");
        std::fprintf(stderr,
                     "qilin_run: this is not the build the game was made from, %s: its SHA-256 is %s, not %s.\n"
                     "  Give that release's disc folder, build the game again from this one, or --any-build to try it all the same.\n",
                     lifted.c_str(), hash.c_str(), gen::kBuildSha256);
        host::say_no_start(host::NoStart::Release, lifted);
        return 4;
    }
    // A --game-dir that isn't a folder would only show when the game first
    // opens a file from it, as that file missing (the game's disc-error
    // screen): said here instead, before the window and the sound device open.
    if (std::error_code ec; game_dir && !std::filesystem::is_directory(qilin::native_path(game_dir), ec)) {
        std::fprintf(stderr, "qilin_run: the disc folder %s isn't a folder%s%s\n", game_dir, ec ? ": " : "", ec ? ec.message().c_str() : "");
        host::say_no_start(host::NoStart::Disc, game_dir);
        return 2;
    }
    // A folder that isn't the extracted disc (its parent, or another game's)
    // shows only as the game's disc-error screen: every extracted disc has
    // its default.xbe at the top.
    if (std::error_code ec; game_dir && !std::filesystem::exists(qilin::existing_any_case(qilin::native_path(game_dir) / "default.xbe"), ec))
        std::fprintf(stderr, "qilin_run: the disc folder %s has no default.xbe: is it the extracted disc's own folder?\n", game_dir);
    // The data folder holds the saves, the settings and the game's caches.
    // One that can't be made (a file by that name, no permission) only showed
    // as the game failing to save: said here. A --data-dir given stops the
    // run, as a --game-dir that isn't a folder does; the default goes on,
    // the game as it would be with a damaged hard disk.
    if (std::error_code made_ec, folder_ec; !std::filesystem::create_directories(data_folder, made_ec) &&
                                            !std::filesystem::is_directory(data_folder, folder_ec)) {
        std::error_code absolute_ec;
        const std::filesystem::path shown = std::filesystem::absolute(data_folder, absolute_ec);
        // A file where the folder (or one it's in) would be: said as that,
        // not as the system's "a file already exists".
        std::filesystem::path in_the_way;
        for (std::filesystem::path p = data_folder; !p.empty(); p = p.parent_path()) {
            std::error_code exists_ec;
            if (std::filesystem::exists(p, exists_ec)) {
                if (!std::filesystem::is_directory(p, exists_ec)) in_the_way = p;
                break;
            }
            if (p == p.parent_path()) break;
        }
        const std::string why = !in_the_way.empty() ? "a file, " + qilin::utf8_path(in_the_way) + ", is where a folder should be"
                                : made_ec          ? made_ec.message()
                                : folder_ec        ? folder_ec.message()
                                                   : "it isn't a folder";
        const std::string text = "The data folder " + qilin::utf8_path(absolute_ec ? data_folder : shown) + " can't be used (" + why +
                                 "): the game's saves, settings and caches are kept there.";
        if (data_dir) {
            std::fprintf(stderr, "qilin_run: %s Give --data-dir a folder that can be written to.\n", text.c_str());
            qilin::report_fatal(text.c_str());  // shown on iPadOS (fatal.hpp)
            return 2;
        }
        std::fprintf(stderr, "qilin_run: %s The game runs without them.\n", text.c_str());
    }
    if (!d3d.dump_dir.empty()) {
        std::error_code error;
        std::filesystem::create_directories(qilin::native_path(d3d.dump_dir), error);
        if (error) {
            std::fprintf(stderr, "qilin_run: can't make the frame folder: %s\n", error.message().c_str());
            return 2;
        }
    }
    host::set_memory_map(host::MemoryMap{ram_mb << 20});
    const host::MemoryMap& mm = host::memory_map();
    auto loaded = Xbe::parse(*file);
    if (!loaded) {
        std::fprintf(stderr, "qilin_run: %s: %s\n", path, loaded.error().c_str());
        host::say_no_start(host::NoStart::Disc, loaded.error());
        return 2;
    }
    const Xbe& xbe = *loaded;
    // What the lift found in this build: its XDK symbols and the addresses
    // the runtime hooks or calls by name (gen/build.cpp), before anything
    // registers by them.
    {
        std::vector<host::XdkSymbol> symbols;
        for (size_t k = 0; k < gen::kXdkSymbolCount; ++k)
            symbols.push_back({gen::kXdkSymbols[k].address, gen::kXdkSymbols[k].library, gen::kXdkSymbols[k].name});
        std::vector<host::BuildAddress> addresses;
        for (size_t k = 0; k < gen::kBuildAddressCount; ++k) addresses.push_back({gen::kBuildAddresses[k].name, gen::kBuildAddresses[k].address});
        host::set_build_tables(std::move(symbols), std::move(addresses), std::string_view(gen::kBuildName) == "Japan");
    }
    if (xbe.image_end() > mm.stack_bottom()) {
        std::fprintf(stderr, "qilin_run: the image ends at %08X, inside the stack\n", xbe.image_end());
        return 2;
    }

    // Guest RAM, with the image at its base address.
    // Mapped at 0 and at the kernel's two windows onto it; pages the guest
    // never touches cost nothing. The mapping lasts until the process exits.
    std::string ram_error;
    uint8_t* const ram_base = host::map_guest_ram(mm.ram_size, &ram_error);
    if (!ram_base) {
        std::fprintf(stderr, "qilin_run: can't set up %u MB of guest RAM: %s\n", ram_mb, ram_error.c_str());
        qilin::report_fatal(("Can't set up the guest's memory: " + ram_error).c_str());  // shown on iPadOS (fatal.hpp)
        return 2;
    }
    std::memcpy(ram_base + xbe.base, xbe.image().data(), xbe.image().size());
    rt::Context c{};
    c.mem = ram_base;
    c.mem_size = rt::kVirtualLimit;  // RAM, then the title's virtual memory
    const rt::Mem m{c.mem, c.mem_size};
    // Sections not marked preload stay unloaded until XeLoadSection, as the
    // kernel's loader leaves them: keep their file data and clear their memory.
    {
        std::vector<host::DemandSection> demand;
        const uint32_t headers = xbe.u32(xbe.base + 0x120);
        for (size_t i = 0; i < xbe.sections.size(); ++i) {
            const XbeSection& s = xbe.sections[i];
            host::DemandSection d{headers + 56 * uint32_t(i), s.va, s.vsize, {}};
            if (s.preload()) {
                // Loaded at boot: the kernel's loader counts it loaded once, and its first and last pages shared.
                host::preload_section(c, d.header);
            } else {
                d.bytes.assign(ram_base + s.va, ram_base + s.va + s.rsize);
                std::memset(ram_base + s.va, 0, s.vsize);
            }
            demand.push_back(std::move(d));
        }
        host::set_demand_sections(std::move(demand));
    }

    // Kernel imports: a function's thunk slot keeps 0x80000000 | ordinal, which
    // rt::call_unlifted recognises; a variable's slot gets the address of a
    // zeroed 256-byte object in the kernel data area.
    uint32_t data_slot = mm.kernel_data();
    for (size_t i = 0; i < xbe.kernel_imports.size(); ++i) {
        const uint32_t ordinal = xbe.kernel_imports[i];
        const host::KernelExport* e = host::kernel_export(ordinal);
        const uint32_t slot = xbe.kthunk + 4 * uint32_t(i);
        if (e && e->data) {
            rt::st32(m, slot, data_slot, 0);
            host::init_kernel_data(c, ordinal, data_slot);
            data_slot += 256;
        } else {
            rt::st32(m, slot, host::kernel_addr(ordinal), 0);
        }
    }
    // Read-only data (.rdata with the thunks just filled, DOLBY): read-only
    // from now on. `qilin lift` folds the x87 constants it reads there
    // (lifter.cpp, read_only: preloaded, neither writable nor code), so a
    // write would leave the lifted code out of step with memory; the
    // console has no such protection, so if the game ever wrote there, the
    // run stops at the write, naming it, rather than going on wrong.
    for (const XbeSection& s : xbe.sections) {
        if (!s.preload() || s.writable() || s.code) continue;
        std::string why;
        if (!host::protect_guest_pages(s.va, s.vsize, &why)) {
            std::fprintf(stderr, "qilin_run: can't make %s read-only: %s\n", s.name.c_str(), why.c_str());
            host::say_no_start(host::NoStart::Stopped, why);
            return 2;
        }
    }

    // Code regions, for naming what the game calls: .text's as the lift found them.
    std::vector<host::Region> regions;
    for (size_t k = 0; k < gen::kBuildRegionCount; ++k)
        regions.push_back({gen::kBuildRegions[k].lo, gen::kBuildRegions[k].hi, gen::kBuildRegions[k].name});
    for (const auto& s : xbe.sections)
        if (s.code && s.name != ".text") regions.push_back({s.va, s.va + s.vsize, s.name});
    host::set_regions(std::move(regions));

    // RAM between the image and the main stack, for contiguous memory.
    host::vm().init(c.mem, (xbe.image_end() + 0xFFFFu) & ~0xFFFFu, mm.stack_bottom() & ~0xFFFFu);
    // And the title's virtual memory, above it.
    host::virtual_memory().init(c.mem, mm.ram_size, rt::kVirtualLimit, true);
    host::register_xapi();
    host::register_game_fixes();
    // One copy of the game at a time on the data folder (a second
    // double-click, a shortcut while the launcher's copy runs): two would
    // write over each other's saves and settings.
    // Started again by a player, it brings the running game's window forward
    // and ends; what no window shows for (another folder's copy) is said.
    // (Asked for once without waiting: a second double-click answers at once.)
    std::string note;
    bool locked = platform::lock_folder(data_folder, "qilin_run.lock", 0, &note);
    const bool forward = !locked && !headless && !d3d.max_frames && host::bring_running_game_forward();
    if (!locked) locked = platform::lock_folder(data_folder, "qilin_run.lock", 3000, &note);
    if (!locked && forward) {
        std::printf("qilin_run: the game is running already: its window was brought forward\n");
        return 0;
    }
    if (!locked) {
        host::say_running_already(data_folder, !headless);
        return 5;
    } else if (!note.empty()) {
        std::printf("qilin_run: %s\n", note.c_str());
    }
    // The settings (ghoulies.ini in the data folder): written with the defaults
    // the first time. Read once the folder is this run's: a copy still closing
    // writes them, and what was read before would be written back over it.
    std::error_code first_ec;
    bool first_start = std::filesystem::symlink_status(platform::settings_file(data_folder), first_ec).type() == std::filesystem::file_type::not_found;
    // (Before the first start no settings are written: that start would not be known for one, and not take the computer's language.)
    static platform::Settings settings = prepare_disk && first_start ? platform::default_settings() : platform::load_settings(data_folder);
    if (boxes) host::set_box_language(settings, first_start);
    host::log_computer();
    host::check_data_folder(data_folder, boxes);
    // What a crash or a power cut in the middle of a write left (the
    // settings, the pipeline cache): the folder is this run's alone now.
    if (const size_t stale = platform::remove_stale_temporaries(data_folder))
        std::printf("qilin_run: removed %zu unfinished temporary file%s left in the data folder by an earlier run\n", stale,
                    stale == 1 ? "" : "s");
    if (!selftest && !prepare_disk) host::look_after_saves(data_folder, settings, boxes);
    if (boxes) host::look_for_last_end(data_folder);
    if (reset) reset = host::reset_settings(data_folder);
#if !defined(QILIN_IOS) && !defined(__ANDROID__)  // (there the system ends a start for reasons of its own)
    if (boxes && host::note_start(data_folder, !reset)) reset = true;
#endif
    // The graphics driver takes its time to load: from here on, on a thread, while the window is made. Not before the start is
    // noted: that decides whether other programs' overlays are left out, and counts a start one of them ended as it loaded.
    const gfx::DriverAhead driver;
    if (reset) settings = platform::load_settings(data_folder), first_start = true;
    host::log_settings(settings);
    fullscreen = (fullscreen || settings.fullscreen) && !windowed;
#if defined(__linux__) && !defined(__ANDROID__)
    // Steam's game mode (gamescope) shows every window over the whole screen:
    // one of three quarters of it was drawn small and enlarged, blurred.
    if (!windowed && !headless) {
        const char* const desktop = SDL_getenv("XDG_CURRENT_DESKTOP");
        const char* const gamescope = SDL_getenv("GAMESCOPE_WAYLAND_DISPLAY");
        fullscreen = fullscreen || (desktop && std::string_view(desktop) == "gamescope") || (gamescope && *gamescope);
    }
#endif
    if (!audio_channels) audio_channels = settings.channels;
    if (std::string_view(gen::kBuildName) == "Japan")
        settings.language_mask = (1u << 1) | (1u << 2) | (1u << 7) | (1u << 8);
    // No settings yet: the computer's language, as an Xbox has its owner's. The launcher spoke it already,
    // and the game and its menu then began in English.
    if (first_start && boxes) {
        const uint32_t spoken = host::computers_language(settings);
        if (spoken && spoken != settings.language) {
            settings.language = spoken;
            platform::save_settings(data_folder, settings);
            host::log_settings(settings);
        }
    }
    if (!settings.supports_language(settings.language)) settings.language = 1;
    host::set_console_language(settings.language);
    // The picture's shape (auto: the main screen's; headless, 16:9), which
    // the game reads as it starts: the window opens at it too.
    const float aspect = host::game_aspect_ratio(platform::aspect_ratio(settings, headless ? 0.0f : platform::Window::main_screen_aspect()));
    host::set_game_aspect(m, aspect, false, float(settings.view_width) / 100.0f);
    d3d.settings = &settings;
    d3d.settings_folder = qilin::utf8_path(data_folder);
    // The window: where there's no display, the game still runs and draws.
    std::unique_ptr<platform::Window> window;
    if (!headless) {
        std::string why;
        window = platform::Window::create("Grabbed by the Ghoulies", uint32_t(std::lround(480.0f * aspect)), 480, fullscreen, &why, false,
                                          data_folder / "window.txt");
        // Without one there's no input, menu or way to close it: the game
        // ran on unseen, with sound, until ended in the task manager. A
        // run that stops by itself (--frames) goes on as --headless does.
        if (!window && !d3d.max_frames) {
            std::fprintf(stderr, "qilin_run: can't open the game's window (%s); check the graphics driver supports Vulkan 1.3\n", why.c_str());
            host::say_no_start(host::NoStart::Picture, why);
            return 3;
        }
        if (!window) std::printf("qilin_run: no window (%s); running without one\n", why.c_str());
    }
    if (window) host::come_forward_when_asked();
    // Controllers, read through the window's events; without a window, none.
    std::unique_ptr<platform::Input> input;
    if (window) {
        input = std::make_unique<platform::Input>();
        input->start();
        input->set_keys(settings.keys);
        input->set_pad(settings.pad);
        input->set_rumble(settings.rumble);
    } else if (host::device_script_on()) {
        host::device_script_only();
        input = std::make_unique<platform::Input>();
        input->start();
        input->configure(settings);  // (the settings menu does it otherwise)
    }
    d3d.window = window.get();
    d3d.input = input.get();
    host::register_xinput(input.get());
    // Outside the partitions, so the game's disk never sees it.
    d3d.pipeline_cache = qilin::utf8_path(data_folder / "vulkan_pipelines.cache");
    qilin::start_step("the settings, the window and the controllers");
    host::register_d3d(d3d);
    // Sound: the mixer's output to the default playback device, unless asked not to.
    std::unique_ptr<platform::AudioOut> sound;
    if (!headless && !mute) {
        sound = std::make_unique<platform::AudioOut>();
        sound->start(audio::kOutputRate, audio_channels, settings.sound_device); // keep retrying during an outage
    }
    if (sound && !dump_heard.empty()) std::fprintf(stderr, "qilin_run: --dump-heard is for runs without a sound device (--mute, --headless): left out\n"), dump_heard.clear();
    host::set_audio_surround(sound ? sound->surround() : !dump_heard.empty() && audio_channels == 6);
    qilin::start_step("the sound device");
    host::register_dsound(dump_audio, sound.get());
    host::follow_sounds(log_sounds, dump_heard, audio_channels == 6 ? 6 : 2);
    struct RuntimeLifetime {
        ~RuntimeLifetime() { host::shutdown_player(); }
    } runtime_lifetime; // before output, controllers and window, including normal main() return
    host::register_kernel();
    // The disc: the folder given, or the game's (its default.xbe's folder).
    const std::filesystem::path game_path = qilin::native_path(path);
    std::error_code dir_ec;
    std::filesystem::path disc = game_dir                                       ? qilin::native_path(game_dir)
                                 : std::filesystem::is_directory(game_path, dir_ec) ? game_path
                                                                                 : game_path.parent_path();
    if (disc.empty()) disc = ".";
    std::filesystem::path data = data_folder;
    // Whole paths: a relative one (default.xbe given from the disc's own
    // folder, or "disc" from a script's) made the drive's root a path with
    // no parent, and the game's open of the disc's root failed as if the
    // folder weren't there.
    if (std::error_code ec; disc.is_relative()) {
        if (auto whole = std::filesystem::absolute(disc, ec); !ec) disc = whole;
    }
    if (std::error_code ec; data.is_relative()) {
        if (auto whole = std::filesystem::absolute(data, ec); !ec) data = whole;
    }
    // A test run (selftest.txt, which the Direct3D side plays) gets a hard
    // disk of its own, empty each time: the player's saves aren't touched,
    // and the run starts the same way every time.
    if (prepare_disk) {
        std::error_code ec;
        data = std::filesystem::absolute(qilin::native_path(prepare_disk), ec);
    } else if (std::error_code ec; std::filesystem::exists(data / "selftest.txt", ec)) {
        data /= "selftest-disk";
        std::filesystem::remove_all(data, ec);
        std::filesystem::create_directories(data, ec);
    } else if (visit) {  // so do the scenes visited (--visit)
        data /= "visit-disk";
        std::filesystem::remove_all(data, ec);
        std::filesystem::create_directories(data, ec);
    }
    data = qilin::long_folder(data);  // (the save history's names add well over a hundred characters)
    if (std::string why; visit && !host::set_scene_tour(visit, disc, &why)) {
        std::fprintf(stderr, "qilin_run: --visit: %s\n", why.c_str());
        return 2;
    }
    // Played from the image: its files as if they were in a folder of its name,
    // or in default.xbe's.
    if (image || image_fd >= 0) {
        disc = qilin::normal_path(image ? qilin::existing_any_case(disc / game_path.filename()) : disc);
        std::string why;
        if (!(image ? host::disc_image::mount(disc, disc, &why) : host::disc_image::mount_descriptor(image_fd, disc, &why))) {
            std::fprintf(stderr, "qilin_run: the disc image can't be read: %s\n", why.c_str());
            host::say_no_start(host::NoStart::Disc, why);
            return 2;
        }
    }
    host::check_disc_folder(disc, boxes);
    host::start_log_thread();  // from here on no line keeps the game waiting for a disk
    // (With --virtual-time the game makes its copies of the disc's files, which mods would get into.)
    if (!settings.mods.empty() && host::clock::is_virtual_console()) std::printf("qilin_run: the mods are left out with --virtual-time\n");
    host::mods::start(data_folder / "mods", host::clock::is_virtual_console() ? std::vector<std::string>() : settings.mods, disc);
    // (With --virtual-time for the same reason only where it is asked for: QILIN_OTHER_GHOULS, a developer's, and a data folder of its own.)
    if (!host::clock::is_virtual_console() || std::getenv("QILIN_OTHER_GHOULS")) host::other_ghouls::start(data_folder / "other_ghouls", disc);
    // The warm-up within a third of the computer's memory. (QILIN_WARM_DISC, a developer's: in a
    // headless run too, with all that is read ahead of the game as with a window.)
    const int memory_mb = SDL_GetSystemRAM();
    host::register_kernel_io({disc, data, !headless || std::getenv("QILIN_WARM_DISC"), memory_mb > 0 ? uint64_t(memory_mb) * (1u << 20) / 3 : UINT64_MAX, true});
    host::ready::set_folders(disc, data_folder / "ready_pipelines.bin", prepare_disk != nullptr);
    std::printf("qilin_run: disc %s, hard disk %s\n", host::log_path(disc).c_str(), host::log_path(data).c_str());
    host::log_run();

    // The main thread: its information block (fs:[0] = end of the exception
    // chain), the C runtime's default x87 control word, and main's arguments.
    // The kernel puts the thread's TLS block at the top of its stack, below
    // StackBase, and starts the stack under it.
    const uint32_t tls = tls_size(m);
    host::init_main_thread(c, mm.kpcr(), mm.kthread(), mm.stack_top(), host::MemoryMap::kStackSize, tls);
    // Before init_main, which copies these registers as the starting state of
    // every thread created later and of DPCs: the kernel starts each thread
    // with this control word (all exceptions masked, 53-bit precision).
    c.fpcw = 0x027F;
    host::sched::init_main(c, mm.kthread(), host::call_guest);  // the scheduler, with this as the main thread
    if (tls) init_tls(c, mm.stack_top() - tls);
    c.esp = (mm.stack_top() - tls) & ~15u;
    for (int k = 0; k < 3; ++k) push(c, 0);  // main(argc, argv, envp)
    push(c, host::kReturnSentinel);
    host::set_current(&c);

    std::printf("qilin_run: %u MB of guest RAM, %zu replacements registered; starting XAPI and the C runtime\n", ram_mb, host::hle_count());
    qilin::start_step("the disc, the hard disk and the game's memory");
    crt_startup(c);
    const uint32_t game_main = host::build_address("game main");
    std::printf("qilin_run: calling main at %08X\n", game_main);
    rt::call(c, game_main);
    if (c.ret_to != host::kReturnSentinel) rt::trap(game_main, "main returned somewhere else");
    std::printf("qilin_run: main returned %u\n", c.eax);
    return 0;
}
