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
    // A window for a picture of width × height, at the largest whole
    // multiple of that size (in points, so scaled on high-DPI displays) that
    // fits the main display, titled `title`, ready for a Vulkan surface. Null with *error
    // set where there's no display, or no Vulkan library SDL can load.
    static std::unique_ptr<Window> create(const std::string& title, uint32_t width, uint32_t height, bool fullscreen,
                                          std::string* error);
    ~Window();
    Window(const Window&) = delete;
    Window& operator=(const Window&) = delete;

    std::vector<const char*> vulkan_instance_extensions() const;  // what a surface needs, valid while the window lives
    void* vulkan_loader() const;                                   // PFN_vkGetInstanceProcAddr, as SDL loaded it
    uint64_t create_surface(void* instance, std::string* error) const;  // a VkSurfaceKHR, 0 on failure

    // The drawable area in pixels, which on high-DPI displays is more than the size in points.
    void pixel_size(uint32_t* width, uint32_t* height) const;
    bool minimized() const;
    // The shape (width / height) of the desktop on the display the window is
    // on, or of the main display before there's a window; 0 if unknown.
    float screen_aspect() const;
    // The refresh rate of the screen the window is on, in Hz (0: not known).
    float refresh_rate() const;
    static float main_screen_aspect();

    // Handles what happened since the last call: closing the window asks the
    // runtime to stop (`quit_requested`), F11 and Alt+Enter switch fullscreen;
    // every event goes on to `input` too, if given (controllers coming and going).
    // `hook`, if given, sees each event first (the settings menu) and takes
    // it with true: keys and buttons it takes go no further.
    void pump(Input* input = nullptr, const std::function<bool(const SDL_Event&)>& hook = {});
    bool fullscreen() const;
    void set_fullscreen(bool on);
    // F11 or Alt+Enter switched full screen since the last call: true once,
    // with *on what was asked for (the window may still be on its way), so
    // the setting can follow it.
    bool take_fullscreen_switch(bool* on);
    ::SDL_Window* sdl() const { return window_; }
    bool quit_requested() const { return quit_; }
    // iPadOS: the app isn't in front (from SDL's "will enter background" to
    // its "did enter foreground"), where it may do no GPU work. Never on the desktops.
    bool background() const { return background_; }

private:
    Window() = default;
    ::SDL_Window* window_ = nullptr;
    bool quit_ = false;
    bool fullscreen_switched_ = false, fullscreen_asked_ = false;  // (take_fullscreen_switch)
    bool background_ = false;
};

}  // namespace qilin::platform
