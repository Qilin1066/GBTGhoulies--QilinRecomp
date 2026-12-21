// iPadOS and iOS (ios.hpp): QILIN_IOS builds only.
#include "ios.hpp"

#include <SDL3/SDL.h>
#include <TargetConditionals.h>
#include <execinfo.h>
#include <fcntl.h>
#include <pthread.h>
#include <sys/mman.h>
#include <unistd.h>

#include <atomic>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

// The Vulkan types only (VK_NO_PROTOTYPES, qilin_volk's): the functions
// come from MoltenVK's vkGetInstanceProcAddr. Not volk: its pointers share
// MoltenVK's names (moltenvk.cpp).
#include <vulkan/vulkan_core.h>
#include <vulkan/vulkan_metal.h>

#include "build_line.hpp"
#include "fatal.hpp"
#include "path.hpp"

// Calls fn(arg) with the stack pointer at `top` (rounded down to 16 bytes),
// and puts the caller's back after it. The frame pointer chain runs on into
// the caller's frame, so backtraces cross over. fn must not throw.
extern "C" int qilin_call_on_stack(void* arg, int (*fn)(void*), void* top);
#if defined(__aarch64__)
asm(R"(
	.text
	.globl _qilin_call_on_stack
	.p2align 2
_qilin_call_on_stack:
	stp x29, x30, [sp, #-16]!
	mov x29, sp
	and x2, x2, #0xfffffffffffffff0
	mov sp, x2
	blr x1
	mov sp, x29
	ldp x29, x30, [sp], #16
	ret
)");
#elif defined(__x86_64__)
asm(R"(
	.text
	.globl _qilin_call_on_stack
	.p2align 4
_qilin_call_on_stack:
	pushq %rbp
	movq %rsp, %rbp
	andq $-16, %rdx
	movq %rdx, %rsp
	callq *%rsi
	movq %rbp, %rsp
	popq %rbp
	retq
)");
#else
#error "no stack switch for this processor (platform/ios.cpp)"
#endif

namespace qilin::platform::ios {
namespace {

std::string g_game = "qilin", g_title = "Qilin";
// In the data folder: what stopped the game on a thread that couldn't show
// it (show_fatal), shown at the next start.
constexpr const char* kLastStop = "last-stop.txt";
char g_last_stop_file[1024] = "";  // its path, made at the start: keep_stop may run in a fault handler

std::string where_the_log_is() { return "The log is in the Files app: On My iPad, " + g_title + ", qilin, " + g_game + ", log.txt."; }

[[noreturn]] void die(const char* text) {
    std::fprintf(stderr, "qilin: %s\n", text);
    std::fflush(nullptr);
    show_fatal(text);
    std::_Exit(3);
}

}  // namespace

bool self_test() {
    static const bool on = [] {
        const char* v = std::getenv("QILIN_IOS_SELFTEST");
        return v && *v && *v != '0';
    }();
    return on;
}

std::filesystem::path documents() {
    // An app's HOME is its own container; Documents is made with it.
    const char* home = std::getenv("HOME");
    if (!home || !*home) die("no HOME: can't find the app's Documents folder");
    return std::filesystem::path(home) / "Documents";
}

std::filesystem::path data_folder() { return documents() / "qilin" / g_game; }

void start(const char* game, const char* title) {
    g_game = game;
    g_title = title;
    // The home indicator hidden, and a swipe from any edge kept for the game
    // first (a second swipe goes to the system): SDL's "2". Landscape only.
    SDL_SetHint(SDL_HINT_IOS_HIDE_HOME_INDICATOR, "2");
    SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight");
#if TARGET_OS_SIMULATOR
    // The Simulator's Metal (GPU family Apple 2, argument buffers tier 1)
    // aborts in MoltenVK's argument-buffer descriptors at the first
    // vkUpdateDescriptorSets (Toy Commander's CI found it): MoltenVK binds
    // resources directly there instead. A real iPad keeps MoltenVK's default.
    setenv("MVK_CONFIG_USE_METAL_ARGUMENT_BUFFERS", "0", 0);
#endif
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        std::fprintf(stderr, "qilin: SDL can't start: %s\n", SDL_GetError());
        std::_Exit(3);
    }
    g_fatal_hook = show_fatal;
    g_keep_stop_hook = keep_stop;
    const std::filesystem::path data = data_folder();
    std::error_code ec;
    std::filesystem::create_directories(data, ec);
    // What stopped the game last time, where it couldn't be shown then
    // (show_fatal): read now, shown once the log is in place.
    std::string last_stop;
    if (std::FILE* f = qilin::open_file(data / kLastStop, "r")) {
        char text[1024];
        last_stop.assign(text, std::fread(text, 1, sizeof text, f));
        std::fclose(f);
        std::filesystem::remove(data / kLastStop, ec);
    }
    if (const std::string file = qilin::utf8_path(data / kLastStop); file.size() < sizeof g_last_stop_file)
        std::memcpy(g_last_stop_file, file.c_str(), file.size() + 1);
    const auto say_last_stop = [&] {
        if (last_stop.empty()) return;
        const std::string title = g_title + " stopped last time";
        // (This start's log has replaced that run's: the message is what's left of it.)
        const std::string text = last_stop + "\n\nIf it happens again, look at the log before starting the game once more. " + where_the_log_is();
        tell(title.c_str(), text.c_str());
    };
    const char* log = std::getenv("QILIN_LOG");
    if (log && std::strcmp(log, "console") == 0) {
        say_build_line(stdout);  // the console's first line, made before start (build_line.hpp)
        return say_last_stop();
    }
    // Nobody sees an app's output: it goes to the data folder, which the
    // Files app shows, for a report (the self test's too: CI reads it from
    // the Simulator's app container). The runtime writes to both stdout
    // and stderr: one file, the same open file, so neither overwrites the
    // other. (Not freopen: failing, it would close the stream all the same,
    // and every later message would be written to a closed one. Opened
    // first, then put under both descriptors; from Billy Hatcher's host.)
    const std::string file = qilin::utf8_path(data / "log.txt");
    const int fd = open(file.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_APPEND, 0644);
    if (fd >= 0) {
        std::fflush(nullptr);
        if (dup2(fd, STDERR_FILENO) >= 0) std::setvbuf(stderr, nullptr, _IONBF, 0);
        if (dup2(fd, STDOUT_FILENO) >= 0) std::setvbuf(stdout, nullptr, _IOLBF, 0);
        close(fd);
    }
    say_build_line(stdout);  // the log's first line, made before start (build_line.hpp)
    say_last_stop();
}

void tell(const char* title, const char* text) {
    std::fprintf(stderr, "qilin: %s: %s\n", title, text);
    if (self_test()) return;
    if (!SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_INFORMATION, title, text, nullptr))
        std::fprintf(stderr, "qilin: can't show the message: %s\n", SDL_GetError());
}

bool ask(const char* title, const char* text, const char* yes, const char* no) {
    std::fprintf(stderr, "qilin: %s: %s\n", title, text);
    if (self_test()) return false;
    const SDL_MessageBoxButtonData buttons[] = {
        {SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 1, yes},
        {SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 0, no},
    };
    SDL_MessageBoxData box{};
    box.flags = SDL_MESSAGEBOX_INFORMATION;
    box.title = title;
    box.message = text;
    box.numbuttons = 2;
    box.buttons = buttons;
    int pressed = 0;
    if (!SDL_ShowMessageBox(&box, &pressed)) {
        std::fprintf(stderr, "qilin: can't show the message: %s\n", SDL_GetError());
        return false;
    }
    return pressed == 1;
}

void keep_stop(const char* message, size_t length) {
    if (!g_last_stop_file[0]) return;
    const int fd = open(g_last_stop_file, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return;
    [[maybe_unused]] const ssize_t written = write(fd, message, length);
    if (g_build_line_size) {  // which build stopped (build_line.hpp)
        [[maybe_unused]] const ssize_t gap = write(fd, "\n\n", 2);
        [[maybe_unused]] const ssize_t build = write(fd, g_build_line, g_build_line_size);
    }
    close(fd);
}

void show_fatal(const char* message) {
    std::fflush(nullptr);
    if (self_test()) return;  // the log has it
    static std::atomic<bool> showing{false};  // a stop while showing one: the first is enough
    if (showing.exchange(true)) return;
    if (!pthread_main_np()) {
        // A message is UIKit's, which is the main thread's, and that thread
        // is waiting for its turn at the guest's processor, which the
        // stopped thread holds: asking it to show one would wait for ever.
        // Kept for the next start instead (start), and the app ends.
        keep_stop(message, std::strlen(message));
        return;
    }
    std::string text = std::string(message) + "\n\n" + where_the_log_is();
    if (g_build_line_size) text += std::string("\n\n") + g_build_line;  // which build (build_line.hpp)
    const std::string title = g_title + " stopped";
    if (!SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, title.c_str(), text.c_str(), nullptr))
        std::fprintf(stderr, "qilin: can't show the message: %s\n", SDL_GetError());
}

int run_on_big_stack(int (*body)(void*), void* arg, size_t bytes) {
    // A guard region below it: running off the end faults at once.
    constexpr size_t kGuard = 64 * 1024;
    bytes = (bytes + kGuard - 1) & ~(kGuard - 1);
    void* p = mmap(nullptr, bytes + kGuard, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (p == MAP_FAILED) die("can't make the game's stack");
    if (mprotect(p, kGuard, PROT_NONE) != 0) die("can't guard the game's stack");
    return qilin_call_on_stack(arg, body, static_cast<char*>(p) + kGuard + bytes);
}

std::vector<const char*> vulkan_instance_extensions() {
    return {VK_KHR_SURFACE_EXTENSION_NAME, VK_EXT_METAL_SURFACE_EXTENSION_NAME};
}

uint64_t create_metal_surface(void* metal_layer, void* instance, std::string* error) {
    if (!metal_layer) {
        *error = "the window's Metal view has no layer";
        return 0;
    }
    const auto gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(moltenvk_loader());
    const auto create = reinterpret_cast<PFN_vkCreateMetalSurfaceEXT>(gipa(static_cast<VkInstance>(instance), "vkCreateMetalSurfaceEXT"));
    if (!create) {
        *error = "MoltenVK has no vkCreateMetalSurfaceEXT";
        return 0;
    }
    VkMetalSurfaceCreateInfoEXT info{};
    info.sType = VK_STRUCTURE_TYPE_METAL_SURFACE_CREATE_INFO_EXT;
    info.pLayer = static_cast<const CAMetalLayer*>(metal_layer);
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    if (const VkResult r = create(static_cast<VkInstance>(instance), &info, nullptr, &surface); r != VK_SUCCESS) {
        *error = "can't make a Vulkan surface for the window's Metal layer (VkResult " + std::to_string(int(r)) + ")";
        return 0;
    }
    return uint64_t(surface);
}

bool safe_area(SDL_Window* window, float* x, float* y, float* w, float* h) {
    SDL_Rect r{};
    if (!window || !SDL_GetWindowSafeArea(window, &r) || r.w <= 0 || r.h <= 0) return false;
    *x = float(r.x), *y = float(r.y), *w = float(r.w), *h = float(r.h);
    return true;
}

namespace {
void say_where(const char* what) {
    std::fprintf(stderr, "QILIN_IOS_SELFTEST: ended by %s\n", what);
    void* frames[64];
    const int n = backtrace(frames, 64);
    backtrace_symbols_fd(frames, n, 2);
}
void on_signal(int sig) {
    say_where(sig == SIGSEGV ? "SIGSEGV" : sig == SIGBUS ? "SIGBUS" : sig == SIGABRT ? "SIGABRT" : sig == SIGILL ? "SIGILL" : sig == SIGTRAP ? "SIGTRAP" : "a signal");
    std::signal(sig, SIG_DFL);
    std::raise(sig);
}
}  // namespace

void log_endings() {
    for (int sig : {SIGSEGV, SIGBUS, SIGABRT, SIGILL, SIGTRAP, SIGPIPE}) std::signal(sig, on_signal);
    std::atexit([] { say_where("exit()"); });
}

}  // namespace qilin::platform::ios
