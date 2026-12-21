// iPadOS and iOS (QILIN_IOS builds only): the game's main, as Toy
// Commander's shinobi/src/main.cpp has it there. SDL's own main
// (SDL_main.h) starts UIKit and calls this file's main, renamed SDL_main, on
// the main thread, which then owns the loop as on a desktop: SDL's events
// pump UIKit's run loop. There's no command line: the game's data is the
// extracted disc folder in the app's Documents (where the Mac app's "Play on
// iPad" copies it, as Documents/<the folder's name>), and run.cpp's main
// (qilin_game_main) is called with --game-dir, the folder's default.xbe and
// --data-dir Documents/qilin/ghoulies, on a 16 MB stack.
//
// QILIN_IOS_SELFTEST=1 (CI, the Simulator, no game data): the start-up as far
// as it goes without the game's folder, then guest RAM mapped and checked at
// its three addresses, and a window drawn with MoltenVK, all logged.
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "gfx.hpp"
#include "guest.hpp"
#include "host.hpp"
#include "ios.hpp"
#include "path.hpp"
#include "window.hpp"

int qilin_game_main(int argc, char** argv);  // run.cpp

namespace {

namespace ios = qilin::platform::ios;

constexpr const char* kGame = "ghoulies";
constexpr const char* kTitle = "Grabbed by the Ghoulies";

bool same_name(const std::string& a, const char* b) {
    return a.size() == std::strlen(b) &&
           std::equal(a.begin(), a.end(), b, [](char x, char y) { return std::tolower(uint8_t(x)) == std::tolower(uint8_t(y)); });
}

// `folder`'s default.xbe (any case: a copy from a PC may have changed it),
// or empty.
std::filesystem::path boot_file(const std::filesystem::path& folder) {
    std::error_code ec;
    for (std::filesystem::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec))
        if (same_name(qilin::utf8_path(it->path().filename()), "default.xbe") && it->is_regular_file(ec)) return it->path();
    return {};
}

// The game's folder: the one folder in Documents holding default.xbe (or
// Documents itself, if the folder's contents were copied there). Names
// starting with a dot (the Mac's "._" files) are skipped, and the data
// folder. None, or more than one: a message saying what to do, and "Check
// again". Empty in the self test.
std::filesystem::path game_folder() {
    const std::filesystem::path docs = ios::documents();
    for (;;) {
        std::vector<std::filesystem::path> found;
        if (!boot_file(docs).empty()) found.push_back(docs);
        std::error_code ec;
        for (std::filesystem::directory_iterator it(docs, ec), end; !ec && it != end; it.increment(ec)) {
            const std::string name = qilin::utf8_path(it->path().filename());
            if (name.empty() || name[0] == '.' || name == "qilin" || name == "Inbox" || !it->is_directory(ec)) continue;
            if (!boot_file(it->path()).empty()) found.push_back(it->path());
        }
        std::sort(found.begin(), found.end());
        if (found.size() == 1) return found[0];
        std::string text;
        if (found.empty()) {
            text = std::string("No game data here yet. ") + kTitle +
                   " is built from your own disc: put the folder you extracted it into (with default.xbe and the bundles, "
                   "demand and xwavebank folders) in this app's folder. The Mac app's \"Play on iPad\" copies it there; or use "
                   "the Files app (On My iPad, " + kTitle + "). Then press Check again.";
        } else {
            text = "There's more than one game folder in this app's folder:";
            for (const auto& f : found) text += " " + (f == docs ? std::string("(the app's folder itself)") : qilin::utf8_path(f.filename())) + ",";
            text.back() = '.';
            text += std::string(" Leave only one there (the Files app: On My iPad, ") + kTitle + "), then press Check again.";
        }
        if (ios::self_test()) {
            std::fprintf(stderr, "QILIN_IOS_SELFTEST: no game data: %s\n", text.c_str());
            return {};
        }
        if (!ios::ask(found.empty() ? "No game data" : "More than one game folder", text.c_str(), "Check again", "Quit")) {
            std::fflush(nullptr);
            std::_Exit(0);
        }
    }
}

[[noreturn]] void self_test_failed(const std::string& why) {
    std::fprintf(stderr, "QILIN_IOS_SELFTEST: failed: %s\n", why.c_str());
    std::fflush(nullptr);
    std::_Exit(1);
}

// The self test's second half, on the game's big stack: guest RAM as the game
// maps it (the Mach memory object's three views), then the window and
// MoltenVK's device, a few frames presented.
int self_test(void*) {
    std::string error;
    uint8_t* ram = qilin::host::map_guest_ram(qilin::host::kRetailRamMb << 20, &error);
    if (!ram) self_test_failed("guest RAM: " + error);
    ram[0x1234] = 0x5A;
    if (ram[qilin::rt::kRamCachedAlias + 0x1234] != 0x5A || ram[qilin::rt::kRamWriteCombinedAlias + 0x1234] != 0x5A)
        self_test_failed("guest RAM's views aren't the same memory");
    ram[qilin::rt::kRamWriteCombinedAlias + 0x2345] = 0xA5;
    if (ram[0x2345] != 0xA5) self_test_failed("guest RAM's write-combined view isn't RAM");
    std::fprintf(stderr, "QILIN_IOS_SELFTEST: guest RAM: %u MB, seen at 00000000, %08X and %08X\n", qilin::host::kRetailRamMb,
                 qilin::rt::kRamCachedAlias, qilin::rt::kRamWriteCombinedAlias);

    auto window = qilin::platform::Window::create(kTitle, 640, 480, true, &error);
    if (!window) self_test_failed(error);
    qilin::gfx::Config gc;
    gc.surface.instance_extensions = window->vulkan_instance_extensions();
    gc.surface.loader = window->vulkan_loader();
    qilin::platform::Window* w = window.get();
    gc.surface.create = [w](void* instance, std::string* e) { return w->create_surface(instance, e); };
    gc.surface.size = [w](uint32_t* pw, uint32_t* ph) { w->pixel_size(pw, ph); };
    auto renderer = qilin::gfx::Renderer::create(gc, &error);
    if (!renderer) self_test_failed("the renderer: " + error);
    std::fprintf(stderr, "QILIN_IOS_SELFTEST: drawing with %s\n", renderer->device_name().c_str());
    const float grey[4] = {0.2f, 0.2f, 0.2f, 1.0f};
    for (int frame = 0; frame < 60; ++frame) {
        w->pump();
        if (w->quit_requested()) {
            std::fprintf(stderr, "QILIN_IOS_SELFTEST: the window was closed at frame %d\n", frame);
            break;
        }
        if (frame < 3 || frame % 20 == 0) std::fprintf(stderr, "QILIN_IOS_SELFTEST: frame %d\n", frame);
        renderer->clear(nullptr, 0, qilin::gfx::kClearColor, grey, 1.0f, 0);
        renderer->present();
    }
    renderer->park(true);  // as the background does: the GPU's work finished
    renderer->park(false);
    std::fprintf(stderr, "QILIN_IOS_SELFTEST: %llu frames presented\n", static_cast<unsigned long long>(renderer->frames_presented()));
    std::fprintf(stderr, "QILIN_IOS_SELFTEST: passed\n");
    std::fflush(nullptr);
    std::_Exit(0);  // what a quit does: no teardown
}

std::string g_program, g_folder, g_xbe, g_data;
std::vector<char*> g_args;

int play(void*) {
    try {
        const int code = qilin_game_main(int(g_args.size()) - 1, g_args.data());
        if (code != 0) {
            const std::string text = "The game couldn't start (" + std::to_string(code) + ").";
            ios::show_fatal(text.c_str());
        }
        return code;
    } catch (const std::exception& e) {  // nothing may be thrown past the stack's switch
        std::fprintf(stderr, "qilin: %s\n", e.what());
        ios::show_fatal(e.what());
    } catch (...) {
        std::fprintf(stderr, "qilin: an exception nobody caught\n");
        ios::show_fatal("An exception nobody caught.");
    }
    std::fflush(nullptr);
    std::_Exit(3);
}

}  // namespace

int main(int argc, char** argv) {
    qilin::host::announce_build(kTitle);  // log.txt's first line once start has made it the output
    ios::start(kGame, kTitle);
    std::printf("qilin_run: %s on iPadOS: Documents %s\n", kTitle, qilin::utf8_path(ios::documents()).c_str());
    if (ios::self_test()) ios::log_endings();
    const std::filesystem::path folder = game_folder();
    // On a stack as large as Windows gives the desktop game (iOS gives the
    // main thread 1 MB).
    constexpr size_t kStack = size_t(16) << 20;
    if (ios::self_test()) return ios::run_on_big_stack(self_test, nullptr, kStack);
    g_program = argc > 0 && argv[0] ? argv[0] : "Ghoulies";
    g_folder = qilin::utf8_path(folder);
    g_xbe = qilin::utf8_path(boot_file(folder));
    g_data = qilin::utf8_path(ios::data_folder());
    g_args = {g_program.data(), const_cast<char*>("--game-dir"), g_folder.data(), const_cast<char*>("--data-dir"), g_data.data(),
              g_xbe.data(), nullptr};
    return ios::run_on_big_stack(play, nullptr, kStack);
}
