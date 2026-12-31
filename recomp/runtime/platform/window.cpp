#include "window.hpp"

#include "file_store.hpp"
#include "file_worker.hpp"
#include "input.hpp"
#include "phone.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <limits>
#include <string>
#include <utility>
#include <SDL3/SDL.h>

#include <cstdio>
#define SDL_MAIN_HANDLED  // the runtime's own main() starts everything; SDL is told it's ready
#include <SDL3/SDL_main.h>
#include <SDL3/SDL_vulkan.h>
#if defined(__APPLE__)
#include <SDL3/SDL_metal.h>
#include <vulkan/vulkan_core.h>
#define VK_USE_PLATFORM_METAL_EXT 1
#include <vulkan/vulkan_metal.h>
#endif

#include <cstdlib>

#if defined(QILIN_IOS)
#include <SDL3/SDL_metal.h>

#include <atomic>
#include <chrono>

#include "ios.hpp"
#endif
#if defined(_WIN32)
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <atomic>
#endif

namespace qilin::platform {
namespace {

#if !defined(QILIN_IOS)
bool valid_window_size(uint32_t width, uint32_t height) {
    constexpr auto limit = uint32_t(std::numeric_limits<int>::max());
    return width > 0 && width <= limit && height > 0 && height <= limit;
}

// Scale to three quarters of the usable area each way, keeping the game's
// aspect ratio: a window, not nearly the whole screen (at 90% a 21:9 picture
// on a 3440x1440 screen opened at 2985x1289). F11 or the settings give full screen.
void fit_window_size(int& width, int& height, const SDL_Rect& usable) {
    if (usable.w <= 0 || usable.h <= 0) return;
    const double fit = std::min(double(usable.w) * 0.75 / width, double(usable.h) * 0.75 / height);
    width = std::max(1, int(width * fit));
    height = std::max(1, int(height * fit));
}

#if !defined(__ANDROID__)
// The usable part of every screen, the main one first.
std::vector<PlaceRect> usable_areas(std::vector<SDL_DisplayID>* which = nullptr) {
    std::vector<PlaceRect> areas;
    int n = 0;
    const SDL_DisplayID main = SDL_GetPrimaryDisplay();
    SDL_DisplayID* ids = SDL_GetDisplays(&n);
    if (!ids) return areas;
    std::stable_partition(ids, ids + n, [&](SDL_DisplayID id) { return id == main; });
    for (int i = 0; i < n; ++i)
        if (SDL_Rect r{}; SDL_GetDisplayUsableBounds(ids[i], &r) && r.w > 0 && r.h > 0) {
            areas.push_back({r.x, r.y, r.w, r.h});
            if (which) which->push_back(ids[i]);
        }
    SDL_free(ids);
    return areas;
}
#endif
#endif

#if defined(_WIN32)
// While the player drags or resizes the window by its frame, or has its
// system menu open, Windows keeps the thread inside SDL's event pump until
// they let go. SDL hands the hook the message that begins it.
bool SDLCALL on_windows_message(void* user, MSG* msg) {
    if (msg->message == WM_ENTERSIZEMOVE || msg->message == WM_ENTERMENULOOP) static_cast<Window*>(user)->held(true);
    return true;
}

// Told by the system, on a thread of its own, as the screens go dark or light
// up, from Windows 8 on. (WM_POWERBROADCAST goes to the window's procedure
// alone, SDL's, past the hook above.)
std::atomic<bool> g_screen_dark{false};
ULONG CALLBACK on_power(void*, ULONG type, void* setting) {
    const auto* const now = static_cast<const POWERBROADCAST_SETTING*>(setting);
    if (type == PBT_POWERSETTINGCHANGE && now && now->DataLength >= sizeof(DWORD)) {
        DWORD state = 1;  // 0: off, 1: on, 2: dimmed
        std::memcpy(&state, now->Data, sizeof state);
        // (How it is now comes at once: dark from the start, it isn't one gone dark.)
        static std::atomic<bool> lit{false};
        const bool was = lit.exchange(state != 0);
        g_screen_dark.store(state == 0 && was);
    }
    return 0;
}
void watch_screen_dark() {
    // GUID_SESSION_DISPLAY_STATUS, and what powrprof.h has (not linked: it is there on every Windows).
    static constexpr GUID kDisplay{0x2B84C20E, 0xAD23, 0x4DDF, {0x93, 0xDB, 0x05, 0xFF, 0xBD, 0x7E, 0xFC, 0xA5}};
    struct Subscribe {
        ULONG(CALLBACK* callback)(void*, ULONG, void*);
        void* context;
    };
    static Subscribe subscribe{on_power, nullptr};
    static bool asked = false;
    if (std::exchange(asked, true)) return;
    const HMODULE lib = LoadLibraryExA("powrprof.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!lib) return;
    using Register = DWORD(WINAPI*)(const GUID*, DWORD, HANDLE, void**);
    const auto ask = reinterpret_cast<Register>(reinterpret_cast<void*>(GetProcAddress(lib, "PowerSettingRegisterNotification")));
    void* registered = nullptr;  // (for as long as the program runs)
    constexpr DWORD kCallback = 2;  // DEVICE_NOTIFY_CALLBACK
    if (ask) (void)ask(&kDisplay, kCallback, &subscribe, &registered);
}
#endif
#if defined(__ANDROID__)
// Another app in front: SDL's event pump doesn't return until the game's is
// again (its sound devices paused meanwhile). Called from inside the pump.
bool SDLCALL on_android_app_event(void* user, SDL_Event* e) {
    if (e->type == SDL_EVENT_DID_ENTER_BACKGROUND) static_cast<Window*>(user)->held(true);
    // (GameActivity says so of every new surface; here as well, once more costs nothing.)
    if (e->type == SDL_EVENT_DID_ENTER_FOREGROUND) push_phone_event(PhoneEvent::Surface), static_cast<Window*>(user)->held(false);
    return true;
}
#endif

// SDL queues this one for nobody: only watchers are told, from any thread.
std::atomic<bool> g_low_memory{false};
bool SDLCALL on_low_memory(void*, SDL_Event* e) {
    if (e->type == SDL_EVENT_LOW_MEMORY) g_low_memory.store(true);
    return true;
}

constexpr uint64_t kPointerRestMs = 3000;  // keep_pointer

bool for_window(const SDL_Event& event, SDL_WindowID window) {
    if (event.type >= SDL_EVENT_WINDOW_FIRST && event.type <= SDL_EVENT_WINDOW_LAST) return event.window.windowID == window;
    switch (event.type) {
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP: return event.key.windowID == window;
    case SDL_EVENT_TEXT_INPUT: return event.text.windowID == window;
    case SDL_EVENT_TEXT_EDITING: return event.edit.windowID == window;
    case SDL_EVENT_MOUSE_MOTION: return event.motion.windowID == window;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP: return event.button.windowID == window;
    case SDL_EVENT_MOUSE_WHEEL: return event.wheel.windowID == window;
    default: return true;
    }
}

bool g_sdl_video = false;

// SDL keeps display modes and the like until SDL_Quit, so it runs at exit
// however the process ends (the runtime stops with std::exit).
bool start_video(std::string* error) {
    if (g_sdl_video) return true;
    SDL_SetMainReady();
    SDL_SetHint(SDL_HINT_APP_NAME, "Grabbed by the Ghoulies");
#if defined(__linux__) && !defined(__ANDROID__)
    // The launcher's menu entry (shortcut_posix.cpp), by its file's name: the
    // desktop finds the window's icon by it, and groups the two in its dock.
    SDL_SetAppMetadataProperty(SDL_PROP_APP_METADATA_IDENTIFIER_STRING, "qilinrecomp-ghoulies");
#endif
#if defined(__APPLE__) && !defined(QILIN_IOS)
    SDL_SetHint(SDL_HINT_QUIT_ON_LAST_WINDOW_CLOSE, "0");  // the close alone ends the game: pump() minds which it was
#endif
#if defined(__ANDROID__)
    SDL_SetHint(SDL_HINT_ANDROID_TRAP_BACK_BUTTON, "1");  // Back opens the settings menu (menu.cpp), never leaves the game
    // A television's remote control as a keyboard: its arrows and its middle
    // button (Enter) work the settings menu. As a controller, SDL's default,
    // it took port 1, and the player's own controller played as the second.
    SDL_SetHint(SDL_HINT_TV_REMOTE_AS_JOYSTICK, "0");
#endif
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) {
        if (error) *error = std::string("can't start SDL's video: ") + SDL_GetError();
        return false;
    }
    g_sdl_video = true;
    std::atexit([] { SDL_Quit(); });
    return true;
}

#if defined(QILIN_IOS)
std::atomic<bool> g_background{false}, g_parked{false};
std::atomic<void (*)()> g_park_pause{nullptr};

// Called by SDL as the system's callbacks arrive (on the main thread, from
// UIKit's app delegate), before the events are queued: the background is
// known at once, not at the game's next look at the queue.
bool SDLCALL on_app_event(void*, SDL_Event* e) {
    switch (e->type) {
    case SDL_EVENT_WILL_ENTER_BACKGROUND:
        if (!g_background.exchange(true)) {
            std::printf("qilin_run: the app went to the background: the game is paused\n");
            std::fflush(stdout);
        }
        break;
    case SDL_EVENT_DID_ENTER_BACKGROUND: {
        // The game parks (d3d.cpp); no GPU work after this returns. A
        // second at most: what can't park by then parks at its next look.
        g_background.store(true);
        void (*const pause)() = g_park_pause.load();
        if (!pause) break;  // nothing draws yet
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(1);
        while (!g_parked.load() && std::chrono::steady_clock::now() < until) pause();
        break;
    }
    case SDL_EVENT_DID_ENTER_FOREGROUND:
        if (g_background.exchange(false)) {
            std::printf("qilin_run: the app is in front again: the game goes on\n");
            std::fflush(stdout);
        }
        break;
    default: break;
    }
    return true;
}
#endif

}  // namespace

void Window::watch_low_memory(bool on) {
    SDL_RemoveEventWatch(on_low_memory, nullptr);
    if (on) SDL_AddEventWatch(on_low_memory, nullptr);
}
bool Window::take_low_memory() { return g_low_memory.exchange(false); }

std::unique_ptr<Window> Window::create(const std::string& title, uint32_t width, uint32_t height, bool fullscreen,
                                       std::string* error, bool hidden, const std::filesystem::path& place_file) {
#if !defined(QILIN_IOS)
    if (!valid_window_size(width, height)) {
        if (error) *error = "invalid window dimensions";
        return nullptr;
    }
#endif
    if (!start_video(error)) return nullptr;
    watch_low_memory(true);
#if defined(QILIN_IOS)
    // The whole screen, always: a Metal window, whose layer the Vulkan
    // surface is made from (ios.cpp), so SDL never looks for a Vulkan library.
    // The view is made here, on the main thread, as UIKit wants (the
    // renderer may make the surface on another).
    (void)width, (void)height, (void)fullscreen, (void)hidden, (void)place_file;
    SDL_Rect screen{0, 0, 1024, 768};
    SDL_GetDisplayBounds(SDL_GetPrimaryDisplay(), &screen);
    std::unique_ptr<Window> w(new Window);
    w->window_ = SDL_CreateWindow(title.c_str(), screen.w, screen.h, SDL_WINDOW_METAL | SDL_WINDOW_FULLSCREEN | SDL_WINDOW_BORDERLESS | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    if (!w->window_) {
        if (error) *error = std::string("can't open a window: ") + SDL_GetError();
        return nullptr;
    }
    w->metal_view_ = SDL_Metal_CreateView(w->window_);
    if (!w->metal_view_) {
        if (error) *error = std::string("can't make a Metal view for the window: ") + SDL_GetError();
        return nullptr;
    }
    SDL_AddEventWatch(on_app_event, nullptr);
    return w;
#else
    SDL_WindowFlags flags = SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
    if (fullscreen) flags |= SDL_WINDOW_FULLSCREEN;  // borderless, at the desktop's mode
    if (hidden) flags = (flags & ~SDL_WINDOW_FULLSCREEN) | SDL_WINDOW_HIDDEN;
    int w0 = int(width), h0 = int(height);
    SDL_Rect usable{};
    // A hidden one has the size asked for: the pictures of a check are of that size on every screen.
    if (!hidden && SDL_GetDisplayUsableBounds(SDL_GetPrimaryDisplay(), &usable)) fit_window_size(w0, h0, usable);
    std::unique_ptr<Window> w(new Window);
    // Where the player left it (window_place.hpp), as far as the screens
    // there are now allow; full screen on the screen it was on.
    int x0 = int(SDL_WINDOWPOS_UNDEFINED), y0 = x0;
#if defined(__ANDROID__)
    // The whole screen, always: without SDL's full screen Android's status and
    // navigation bars lay over the game.
    (void)place_file;
    if (!hidden) flags |= SDL_WINDOW_FULLSCREEN;
#else
    if (!hidden && !place_file.empty()) {
        w->place_file_ = place_file;
        std::string text;
        std::error_code ec;
        const auto areas = usable_areas();
        if (std::filesystem::exists(place_file, ec) && read_file(place_file, text))
            if (const auto saved = parse_place(text); saved && !areas.empty()) {
                const PlaceRect r = fit_place(saved->rect, areas);
                x0 = r.x, y0 = r.y, w0 = r.w, h0 = r.h;
                if (saved->maximized && !fullscreen) flags |= SDL_WINDOW_MAXIMIZED;
                w->place_ = {r, saved->maximized};
                w->place_kept_ = true;
            }
        if (!w->place_kept_ && !areas.empty()) w->place_.rect = centred({0, 0, w0, h0}, areas[0]);  // where it opens by itself, about
    }
#endif
    const SDL_PropertiesID props = SDL_CreateProperties();
    SDL_SetStringProperty(props, SDL_PROP_WINDOW_CREATE_TITLE_STRING, title.c_str());
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_X_NUMBER, x0);
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_Y_NUMBER, y0);
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_WIDTH_NUMBER, w0);
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_HEIGHT_NUMBER, h0);
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_FLAGS_NUMBER, Sint64(flags));
    w->window_ = SDL_CreateWindowWithProperties(props);
    SDL_DestroyProperties(props);
    if (!w->window_) {
        if (error) *error = std::string("can't open a window: ") + SDL_GetError();
        return nullptr;
    }
#if defined(__APPLE__) && !defined(QILIN_IOS)
    // The Metal view the pictures are shown in is made here, on the first
    // thread: AppKit takes a window's views from no other, and the renderer
    // is made on the game's. Made there (SDL_Vulkan_CreateSurface makes one
    // itself), it never reached the screen: the window stayed black. SDL lets
    // go of the Vulkan library as it makes the view, so it is held once more.
    if (SDL_Vulkan_LoadLibrary(nullptr)) {
        w->vulkan_held_ = true;
        w->metal_view_ = SDL_Metal_CreateView(w->window_);
    }
    if (!w->metal_view_) {
        if (error) *error = std::string("can't make a Metal view for the window: ") + SDL_GetError();
        return nullptr;
    }
#endif
    SDL_SetWindowMinimumSize(w->window_, 160, 120);
#if !defined(_WIN32) && !defined(__ANDROID__) && SDL_VERSION_ATLEAST(3, 4, 0)
    // The kit's icon (Windows: in the program): the launcher names it, else
    // it is beside the work folder the game was built in.
    if (!hidden) {
        const char* const named = SDL_getenv("QILIN_ICON");
        const char* const base = SDL_GetBasePath();
        const std::string file = named && *named ? std::string(named) : std::string(base ? base : "") + "../kit/icon.png";
        if (SDL_Surface* icon = SDL_LoadPNG(file.c_str())) {
            SDL_SetWindowIcon(w->window_, icon);
            SDL_DestroySurface(icon);
        }
    }
#endif
    w->pointer_until_ = SDL_GetTicks() + kPointerRestMs;
#if !defined(__ANDROID__)
    if (!hidden) {
        w->say_window();
        w->mind_at_ = SDL_GetTicks() + 1000;
        if (w->fullscreen()) w->sight_.start(SDL_GetTicks());
    }
#endif
#if defined(_WIN32)
    SDL_SetWindowsMessageHook(on_windows_message, w.get());
    if (!hidden) watch_screen_dark();
#elif defined(__ANDROID__)
    SDL_AddEventWatch(on_android_app_event, w.get());
#endif
    return w;
#endif
}

Window::~Window() {
    watch_low_memory(false);
    file_writes().wait(std::chrono::seconds(10));  // (its place, and the settings)
#if defined(QILIN_IOS)
    if (metal_view_) {
        SDL_RemoveEventWatch(on_app_event, nullptr);
        SDL_Metal_DestroyView(static_cast<SDL_MetalView>(metal_view_));
    }
    g_park_pause.store(nullptr);
    g_parked.store(false);
#elif defined(_WIN32)
    SDL_SetWindowsMessageHook(nullptr, nullptr);
#elif defined(__ANDROID__)
    SDL_RemoveEventWatch(on_android_app_event, this);
#endif
#if defined(__APPLE__) && !defined(QILIN_IOS)
    if (metal_view_) SDL_Metal_DestroyView(static_cast<SDL_MetalView>(metal_view_));
#endif
    if (window_) SDL_DestroyWindow(window_);
#if defined(__APPLE__) && !defined(QILIN_IOS)
    if (vulkan_held_) SDL_Vulkan_UnloadLibrary();
#endif
}

std::vector<const char*> Window::vulkan_instance_extensions() const {
#if defined(QILIN_IOS)
    return ios::vulkan_instance_extensions();
#else
    Uint32 n = 0;
    const char* const* names = SDL_Vulkan_GetInstanceExtensions(&n);
    return names ? std::vector<const char*>(names, names + n) : std::vector<const char*>{};
#endif
}

#if defined(QILIN_IOS)
void* Window::vulkan_loader() const { return ios::moltenvk_loader(); }  // linked in: SDL's Vulkan loading is never used
#else
void* Window::vulkan_loader() const { return reinterpret_cast<void*>(SDL_Vulkan_GetVkGetInstanceProcAddr()); }
#endif

uint64_t Window::create_surface(void* instance, std::string* error) const {
#if defined(QILIN_IOS)
    return ios::create_metal_surface(SDL_Metal_GetLayer(static_cast<SDL_MetalView>(metal_view_)), instance, error);
#else
#if defined(__APPLE__) && !defined(QILIN_IOS)
    // Any thread: the view is there already (create).
    const auto find = reinterpret_cast<PFN_vkGetInstanceProcAddr>(SDL_Vulkan_GetVkGetInstanceProcAddr());
    const auto make = find ? reinterpret_cast<PFN_vkCreateMetalSurfaceEXT>(find(static_cast<VkInstance>(instance), "vkCreateMetalSurfaceEXT")) : nullptr;
    VkMetalSurfaceCreateInfoEXT ci{};
    ci.sType = VK_STRUCTURE_TYPE_METAL_SURFACE_CREATE_INFO_EXT;
    ci.pLayer = static_cast<const CAMetalLayer*>(SDL_Metal_GetLayer(static_cast<SDL_MetalView>(metal_view_)));
    VkSurfaceKHR surface{};
    const VkResult made = make && ci.pLayer ? make(static_cast<VkInstance>(instance), &ci, nullptr, &surface) : VK_ERROR_EXTENSION_NOT_PRESENT;
    if (made != VK_SUCCESS) {
        if (error) *error = "can't make a Vulkan surface for the window (vkCreateMetalSurfaceEXT: VkResult " + std::to_string(int(made)) + ")";
        return 0;
    }
    return uint64_t(surface);
#else
    VkSurfaceKHR surface{};
    if (!SDL_Vulkan_CreateSurface(window_, static_cast<VkInstance>(instance), nullptr, &surface)) {
        if (error) *error = std::string("can't make a Vulkan surface for the window: ") + SDL_GetError();
        return 0;
    }
    return uint64_t(surface);
#endif
#endif
}

namespace {
float desktop_aspect(SDL_DisplayID display) {
    const SDL_DisplayMode* mode = display ? SDL_GetDesktopDisplayMode(display) : nullptr;
    return mode && mode->w > 0 && mode->h > 0 ? float(mode->w) / float(mode->h) : 0.0f;
}
}  // namespace

float Window::screen_aspect() const { return desktop_aspect(SDL_GetDisplayForWindow(window_)); }

float Window::refresh_rate() const {
    const SDL_DisplayMode* mode = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(window_));
    return mode && mode->refresh_rate > 0 ? mode->refresh_rate : 0.0f;
}

float Window::main_screen_aspect() {
    std::string error;
    return start_video(&error) ? desktop_aspect(SDL_GetPrimaryDisplay()) : 0.0f;
}

void Window::pixel_size(uint32_t* width, uint32_t* height) const {
    int w = 0, h = 0;
    if (!SDL_GetWindowSizeInPixels(window_, &w, &h)) w = h = 0;
    if (width) *width = uint32_t(std::max(w, 0));
    if (height) *height = uint32_t(std::max(h, 0));
}

#if defined(QILIN_IOS)
// In the background the window shows nothing: the renderer presents nothing.
bool Window::minimized() const { return g_background.load(); }
bool Window::background() const { return g_background.load(); }
void Window::set_parked(bool parked) { g_parked.store(parked); }
void Window::set_park_pause(void (*pause)()) { g_park_pause.store(pause); }
bool Window::fullscreen() const { return true; }  // always, on iPadOS
bool Window::set_fullscreen(bool) { return true; }
void Window::set_even_refresh(bool) {}
#else
bool Window::minimized() const {
#if defined(__ANDROID__)
    // Android takes the window's surface away on a thread of its own, before the flag says so (at the next pump). A frame
    // shown in between found the surface lost and none to make it from, which stopped the game.
    if (!SDL_GetPointerProperty(SDL_GetWindowProperties(window_), SDL_PROP_WINDOW_ANDROID_WINDOW_POINTER, nullptr)) return true;
#endif
    return (SDL_GetWindowFlags(window_) & SDL_WINDOW_MINIMIZED) != 0;
}
bool Window::fullscreen() const { return (SDL_GetWindowFlags(window_) & SDL_WINDOW_FULLSCREEN) != 0; }
// The mode full screen has: null, the desktop's own (borderless), but where
// that was asked for and the desktop's refresh isn't even for 60 frames a
// second, the fastest at the same size that is. (144 Hz shows them for two
// and three refreshes by turns, 120 Hz each for two.)
static const SDL_DisplayMode* full_mode(SDL_Window* window, bool even) {
    const SDL_DisplayID on = SDL_GetDisplayForWindow(window);
    const SDL_DisplayMode* const desktop = even ? SDL_GetDesktopDisplayMode(on) : nullptr;
    // (A refresh the system doesn't say isn't known to be uneven.)
    if (!desktop || !(desktop->refresh_rate > 0) || even_refresh(double(desktop->refresh_rate))) return nullptr;
    int n = 0;
    SDL_DisplayMode** const modes = SDL_GetFullscreenDisplayModes(on, &n);
    static SDL_DisplayMode chosen;
    bool found = false;
    for (int i = 0; modes && i < n; ++i)
        if (const SDL_DisplayMode& m = *modes[i]; m.w == desktop->w && m.h == desktop->h && m.pixel_density == desktop->pixel_density &&
                                                  even_refresh(double(m.refresh_rate)) && (!found || m.refresh_rate > chosen.refresh_rate))
            chosen = m, found = true;
    SDL_free(modes);
    if (found) std::printf("qilin_run: full screen at %.2f Hz: the desktop's %.2f Hz isn't a multiple of 60\n", double(chosen.refresh_rate), double(desktop->refresh_rate));
    else std::printf("qilin_run: the screen has no refresh rate at its size that is a multiple of 60 Hz: full screen stays at %.2f Hz\n", double(desktop->refresh_rate));
    return found ? &chosen : nullptr;
}
// Whether the system took it.
bool Window::take_full_mode() {
    mode_screen_ = SDL_GetDisplayForWindow(window_);
    return SDL_SetWindowFullscreenMode(window_, full_mode(window_, even_refresh_ && !in_game_mode()));
}
void Window::set_even_refresh(bool on) {
    if (std::exchange(even_refresh_, on) == on || !fullscreen()) return;
    if (!take_full_mode()) std::printf("qilin_run: can't change the screen's refresh rate (SDL: %s)\n", SDL_GetError());
}
bool Window::set_fullscreen(bool on) {
    on = on || in_game_mode();
    if (on == fullscreen()) return true;
    if (on) take_full_mode();  // (refused: borderless, as without)
    if (SDL_SetWindowFullscreen(window_, on)) return true;
    std::printf("qilin_run: can't switch full screen %s (SDL: %s)\n", on ? "on" : "off", SDL_GetError());
    std::fflush(stdout);
    return false;
}
#endif

void Window::wait_events(uint32_t ms) const {
#if defined(QILIN_IOS)
    SDL_Delay(std::min(ms, 1000u));  // (the app's callbacks belong inside pump: d3d.cpp's park_from_pump)
#else
    SDL_WaitEventTimeout(nullptr, int(std::min(ms, 1000u)));
#endif
}

void Window::hold_mouse(bool on) {
    if (SDL_GetWindowRelativeMouseMode(window_) != on) SDL_SetWindowRelativeMouseMode(window_, on);
}

#if defined(QILIN_IOS) || defined(__ANDROID__)
std::vector<std::string> Window::screens(int* current) const { return *current = -1, std::vector<std::string>{}; }
bool Window::move_to_screen(int) { return false; }
uint32_t Window::most_multiples(float) const { return 0; }
bool Window::size_to_picture(uint32_t, float) { return false; }
#else
std::vector<std::string> Window::screens(int* current) const {
    std::vector<std::string> names;
    std::vector<SDL_DisplayID> ids;
    (void)usable_areas(&ids);
    *current = -1;
    const SDL_DisplayID on = SDL_GetDisplayForWindow(window_);
    for (size_t i = 0; i < ids.size(); ++i) {
        if (ids[i] == on) *current = int(i);
        const char* name = SDL_GetDisplayName(ids[i]);
        // (Numbered: two of the same model have the same name.)
        names.push_back(std::to_string(i + 1) + ": " + (name && *name ? name : "?"));
    }
    return names;
}

bool Window::move_to_screen(int index) {
    std::vector<SDL_DisplayID> ids;
    const auto areas = usable_areas(&ids);
    if (index < 0 || size_t(index) >= areas.size()) return false;
    if (ids[size_t(index)] == SDL_GetDisplayForWindow(window_)) return true;
    // Out of full screen (or maximised), over to the other screen, and back
    // into it there: each step is asked of the system, so waited for.
    const bool full = fullscreen();
    if (full) {
        if (!set_fullscreen(false)) return false;
        SDL_SyncWindow(window_);
    }
    // (Asked only now: on Windows SDL says nothing of it in full screen, maximises
    // the window again as that ends, and then doesn't move it: full screen went
    // to the other screen, but the window back to the first as that ended.)
    const bool maximized = (SDL_GetWindowFlags(window_) & SDL_WINDOW_MAXIMIZED) != 0;
    if (maximized) SDL_RestoreWindow(window_), SDL_SyncWindow(window_);
    PlaceRect r;
    SDL_GetWindowSize(window_, &r.w, &r.h);
    // (Its title bar on the screen: one as high as the screen had it above, out of reach.)
    int title = 0;
    if (!SDL_GetWindowBordersSize(window_, &title, nullptr, nullptr, nullptr)) title = 0;
    r = centred_below({0, 0, std::max(r.w, 1), std::max(r.h, 1)}, areas[size_t(index)], title);
    bool ok = SDL_SetWindowSize(window_, r.w, r.h);
    ok = SDL_SetWindowPosition(window_, r.x, r.y) && ok;
    SDL_SyncWindow(window_);
    if (maximized) SDL_MaximizeWindow(window_);
    if (full) ok = set_fullscreen(true) && ok;
    return ok;  // (Wayland places windows itself: refused there)
}

uint32_t Window::most_multiples(float aspect) const {
    SDL_Rect usable{};
    const float density = SDL_GetWindowPixelDensity(window_);
    if (aspect <= 0 || density <= 0 || !SDL_GetDisplayUsableBounds(SDL_GetDisplayForWindow(window_), &usable)) return 0;
    int top = 0, left = 0, bottom = 0, right = 0;  // the frame round it, where the system says
    if (!fullscreen()) SDL_GetWindowBordersSize(window_, &top, &left, &bottom, &right);
    const float lines = std::min(float(usable.h - top - bottom), float(usable.w - left - right) / aspect) * density;
    return lines >= 480 ? uint32_t(lines / 480) : 0;
}

bool Window::size_to_picture(uint32_t multiples, float aspect) {
    const float density = SDL_GetWindowPixelDensity(window_);
    if (!multiples || aspect <= 0 || density <= 0 || in_game_mode() || !set_fullscreen(false)) return false;
    if (SDL_GetWindowFlags(window_) & SDL_WINDOW_MAXIMIZED) SDL_RestoreWindow(window_);
    SDL_SyncWindow(window_);
    PlaceRect r;
    const float lines = 480.0f * float(multiples);
    // (Rounded up: a pixel short, the whole multiple no longer fits.)
    r.w = int(std::ceil(lines * aspect / density)), r.h = int(std::ceil(lines / density));
    if (!SDL_SetWindowSize(window_, r.w, r.h)) return false;
    SDL_Rect usable{};
    if (SDL_GetDisplayUsableBounds(SDL_GetDisplayForWindow(window_), &usable)) {
        int title = 0;
        if (!SDL_GetWindowBordersSize(window_, &title, nullptr, nullptr, nullptr)) title = 0;
        r = centred_below(r, {usable.x, usable.y, usable.w, usable.h}, title);
        SDL_SetWindowPosition(window_, r.x, r.y);
    }
    return true;
}
#endif

bool Window::take_fullscreen_switch(bool* on) {
    if (!fullscreen_switched_) return false;
    fullscreen_switched_ = false;
    *on = fullscreen_asked_;
    return true;
}

bool Window::take_screen_dark() {
#if defined(_WIN32)
    return g_screen_dark.exchange(false);
#else
    return false;
#endif
}

void Window::held(bool on) {
    if (on == held_) return;
    held_ = on;
    if (on_held_) on_held_(on);
}

#if !defined(QILIN_IOS) && !defined(__ANDROID__)
// The window's place, written half a second after the player has last moved it
// (so a run that ends in any way has kept it), and only when it changed: a
// window left where it opened writes nothing. Maximised or full screen, the
// place it goes back to is kept, brought over to the screen it is on now.
void Window::note_place() {
    if (place_file_.empty()) return;
    const SDL_WindowFlags flags = SDL_GetWindowFlags(window_);
    if (flags & SDL_WINDOW_MINIMIZED) return;
    if (mind_at_ || home_.away()) return;  // (moved by the system as its screen went: not the player's place)
    WindowPlace now = place_;
    if (flags & (SDL_WINDOW_FULLSCREEN | SDL_WINDOW_MAXIMIZED)) {
        // (Full screen keeps what it was before: a window maximised then, or not.)
        if (!(flags & SDL_WINDOW_FULLSCREEN)) now.maximized = true;
        const SDL_DisplayID on = SDL_GetDisplayForWindow(window_);
        if (on != place_display_) {
            place_display_ = on;
            std::vector<SDL_DisplayID> ids;
            const auto areas = usable_areas(&ids);
            const int kept = screen_of(now.rect, areas);
            for (size_t i = 0; i < ids.size(); ++i)
                if (ids[i] == on && int(i) != kept && now.rect.w > 0 && now.rect.h > 0) now.rect = centred(now.rect, areas[i]);
        }
    } else {
        now.maximized = false;
        if (!SDL_GetWindowPosition(window_, &now.rect.x, &now.rect.y) || !SDL_GetWindowSize(window_, &now.rect.w, &now.rect.h)) return;
        place_display_ = 0;
    }
    const uint64_t t = SDL_GetTicks();
    if (seen_ != now) seen_ = now, seen_at_ = t;
    if (t - seen_at_ < 500 || place_ == now) return;
    place_ = now;
    // The first look with nothing kept is where the window opened by itself.
    const bool opened = !std::exchange(place_kept_, true) && !(flags & (SDL_WINDOW_FULLSCREEN | SDL_WINDOW_MAXIMIZED));
    if (opened) return;
    file_writes().post([file = place_file_, text = place_text(now)]() -> std::string {  // (on the file thread: a disk's sync stopped the picture)
        static bool said = false;
        if (atomic_write(file, text) || std::exchange(said, true)) return {};
        std::printf("qilin_run: the window's place can't be kept in the data folder: the next start opens it as before\n");
        std::fflush(stdout);
        return {};
    }, kWindowPlaceSlot);
}
#endif

#if !defined(QILIN_IOS) && !defined(__ANDROID__)
void Window::say_window() {
    const SDL_WindowFlags flags = SDL_GetWindowFlags(window_);
    const SDL_DisplayID on = SDL_GetDisplayForWindow(window_);
    int count = 0, x = 0, y = 0, w = 0, h = 0, pw = 0, ph = 0;
    SDL_free(SDL_GetDisplays(&count));
    SDL_GetWindowPosition(window_, &x, &y);
    SDL_GetWindowSize(window_, &w, &h);
    SDL_GetWindowSizeInPixels(window_, &pw, &ph);
    SDL_Rect r{};
    SDL_GetDisplayBounds(on, &r);
    const char* const name = SDL_GetDisplayName(on);
    const char* const driver = SDL_GetCurrentVideoDriver();
    std::string said = flags & SDL_WINDOW_FULLSCREEN ? "full screen" : flags & SDL_WINDOW_MAXIMIZED ? "maximised" : "in a window";
    for (const auto& [flag, word] : {std::pair{SDL_WINDOW_MINIMIZED, ", minimised"}, {SDL_WINDOW_HIDDEN, ", hidden"},
                                     {SDL_WINDOW_OCCLUDED, ", covered"}, {SDL_WINDOW_TRANSPARENT, ", see-through"}})
        if (flags & flag) said += word;
    char line[320];
    std::snprintf(line, sizeof line, ", %d,%d %dx%d (%dx%d pixels); screen \"%s\" (%s%d in all), %d,%d %dx%d, scale %.0f%%, %.0f Hz%s; %s", x, y, w, h, pw,
                  ph, name ? name : "?", on == SDL_GetPrimaryDisplay() ? "the main one, " : "not the main one, ", count, r.x, r.y, r.w, r.h,
                  double(SDL_GetDisplayContentScale(on)) * 100, double(refresh_rate()),
                  SDL_GetBooleanProperty(SDL_GetDisplayProperties(on), SDL_PROP_DISPLAY_HDR_ENABLED_BOOLEAN, false) ? ", HDR" : "", driver ? driver : "?");
    said += line;
    if (const std::string facts = system_facts(window_); !facts.empty()) said += ", " + facts;
    if (said == window_said_ || ++window_lines_ > 60) return;
    window_said_ = said;
    std::printf("qilin_run: window: %s\n", said.c_str());
    std::fflush(stdout);
}

void Window::mind_screen() {
    if (!mind_at_ || SDL_GetTicks() < mind_at_) return;
    const SDL_WindowFlags flags = SDL_GetWindowFlags(window_);
    if (flags & (SDL_WINDOW_MINIMIZED | SDL_WINDOW_HIDDEN)) return;  // (looked at when it's back)
    mind_at_ = 0;
    std::vector<HomeScreen::Screen> all;
    int n = 0;
    if (SDL_DisplayID* ids = SDL_GetDisplays(&n)) {
        for (int i = 0; i < n; ++i) {
            const char* const name = SDL_GetDisplayName(ids[i]);
            all.push_back({ids[i], name ? name : ""});
        }
        SDL_free(ids);
    }
    const bool full = (flags & SDL_WINDOW_FULLSCREEN) != 0, was_away = home_.away();
    const int back = home_.look(all, SDL_GetDisplayForWindow(window_), full);
    if (home_.away() && !was_away) std::printf("qilin_run: the window's screen \"%s\" is gone: it goes back there when the screen does\n", home_.name().c_str());
    if (back >= 0) {
        std::vector<SDL_DisplayID> ids;
        (void)usable_areas(&ids);
        const auto at = std::ranges::find(ids, SDL_DisplayID(all[size_t(back)].id));
        const bool moved = at != ids.end() && move_to_screen(int(at - ids.begin()));
        std::printf("qilin_run: the screen \"%s\" is back: the window %s\n", all[size_t(back)].name.c_str(), moved ? "goes back to it" : "couldn't be moved to it");
        (void)home_.look(all, SDL_GetDisplayForWindow(window_), true);
    }
    // Full screen taken to another screen (the system's own keys do that): the
    // mode chosen was the first one's, and its refresh rate went along.
    if (even_refresh_ && fullscreen() && SDL_GetDisplayForWindow(window_) != mode_screen_ && !take_full_mode())
        std::printf("qilin_run: can't change the screen's refresh rate (SDL: %s)\n", SDL_GetError());
#if defined(_WIN32)
    // Full screen, but not the size of its screen (another resolution or
    // scaling since): made to cover it again. (SDL does so only as the window
    // changes screens; elsewhere the system sees to it.)
    if (SDL_Rect r{}; full && SDL_GetDisplayBounds(SDL_GetDisplayForWindow(window_), &r)) {
        int w = 0, h = 0;
        SDL_GetWindowSize(window_, &w, &h);
        if (w == r.w && h == r.h) {
            cover_tries_ = 0;
        } else if (++cover_tries_ <= 3) {
            std::printf("qilin_run: full screen, but the window is %dx%d on a screen of %dx%d: made to cover it again\n", w, h, r.w, r.h);
            SDL_SetWindowFullscreenMode(window_, full_mode(window_, even_refresh_ && !in_game_mode()));  // (as before: only applied anew)
            mind_at_ = SDL_GetTicks() + 1000;
        }
    }
#endif
    say_window();
    std::fflush(stdout);
}

void Window::watch_sight() {
    if (!sight_.due(SDL_GetTicks())) return;
    const SDL_WindowFlags flags = SDL_GetWindowFlags(window_);
    if (!(flags & SDL_WINDOW_FULLSCREEN)) return sight_.stop();
    // (Behind another window it is looked at once it's in front again.)
    if ((flags & SDL_WINDOW_MINIMIZED) || !(flags & SDL_WINDOW_INPUT_FOCUS)) return;
    static const bool off = [] {
        const char* const v = SDL_getenv("QILIN_NO_LOOK");
        return v && *v == '1';
    }();
    if (off) return sight_.stop();
    std::string figures;
    const Sight seen = look_at(window_, &figures);
#if defined(_WIN32)
    if (sight_.saw(seen, SDL_GetTicks())) {
        std::printf("qilin_run: full screen: %s%s%s%s\n", sight_text(seen), figures.empty() ? "" : " (", figures.c_str(), figures.empty() ? "" : ")");
        if (seen != Sight::Seen) say_window();
        std::fflush(stdout);
    }
#else
    (void)sight_.saw(seen, SDL_GetTicks());  // (nothing is looked at there)
#endif
}
#endif

bool Window::on_battery() {
    static bool battery = false;
    static uint64_t next = 0;
    if (const uint64_t now = SDL_GetTicks(); now >= next) {
        next = now + 10000;
        battery = SDL_GetPowerInfo(nullptr, nullptr) == SDL_POWERSTATE_ON_BATTERY;
    }
    return battery;
}

void Window::hide() {
#if !defined(__ANDROID__) && !defined(QILIN_IOS)
    SDL_HideWindow(window_);
#endif
}

void Window::pump(Input* input, const std::function<bool(const SDL_Event&)>& hook) {
    const SDL_WindowID window_id = SDL_GetWindowID(window_);
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
        if (!for_window(e, window_id)) continue;
        if (input) input->on_event(e);  // controller changes and our window's focus
        // (A move of nothing comes with the window's own changes, not the mouse's.)
        if ((e.type == SDL_EVENT_MOUSE_MOTION && (e.motion.xrel != 0 || e.motion.yrel != 0)) || e.type == SDL_EVENT_MOUSE_BUTTON_DOWN ||
            e.type == SDL_EVENT_MOUSE_WHEEL)
            pointer_until_ = SDL_GetTicks() + kPointerRestMs;
        if ((e.type >= SDL_EVENT_DISPLAY_FIRST && e.type <= SDL_EVENT_DISPLAY_LAST) || e.type == SDL_EVENT_WINDOW_DISPLAY_CHANGED) ++screens_changed_;
#if !defined(QILIN_IOS) && !defined(__ANDROID__)
        // What moves the window or changes its screen: looked at once it has settled.
        if ((e.type >= SDL_EVENT_DISPLAY_FIRST && e.type <= SDL_EVENT_DISPLAY_LAST) || e.type == SDL_EVENT_WINDOW_DISPLAY_CHANGED ||
            e.type == SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED || e.type == SDL_EVENT_WINDOW_ENTER_FULLSCREEN || e.type == SDL_EVENT_WINDOW_LEAVE_FULLSCREEN ||
            e.type == SDL_EVENT_WINDOW_RESTORED)
            mind_at_ = SDL_GetTicks() + 1000, cover_tries_ = 0;
        if ((e.type == SDL_EVENT_WINDOW_ENTER_FULLSCREEN || e.type == SDL_EVENT_WINDOW_DISPLAY_CHANGED) && fullscreen()) sight_.start(SDL_GetTicks());
#endif
        const bool handled = hook && hook(e);
#if defined(__APPLE__) && !defined(QILIN_IOS)
        // Command+W closes the window, on a Mac: W is a walk key, and Command
        // is beside Space. The window's button and Command+Q still end the game.
        if (e.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED && (SDL_GetModState() & SDL_KMOD_GUI)) continue;
#endif
        if (e.type == SDL_EVENT_QUIT || e.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) {
            quit_ = true;
            continue;
        }
        if (handled) continue;
        switch (e.type) {
        // Sound devices coming and going, for the log (a stop in the sound
        // with one of these near it is the device's doing).
        case SDL_EVENT_AUDIO_DEVICE_ADDED:
        case SDL_EVENT_AUDIO_DEVICE_REMOVED:
        case SDL_EVENT_AUDIO_DEVICE_FORMAT_CHANGED:
            if (!e.adevice.recording) {
                const char* name = SDL_GetAudioDeviceName(e.adevice.which);
                std::printf("qilin_run: sound device %s: %s\n",
                            e.type == SDL_EVENT_AUDIO_DEVICE_ADDED     ? "added"
                            : e.type == SDL_EVENT_AUDIO_DEVICE_REMOVED ? "removed"
                                                                       : "format changed",
                            name ? name : "(unnamed)");
                std::fflush(stdout);
            }
            break;
#if !defined(QILIN_IOS) && !defined(__ANDROID__)  // (there: always the whole screen; iPadOS's background is on_app_event's)
        case SDL_EVENT_KEY_DOWN:
            if (!e.key.repeat && (e.key.key == SDLK_F11 || ((e.key.key == SDLK_RETURN || e.key.key == SDLK_KP_ENTER) && (e.key.mod & SDL_KMOD_ALT)))) {
                const bool requested = !fullscreen();
                if (!in_game_mode() && set_fullscreen(requested)) {  // (refused: said in the log)
                    fullscreen_asked_ = requested;
                    fullscreen_switched_ = true;
                }
            }
            break;
#endif
        default: break;
        }
    }
    // (Minimised, the game went on keeping the screen lit and the computer
    // awake, for a picture nobody saw.)
    if (const bool sleep = sleep_allowed_ || minimized(); sleep != SDL_ScreenSaverEnabled()) sleep ? SDL_EnableScreenSaver() : SDL_DisableScreenSaver();
    const bool pointer = keep_pointer_ || SDL_GetTicks() < pointer_until_ || !(SDL_GetWindowFlags(window_) & SDL_WINDOW_INPUT_FOCUS);
    if (pointer != SDL_CursorVisible()) {
        pointer ? SDL_ShowCursor() : SDL_HideCursor();
#if defined(QILIN_IOS)
        ios::pointer_changed(window_);  // (a trackpad's lay over the game for good)
#endif
    }
#if defined(_WIN32)
    held(false);  // (a drag is over once the pump returns)
#endif
#if !defined(QILIN_IOS) && !defined(__ANDROID__)
    mind_screen();
    watch_sight();
    note_place();
    // A window opened behind another (Windows refuses the focus to a program
    // started while the player types elsewhere) gets no event saying so, and
    // a controller played it all the same. Only where the system always
    // says who has the focus; it comes with an event like any other.
    if (input && !std::exchange(focus_checked_, true)) {
        const char* driver = SDL_GetCurrentVideoDriver();
        const bool tells = driver && (!std::strcmp(driver, "windows") || !std::strcmp(driver, "cocoa"));
        if (tells && !(SDL_GetWindowFlags(window_) & (SDL_WINDOW_INPUT_FOCUS | SDL_WINDOW_HIDDEN))) {
            SDL_Event lost{};
            lost.type = SDL_EVENT_WINDOW_FOCUS_LOST;
            lost.window.windowID = window_id;
            input->on_event(lost);
        }
    }
#endif
}

}  // namespace qilin::platform
