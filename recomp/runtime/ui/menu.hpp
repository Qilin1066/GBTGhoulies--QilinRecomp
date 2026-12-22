// The settings menu (Dear ImGui over the game's window), as ApbArcade--QilinRecomp and
// PunchOutWii--QilinRecomp have theirs: F1 or Esc, or Back and Start together on a
// controller, open it, and the game pauses under it. Its pages are the
// settings file's sections (platform/settings.hpp); closing it saves them.
// A hint names the keys for the first seconds of a run.
#pragma once

#include "menu_shortcut.hpp"
#include "menu_preview_input.hpp"

#include "frame_times.hpp"
#include <array>
#include <string>
#include <utility>
#include <vector>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>

#include "input.hpp"
#include "settings.hpp"

union SDL_Event;

namespace qilin::gfx {
class Renderer;
}
namespace qilin::platform {
class Window;
class Input;
}  // namespace qilin::platform

namespace qilin::ui {

class Menu {
public:
    // `apply` puts settings into effect (the renderer's picture, the sound's
    // volume, the controls); it's called whenever one changes. `input`, if
    // given, is where a controller SDL doesn't list (Windows' XInput, read
    // directly) is seen, so it opens and works the menu too.
    Menu(platform::Window& window, gfx::Renderer& renderer, platform::Settings& settings, std::filesystem::path folder,
         std::function<void(const platform::Settings&)> apply, platform::Input* input = nullptr);
    ~Menu();
    Menu(const Menu&) = delete;
    Menu& operator=(const Menu&) = delete;

    bool ok() const { return ok_; }  // the menu can draw (a window that takes a UI)
    bool open() const { return open_; }
    // Closes the menu, saving its settings, as leaving it does (for the window closing while it's open).
    void close_and_save() { close(); }
    bool quit_requested() const { return quit_; }

    // An event from the window, first: true if the menu takes it (the game
    // doesn't see keys and buttons while the menu is up).
    bool handle(const SDL_Event& e);
    // Builds what's drawn over the next frame shown (the menu, or the hint),
    // or nothing.
    void tick();
    // A frame reached the screen, this long after the last (the counter's);
    // `details` are lines the counter shows under its numbers.
    void frame_shown(double ms, std::vector<std::string> details);
    // Frames between these two aren't counted (the menu's pause).
    void restart_frame_times() { frame_times_.clear(); }
    // The page shown next: 0 Controls, 1 Display, 2 Game (the preview's checks draw each).
    void show_page(int page) { want_page_ = page; }
    // F9 was pressed since the last call: a capture of the next frames is wanted.
    bool take_capture() { return std::exchange(capture_frames_, false); }
    // Reload (texture packs) was pressed since the last call: the load folder is read again.
    bool take_reload_textures() { return std::exchange(reload_textures_, false); }
    // A line shown bottom left for a few seconds (where the hint goes).
    void banner(std::string text);
    void settings_not_saved();  // said in the log and on screen
    // The storybook's skip prompt (the game's A button and its bat, bottom
    // right) is drawn over the frames while this is true.
    void skip_prompt(bool shown) { skip_prompt_ = shown; }

private:
    qilin::MenuShortcut menu_shortcut_;
    qilin::MenuPreviewInput preview_input_;
    void toggle();
    void close();
    void draw_menu();
    void draw_hint();
    void draw_skip_prompt();
    void draw_frame_times();
    void controls_page();
    void display_page();
    void aspect_combo();
    void shadow_settings();
    void game_page();
    void changed();
    void bind_pad(platform::Control input);
    void pause_for(const char* why);  // the menu opened by itself, saying why
    void controller_list(int* count);
    // Controllers read through Windows' XInput directly (Input::direct_pad):
    // Back and Start, a press while the picture is looked at, or the input
    // being set, from what changed since the last call; direct_nav gives
    // ImGui their buttons and sticks, as SDL's backend does SDL's.
    void direct_pads();
    void direct_nav();
    bool pad_held() const;  // any controller (SDL's or a direct one) has an input held
    uint32_t direct_count() const;

    platform::Input* input_ = nullptr;
    std::array<platform::PadInputs, 4> direct_{};  // each port's direct controller as last seen (all released: none)
    std::array<bool, 4> direct_there_{};

    platform::Window& window_;
    gfx::Renderer& renderer_;
    platform::Settings& s_;
    std::filesystem::path folder_;
    std::function<void(const platform::Settings&)> apply_;
    bool ok_ = false, sdl_backend_ = false, vulkan_backend_ = false;
    bool open_ = false, quit_ = false, close_asked_ = false, peek_ = false, drawing_ = false;
    // The window's full screen as last seen: what the player changes (F11,
    // Alt+Enter, the menu) is kept, a --fullscreen start alone isn't.
    bool window_full_ = false;
    bool focus_next_ = false;  // focus the settings window at the next draw (each visit's first)
    bool textures_waiting_ = false;  // the last frame's overlay uploads ImGui's textures: the next waits for it
    uint64_t hint_until_ = 0;
    bool capture_frames_ = false;
    bool reload_textures_ = false;
    std::string banner_;
    bool skip_prompt_ = false;
    uint64_t banner_until_ = 0;
    FrameTimes frame_times_;
    std::vector<std::string> frame_details_;
    int capture_ = -1;            // the control waiting for a key, or -1
    int capture_pad_ = -1;        // the control waiting for a controller's button, trigger or stick, or -1
    bool pad_settling_ = false;   // a controller's input was just taken: the menu ignores controllers until it's let go
    bool pad_armed_ = false;      // capture_pad_ waits: what was held when it began (a stick still pushed) has been let go
    uint64_t capture_until_ = 0;  // when waiting gives up
    std::string note_;            // said at the menu's foot, in view whatever the page is scrolled to
    int page_ = 0, want_page_ = -1;  // the page shown, and one asked for (-1: none)
    uint32_t channels_at_start_ = 0;  // the sound output setting the game started with
    std::vector<std::string> sound_devices_;  // the playback devices, listed when the menu opens and its list does
};

}  // namespace qilin::ui
