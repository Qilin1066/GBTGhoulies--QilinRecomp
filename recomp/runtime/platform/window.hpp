// The game's window, through SDL3. It holds no Vulkan state: the renderer
// asks it for the instance extensions a surface needs, Vulkan's loader entry
// point (so the renderer and SDL load the same library) and the surface.
//
// SDL's events are pumped from the thread that created the window, which is
// the game's main thread: macOS takes events only on the process's first
// thread, and the runtime runs the game there.
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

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
    static std::unique_ptr<Window> create(const std::string& title, uint32_t width, uint32_t height, bool fullscreen,
                                          std::string* error, bool hidden = false);
    ~Window();
    Window(const Window&) = delete;
    Window& operator=(const Window&) = delete;

    std::vector<const char*> vulkan_instance_extensions() const;  // what a surface needs, valid while the window lives
    void* vulkan_loader() const;                                   // PFN_vkGetInstanceProcAddr, as SDL loaded it
    uint64_t create_surface(void* instance, std::string* error) const;  // a VkSurfaceKHR, 0 on failure

    // The drawable area in pixels. Either output may be null.
    void pixel_size(uint32_t* width, uint32_t* height) const;
    bool minimized() const;
    // The shape (width / height) of the desktop on the display the window is
    // on, or of the main display before there's a window; 0 if unknown.
    float screen_aspect() const;
    // The refresh rate of the screen the window is on, in Hz (0: not known).
    float refresh_rate() const;
    static float main_screen_aspect();

    // Dispatches this window's events and process-wide events to input
    // and then the hook. The hook can consume keys and buttons. Closing
    // this window or quitting the process always requests runtime shutdown.
    // On desktop, F11 and Alt+Enter toggle fullscreen.
    void pump(Input* input = nullptr, const std::function<bool(const SDL_Event&)>& hook = {});
    bool fullscreen() const;
    bool set_fullscreen(bool on);  // false if the system refused (logged)
    // F11 or Alt+Enter switched full screen since the last call: true once,
    // with *on what was asked for (the window may still be on its way), so
    // the setting can follow it.
    bool take_fullscreen_switch(bool* on);
    ::SDL_Window* sdl() const { return window_; }
    bool quit_requested() const { return quit_; }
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
    bool quit_ = false;
    bool fullscreen_switched_ = false, fullscreen_asked_ = false;  // (take_fullscreen_switch)
#if defined(QILIN_IOS)
    void* metal_view_ = nullptr;  // SDL_MetalView, its layer the surface's (create_surface)
#endif
};

}  // namespace qilin::platform
