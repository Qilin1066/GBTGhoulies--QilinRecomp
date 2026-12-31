// The game's window, through SDL3. It holds no Vulkan state: the renderer
// asks it for the instance extensions a surface needs, Vulkan's loader entry
// point (so the renderer and SDL load the same library) and the surface.
//
// SDL's events are pumped from the thread that created the window, which is
// the game's main thread: macOS takes events only on the process's first
// thread, and the runtime runs the game there.
#pragma once

#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "window_place.hpp"
#include "window_sight.hpp"

struct SDL_Window;
union SDL_Event;

namespace qilin::platform {

class Input;

class Window {
public:
    // A window for a picture of the given dimensions, scaled to fit the
    // main display, ready for a Vulkan surface. Returns null on failure.
    // `hidden`: never shown (nor focused), for checks run without a person:
    // it is drawn and presented to all the same.
    // `place_file`: where the window's place and size are kept between runs
    // (window_place.hpp); empty: it opens in the middle of the main display.
    static std::unique_ptr<Window> create(const std::string& title, uint32_t width, uint32_t height, bool fullscreen,
                                          std::string* error, bool hidden = false, const std::filesystem::path& place_file = {});
    ~Window();
    Window(const Window&) = delete;
    Window& operator=(const Window&) = delete;

    std::vector<const char*> vulkan_instance_extensions() const;  // what a surface needs, valid while the window lives
    void* vulkan_loader() const;                                   // PFN_vkGetInstanceProcAddr, as SDL loaded it
    uint64_t create_surface(void* instance, std::string* error) const;  // a VkSurfaceKHR, 0 on failure

    // The drawable area in pixels. Either output may be null.
    void pixel_size(uint32_t* width, uint32_t* height) const;
    bool minimized() const;
    // Whether the screen may go dark or the computer to sleep by itself:
    // `on` while the game stands still under its menu, and always while the
    // window is minimised; else the game keeps the screen on, as a game
    // played with a controller must.
    void let_sleep(bool on) { sleep_allowed_ = on; }
    // Waits until something happens in the window (the next pump has it) or `ms` have gone by.
    void wait_events(uint32_t ms) const;
    // Goes up by one as screens come, go or change, or the window moves to another.
    uint32_t screens_changed() const { return screens_changed_; }
    // The shape (width / height) of the desktop on the display the window is
    // on, or of the main display before there's a window; 0 if unknown.
    float screen_aspect() const;
    // The refresh rate of the screen the window is on, in Hz (0: not known).
    float refresh_rate() const;
    static float main_screen_aspect();

    // The computer runs on its battery (asked of the system at most every ten
    // seconds: it can take a while; on the events' thread only).
    static bool on_battery();

    // Dispatches this window's events and process-wide events to input
    // and then the hook. The hook can consume keys and buttons. Closing
    // this window or quitting the process always requests runtime shutdown.
    // On desktop, F11 and Alt+Enter toggle fullscreen.
    void hide();  // the end: gone from the screen at once, while saving goes on. The window's thread.
    void pump(Input* input = nullptr, const std::function<bool(const SDL_Event&)>& hook = {});
    // The mouse pointer is hidden over the window once the mouse has rested
    // a few seconds (it lay over the picture for the whole game, in full
    // screen too), and is back as it moves. `on`: kept, for the settings menu.
    void keep_pointer(bool on) { keep_pointer_ = on; }
    // The mouse held in the window and unseen, its movement alone reported
    // (the settings' mouse_stick, while the game plays and has the focus).
    void hold_mouse(bool on);
    // The screens by name, the one the window is on in *current (-1: not
    // known), for the settings menu; none where there's no choice (phones).
    std::vector<std::string> screens(int* current) const;
    bool move_to_screen(int index);  // by screens' order; full screen stays full screen there
    // The window made to hold a picture `aspect` wide in whole multiples of
    // the game's 480 lines, without bars round it. most_multiples: how many
    // fit on its screen beside the taskbar (0: not one).
    uint32_t most_multiples(float aspect) const;
    bool size_to_picture(uint32_t multiples, float aspect);
    // Steam's game mode (gamescope) shows every window over the whole screen, a smaller one enlarged and blurred, and only
    // pretends to change the screen's mode: there the settings' full screen is the desktop's alone, and left as it is.
    static bool in_game_mode() {
#if defined(__linux__) && !defined(__ANDROID__)
        const char* const desktop = std::getenv("XDG_CURRENT_DESKTOP");
        const char* const gamescope = std::getenv("GAMESCOPE_WAYLAND_DISPLAY");
        return (desktop && std::string_view(desktop) == "gamescope") || (gamescope && *gamescope);
#else
        return false;
#endif
    }
    bool fullscreen() const;
    bool set_fullscreen(bool on);  // false if the system refused (logged)
    // Full screen at a refresh that is a whole multiple of 60 Hz, where the desktop's isn't and the screen has one at its size.
    void set_even_refresh(bool on);
    // F11 or Alt+Enter switched full screen since the last call: true once,
    // with *on what was asked for (the window may still be on its way), so
    // the setting can follow it.
    bool take_fullscreen_switch(bool* on);
    // True once if a full-screen window's picture didn't reach the screen
    // (window_sight.hpp): its swapchain is to be made anew, borderless for certain.
    bool take_unseen() { return sight_.take_remake(); }
    // The screen went dark since the last call: a laptop closed or sent to
    // sleep, whose programs may run on for minutes (Windows; elsewhere never).
    static bool take_screen_dark();
    // The system said since the last call that it is short of memory.
    static bool take_low_memory();
    static void watch_low_memory(bool on);  // (create and the end of the window do)
    // `on_held` is told (inside pump, on its thread) when the system keeps
    // that thread from returning, true, and when it's over, false: a drag of
    // the window's frame on Windows, the app out of the front on Android.
    void set_on_held(std::function<void(bool)> on_held) { on_held_ = std::move(on_held); }
    void held(bool on);  // (the system's callbacks')
    ::SDL_Window* sdl() const { return window_; }
    bool quit_requested() const { return quit_; }
    void stay_open() { quit_ = false; }  // the request isn't followed
#if defined(QILIN_IOS)
    // iPadOS allows no GPU work in the background: from SDL's "will enter
    // background" (the app no longer in front: Control Centre, a call, the
    // home screen) until "did enter foreground" this is true, and the game
    // parks (d3d.cpp). The system's callbacks reach SDL on the main thread,
    // inside the events' pump, before the events are queued; "did enter
    // background" waits (a second at most) for the game to say it has
    // parked, with set_parked, calling `pause` between its looks: what
    // parks may need the main thread to get there (d3d.cpp). Until a pause
    // is set nothing draws, and nothing is waited for.
    bool background() const;
    void set_parked(bool parked);
    void set_park_pause(void (*pause)());
#else
    bool background() const { return false; }  // never on the desktops
#endif

private:
    Window() = default;
    ::SDL_Window* window_ = nullptr;
#if defined(__APPLE__) && !defined(QILIN_IOS)
    void* metal_view_ = nullptr;  // SDL's, made with the window
    bool vulkan_held_ = false;    // the Vulkan library, held past the view's making
#endif
    bool quit_ = false;
    bool keep_pointer_ = false;
    bool sleep_allowed_ = false;
    uint32_t screens_changed_ = 0;
    uint64_t pointer_until_ = 0;  // SDL's milliseconds: the pointer shows until then
    bool even_refresh_ = false;  // set_even_refresh
    bool take_full_mode();       // the refresh rate for full screen on the screen it's on
    uint32_t mode_screen_ = 0;   // the screen (SDL_DisplayID) that was chosen for
    bool fullscreen_switched_ = false, fullscreen_asked_ = false;  // (take_fullscreen_switch)
    std::function<void(bool)> on_held_;
    bool held_ = false;
    bool focus_checked_ = false;
    // The window's place as kept (note_place), and whether it's the player's
    // (from the file, or moved since) or only where the window opened by
    // itself. seen_: the last look's, and since when it's so.
    void note_place();
    std::filesystem::path place_file_;
    WindowPlace place_, seen_;
    bool place_kept_ = false;
    uint64_t seen_at_ = 0;
    uint32_t place_display_ = 0;  // SDL's display id, maximised or full screen
    // The window and its screen, for the log, each time they change.
    void say_window();
    std::string window_said_;
    uint32_t window_lines_ = 0;
    // A second after screens or the window changed: is it on the screen it
    // belongs on, and does it cover it (mind_screen).
    void mind_screen();
    HomeScreen home_;
    uint64_t mind_at_ = 0;
    uint32_t cover_tries_ = 0;
    void watch_sight();
    SightWatch sight_;
#if defined(QILIN_IOS)
    void* metal_view_ = nullptr;  // SDL_MetalView, its layer the surface's (create_surface)
#endif
};

}  // namespace qilin::platform
