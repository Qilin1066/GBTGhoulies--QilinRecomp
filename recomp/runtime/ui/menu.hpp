// The settings menu (Dear ImGui over the game's window), as ApbArcade--QilinRecomp and
// PunchOutWii--QilinRecomp have theirs: F1 or Esc, or Back and Start together on a
// controller, open it, and the game pauses under it. Its pages are the
// settings file's sections (platform/settings.hpp); closing it saves them.
// A hint names the keys for the first seconds of a run.
#pragma once

#include "menu_shortcut.hpp"
#include "menu_preview_input.hpp"

#include "frame_times.hpp"
#include <algorithm>
#include <array>
#include <optional>
#include <string>
#include <utility>
#include <vector>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>

#include "bonus_books.hpp"
#include "button_pictures.hpp"
#include "input.hpp"
#include "medal_reach.hpp"
#include "named_controls.hpp"
#include "saves.hpp"
#include "settings.hpp"
#include "system_letters.hpp"
#include "touch_controls.hpp"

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

    // The Game page's speaker test (no button without it).
    std::function<void()> test_sound;
    // How the sound is going, shown under it (nothing without it): the device
    // playing, empty for none; its rate and channels, 0 where not known.
    struct SoundNow {
        std::string device;
        uint32_t rate = 0, channels = 0, kept_ms = 0;
        uint64_t ran_dry = 0;
    };
    std::function<SoundNow()> sound_now;

    bool ok() const { return ok_; }  // the menu can draw (a window that takes a UI)
    bool open() const { return open_; }
    // Closes the menu, saving its settings, as leaving it does (for the window closing while it's open).
    void close_and_save() { close(); }
    bool quit_requested() const { return quit_; }
    void stay_open() { quit_ = false; }  // the request isn't followed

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
    // The page shown next: 0 Controls, 1 Display, 2 Game, 3 Comfort, 4 How to play, 5 Find (the preview's checks draw each).
    static constexpr int kPageCount = 6;
    void show_page(int page) { want_page_ = page; }
    // The page shown scrolled to its `part`-th window's worth (0 its top), from
    // the next frame on; false: it ends before that (the preview's --pictures).
    bool scroll_page(int part);
    void look_for(const std::string& word);  // the Find page, with this in it
    // F9 was pressed since the last call: a capture of the next frames is wanted.
    bool take_capture() { return std::exchange(capture_frames_, false); }
    // F10 was pressed since the last call: a picture of the frame shown is wanted.
    bool take_screenshot() { return std::exchange(screenshot_, false); }
    // Reload (texture packs) was pressed since the last call: the load folder is read again.
    bool take_reload_textures() { return std::exchange(reload_textures_, false); }
    // F6 was pressed since the last call, or a scene started again from the
    // Comfort page; and the same of F8 and photo mode (host/play_tools.cpp).
    bool take_again_key() { return std::exchange(again_key_, false); }
    bool take_again() { return std::exchange(again_, false); }
    bool take_photo() { return std::exchange(photo_asked_, false); }
    // Whether they work with this disc's edition (without: nothing of them is shown).
    bool play_tools = false;
    // The best time for each scene ("chapter1_scene2", milliseconds), and all of them forgotten.
    std::function<std::vector<std::pair<std::string, uint32_t>>()> scene_times;
    std::function<bool()> forget_times;
    // What is drawn for them over the frames: how photo mode works (`on`: it is), and the
    // scene's time so far with its best ("": nothing).
    void photo_mode(bool on, bool words) { photo_on_ = on, photo_words_ = words; }
    void scene_clock(std::string time, std::string best, bool part_only) {
        clock_ = std::move(time), clock_best_ = std::move(best), clock_part_ = part_only;
    }
    void medal_in_reach(MedalShown shown) { medal_ = std::move(shown); }
    // Where that picture is, or that it couldn't be written.
    void screenshot_done(const std::string& file, bool written);
    // With the menu open: how long the window may wait for something to happen
    // before the menu is drawn again, in milliseconds; 0 while it is being used.
    uint32_t idle_ms() const;
    // A line shown bottom left for a few seconds (where the hint goes); at
    // the menu's foot too while it is open.
    void banner(std::string text);
    void settings_not_saved();  // said in the log and on screen
    // The storybook's skip prompt (the game's A button and its bat, bottom
    // right) is drawn over the frames while this is true.
    void skip_prompt(bool shown) { skip_prompt_ = shown; }
    // The sounds in the world (the Comfort page's "Show where sounds come
    // from"): degrees from straight ahead, positive to the right, and 0-1 how
    // loud. Those out of view are marked at the screen's edge.
    struct SoundMark {
        float azimuth, strength;
        const char* who = "";  // whose it is, in English, said beside the arrow ("": no words)
        bool foe = false;      // ... one to look out for: its words in another colour, and with a "!"
    };
    void sound_marks(std::vector<SoundMark> marks);
    // Where the game's own numbers and pictures are in the window's corners
    // (left, right, top, bottom, 0-1; no width: none): the names keep off them.
    void hud_corners(const std::array<std::array<float, 4>, 4>& corners) { hud_corners_ = corners; }
    void no_hint() { hint_until_ = banner_until_ = 0; }  // the marks alone (the preview's --marks)
    // The ghouls in view (the Comfort page's "Mark the ghouls"): where the top
    // of each is, 0-1 across and down the window.
    struct GhoulMark {
        float x, y;
        bool reaper = false;  // the Grim Reaper: another shape and colour
    };
    void ghoul_marks(std::vector<GhoulMark> marks) { ghoul_marks_ = std::move(marks); }
    // Where what the scene waits for is, for this frame (show_way): as the
    // marks, or past the window's sides, the direction it's in.
    struct WayMark {
        float x, y;
        bool outside;
    };
    void way_mark(const std::optional<WayMark>& mark) { way_mark_ = mark; }
    // The same for the scene's bonus book (show_book).
    void book_mark(const std::optional<WayMark>& mark) { book_mark_ = mark; }
    // The books found, by chapter (empty: no save yet), as the menu opens; shown with play_tools.
    void bonus_books(std::vector<ChapterBooks> books) { books_ = std::move(books); }
    // The game's message that is up ("": none), with own_buttons: which of the
    // player's own the sticks and buttons it names are is said under it.
    void message_up(const std::string& words) {
        if (words != message_) message_ = words, named_ = controls_named(words);
    }
    // The game's last messages, the newest first (no list of them without it).
    std::function<std::vector<std::string>()> last_messages;
    // The game's button pictures for what was used last (button_pictures.hpp).
    ButtonFaces button_faces();

private:
    qilin::MenuShortcut menu_shortcut_;
    qilin::MenuPreviewInput preview_input_;
    void toggle();
    void close();
    void draw_menu();
    void draw_hint();
    void draw_skip_prompt();
    void draw_sound_marks();
    void draw_ghoul_marks();
    void draw_way_mark(const WayMark& mark, bool book);
    std::string own_words(platform::Control c);  // of a control a message names; "": it is as the message has it
    void draw_named_controls(const std::string& words);
    void books_list();
    void see_player(const SDL_Event& e);
    void draw_photo_words();
    void place_clock();
    void draw_clock();
    float over_clock() const { return clock_box_[3] > 0 ? clock_box_[3] + 6 : 0; }  // how far up what else is at the bottom goes for it
    void play_section();  // the Comfort page's first
    void draw_frame_times();
    void controls_page();
    void display_page();
    void shape_settings();       // the Display page's parts
    void frame_rate_settings();
    void scaling_settings();
    void hud_settings();
    void shadow_settings();
    void game_page();
    void speaker_settings();     // the Game page's
    void about_section();
    void comfort_page();
    void saves_section();  // the backups of the saves (saves_section.cpp)
    void play_page();  // how the game is played, with the player's own keys and buttons
    void find_page();
    // Text spoken by the system's voice while the menu is read aloud (never from a hidden window, a test's).
    void speak(const std::string& text, bool now = true);
    void read_aloud();      // what is new in the menu since the last frame: the page, the item, its value, the note
    void switch_reading();  // F2
    // `ms` for reading something, longer with the setting for the game's messages.
    uint64_t reading_ms(uint64_t ms) const { return ms * std::max(s_.message_time, 100u) / 100; }
    void find_changed_settings();              // those not at their defaults, for their dots and for Find
    std::string way_back(bool gamepad) const;  // how the one chosen goes back to its default ("": it's there)
    void set_back(const char* label);          // that setting to its default
    void take_edited_file();                   // the settings file, changed by someone else while the game runs
    void page_foot(int page);        // its defaults, and what this visit changed undone
    void kept_settings();            // the profiles
    void controller_view();          // the sticks and triggers as they are and as the game reads them
    void window_place_settings();    // which screen, and the window's size
    // The keys of control `c`, or of the two rows after them: the walk keys and the fighting ones.
    static constexpr uint32_t kKeyRows = platform::kControlCount + 2;
    static const char* key_row(uint32_t c);  // what the row is called
    std::vector<std::string>& key_list(uint32_t c) { return c < platform::kControlCount ? s_.keys[c] : c == platform::kControlCount ? s_.walk_keys : s_.fight_keys; }
    void bind_key(const std::string& name);  // to capture_
    // The controller layout the page shows and changes: that of controller
    // 1's kind where it has its own, else everyone's.
    platform::PadMap& pad_map();
    void pad_input_choice(const char* label, platform::Control* input);  // a list of a controller's buttons and triggers
    void battery_low(const SDL_Event& e);
    // The controller drawn on an iPhone's or iPad's screen: whether it is to
    // be there now, a finger on it (false: beside it), and all let go.
    bool touch_wanted() const;
    bool touch_there() const;  // the same, but for the menu being over them
    PlayedWith played_with() const;
    bool touch(const SDL_Event& e);
    void let_touch_go();
    bool fingers(const SDL_Event& e);  // three at once on a touch screen: the menu
    void changed();
    void tell_rate();          // the frame rate to come, to the phone's screen
    void phone(int32_t what);  // a platform::PhoneEvent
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
    bool see_through_ = false;  // at the last draw a setting of the picture's was being moved: the menu lets the picture through
    uint64_t used_at_ = 0;      // SDL's milliseconds: when the player last did something in the menu
    uint32_t screens_seen_ = 0; // Window::screens_changed as screens_ was listed
    void picture_setting();     // after such a setting: see_through_
    bool textures_waiting_ = false;  // the last frame's overlay uploads ImGui's textures: the next waits for it
    uint32_t rate_told_ = 0;  // tell_rate's last (0: as many as the screen shows, which is how it starts)
    bool started_told_ = false;
    uint64_t hint_until_ = 0;
    bool capture_frames_ = false;
    bool reload_textures_ = false;
    bool screenshot_ = false;
    bool again_key_ = false, again_ = false, photo_asked_ = false, photo_on_ = false, photo_words_ = false;
    MedalShown medal_;  // the medal in reach, drawn where the clock is
    std::string clock_, clock_best_;
    std::array<std::string, 2> clock_lines_;
    std::array<float, 4> clock_box_{};  // x, y, width, height; no height: not shown
    bool clock_part_ = false;
    bool times_forgotten_ = false;  // the best times: asked whether to forget them
    std::string banner_;
    bool skip_prompt_ = false;
    std::vector<SoundMark> sound_marks_;
    std::array<std::array<float, 4>, 4> hud_corners_{};
    std::vector<GhoulMark> ghoul_marks_;
    std::optional<WayMark> way_mark_, book_mark_;
    std::vector<ChapterBooks> books_;
    std::string message_;
    std::vector<NamedControl> named_;  // what it names
    std::optional<PlayedWith> played_with_;  // none yet
    uint64_t banner_until_ = 0;
    FrameTimes frame_times_;
    std::vector<std::string> frame_details_;
    int capture_ = -1;            // the control waiting for a key, or -1
    int capture_pad_ = -1;        // the control waiting for a controller's button, trigger or stick, or -1
    bool pad_settling_ = false;   // a controller's input was just taken: the menu ignores controllers until it's let go
    bool pad_armed_ = false;      // capture_pad_ waits: what was held when it began (a stick still pushed) has been let go
    uint64_t capture_until_ = 0;  // when waiting gives up
    std::string note_;            // said at the menu's foot, in view whatever the page is scrolled to
    platform::Settings before_;     // as the menu was opened, for undoing
    bool before_full_ = false;
    bool busy_ = false;             // at the last frame's end an item or a list was being worked: B is its
    char find_[64] = "";
    bool find_changed_ = false;     // the Find page shows what isn't at its default
    float help_lines_ = 0.0f;       // the room for explanations at the menu's foot, in lines of text
    bool menu_text_held_ = false;   // the window has no room for text as large as was asked for
    bool find_focus_ = false;       // the Find page's box takes the keyboard at the next draw
    int touch_scrolls_ = -1;        // the page a finger on the words is dragging (-1: none)
    std::vector<std::pair<uint64_t, uint64_t>> fingers_;  // touching the screen now: device and finger
    TouchControls touch_controls_;
    std::vector<uint32_t> battery_said_;                  // controllers whose low battery has been said
    std::vector<std::string> screens_;                    // as the menu was opened
    int screen_ = -1;
    std::array<bool, platform::kProfiles> profile_there_{};
    uint32_t profile_asked_ = 0;    // the profile there already whose replacing was asked about (0: none)
    float want_scroll_ = -1.0f;      // where to scroll the page to (below 0: left alone),
    float page_end_ = 0.0f, page_view_ = 0.0f;  // and at the last frame how far it can be, and how much of it shows
    int page_ = 0, want_page_ = -1;  // the page shown, and one asked for (-1: none)
    int said_page_ = -1;             // read_aloud's last
    std::string said_words_, said_value_, said_note_;
    bool said_quitting_ = false;
    uint32_t channels_at_start_ = 0;  // the sound output setting the game started with
    std::vector<platform::saves::Backup> backups_;     // the saves' copies, listed as their section is first drawn in a visit
    std::optional<std::filesystem::path> restore_asked_;  // the one the next start goes back to, read then too
    bool backups_listed_ = false;
    std::string saves_note_;                           // what the last press there did
    std::vector<std::string> sound_devices_;  // the playback devices, listed when the menu opens and its list does
    SystemLetters letters_;  // for the names above and the folders'
};

}  // namespace qilin::ui
