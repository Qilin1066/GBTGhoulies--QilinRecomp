#include "window.hpp"

#include "file_store.hpp"
#include "input.hpp"

#include <algorithm>
#include <cstring>
#include <limits>
#include <utility>
#include <SDL3/SDL.h>

#include <cstdio>
#define SDL_MAIN_HANDLED  // the runtime's own main() starts everything; SDL is told it's ready
#include <SDL3/SDL_main.h>
#include <SDL3/SDL_vulkan.h>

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
#endif
#if defined(__ANDROID__)
// Another app in front: SDL's event pump doesn't return until the game's is
// again (its sound devices paused meanwhile). Called from inside the pump.
bool SDLCALL on_android_app_event(void* user, SDL_Event* e) {
    if (e->type == SDL_EVENT_DID_ENTER_BACKGROUND) static_cast<Window*>(user)->held(true);
    if (e->type == SDL_EVENT_DID_ENTER_FOREGROUND) static_cast<Window*>(user)->held(false);
    return true;
}
#endif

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
#if defined(__ANDROID__)
    SDL_SetHint(SDL_HINT_ANDROID_TRAP_BACK_BUTTON, "1");  // Back opens the settings menu (menu.cpp), never leaves the game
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

std::unique_ptr<Window> Window::create(const std::string& title, uint32_t width, uint32_t height, bool fullscreen,
                                       std::string* error, bool hidden, const std::filesystem::path& place_file) {
#if !defined(QILIN_IOS)
    if (!valid_window_size(width, height)) {
        if (error) *error = "invalid window dimensions";
        return nullptr;
    }
#endif
    if (!start_video(error)) return nullptr;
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
    if (SDL_GetDisplayUsableBounds(SDL_GetPrimaryDisplay(), &usable)) fit_window_size(w0, h0, usable);
    std::unique_ptr<Window> w(new Window);
    // Where the player left it (window_place.hpp), as far as the screens
    // there are now allow; full screen on the screen it was on.
    int x0 = int(SDL_WINDOWPOS_UNDEFINED), y0 = x0;
#if defined(__ANDROID__)
    (void)place_file;  // (the whole screen, always)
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
    SDL_SetWindowMinimumSize(w->window_, 160, 120);
    w->pointer_until_ = SDL_GetTicks() + kPointerRestMs;
#if defined(_WIN32)
    SDL_SetWindowsMessageHook(on_windows_message, w.get());
#elif defined(__ANDROID__)
    SDL_AddEventWatch(on_android_app_event, w.get());
#endif
    return w;
#endif
}

Window::~Window() {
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
    if (window_) SDL_DestroyWindow(window_);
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
    VkSurfaceKHR surface{};
    if (!SDL_Vulkan_CreateSurface(window_, static_cast<VkInstance>(instance), nullptr, &surface)) {
        if (error) *error = std::string("can't make a Vulkan surface for the window: ") + SDL_GetError();
        return 0;
    }
    return uint64_t(surface);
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
#else
bool Window::minimized() const { return (SDL_GetWindowFlags(window_) & SDL_WINDOW_MINIMIZED) != 0; }
bool Window::fullscreen() const { return (SDL_GetWindowFlags(window_) & SDL_WINDOW_FULLSCREEN) != 0; }
bool Window::set_fullscreen(bool on) {
    if (on == fullscreen()) return true;
    if (SDL_SetWindowFullscreen(window_, on)) return true;
    std::printf("qilin_run: can't switch full screen %s (SDL: %s)\n", on ? "on" : "off", SDL_GetError());
    std::fflush(stdout);
    return false;
}
#endif
bool Window::take_fullscreen_switch(bool* on) {
    if (!fullscreen_switched_) return false;
    fullscreen_switched_ = false;
    *on = fullscreen_asked_;
    return true;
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
    if (!opened && !atomic_write(place_file_, place_text(now)) && !place_failed_) {
        place_failed_ = true;
        std::printf("qilin_run: the window's place can't be kept in the data folder: the next start opens it as before\n");
        std::fflush(stdout);
    }
}
#endif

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
        const bool handled = hook && hook(e);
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
#if !defined(QILIN_IOS)  // (iPadOS: always the whole screen; the background is on_app_event's)
        case SDL_EVENT_KEY_DOWN:
            if (!e.key.repeat && (e.key.key == SDLK_F11 || (e.key.key == SDLK_RETURN && (e.key.mod & SDL_KMOD_ALT)))) {
                const bool requested = !fullscreen();
                if (set_fullscreen(requested)) {  // (refused: said in the log)
                    fullscreen_asked_ = requested;
                    fullscreen_switched_ = true;
                }
            }
            break;
#endif
        default: break;
        }
    }
#if !defined(QILIN_IOS)
    const bool pointer = keep_pointer_ || SDL_GetTicks() < pointer_until_ || !(SDL_GetWindowFlags(window_) & SDL_WINDOW_INPUT_FOCUS);
    if (pointer != SDL_CursorVisible()) pointer ? SDL_ShowCursor() : SDL_HideCursor();
#endif
#if defined(_WIN32)
    held(false);  // (a drag is over once the pump returns)
#endif
#if !defined(QILIN_IOS) && !defined(__ANDROID__)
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
