// qilin_menu_preview: the window, the renderer's present pass and the
// settings menu, with a test card where the game's picture will be. It is
// how the menu and the picture settings (scaling, smoothing, FSR, SMAA, the
// CRT look, vsync, full screen, the keys) are tried before the game runs,
// and it reads and writes the real settings file. From
// BarbieWildHorseRescue-QilinRecomp's (the same in SimpsonsRoadRage--QilinRecomp).
//
//   qilin_menu_preview [--data-dir DIR] [--frames N] [--open-menu] [--hidden] [--gpu N]
//                      [--size WxH] [--pictures DIR [--find WORDS | --marks FILE]]
//
// --frames N stops after N frames (for checks without a person);
// --open-menu opens the menu at start, as F1 would; --hidden never shows the
// window (ctest's run: drawn and presented all the same, nothing on screen,
// the focus left where it is).
// --pictures DIR writes every page as the menu draws it, from its top to its
// foot, to DIR as PNG files and stops: with the text size and language of the
// settings file, in a window of --size, hidden. --find: the Find page alone,
// with these words in it. --marks: instead of the pages, the marks of a hidden
// run's sounds as that size of window shows them, see-through, to be laid over
// the pictures of the run: a line of the sound log (--log-sounds, --dump-frames)
// each, "picture NAME.png;DEGREES:LOUDNESS:!WHO;...". What else is drawn over
// the game can be written into such a line: "clock TIME BEST" (the scene's),
// "medal MEDAL HAS AT VALUE" (0 bronze to 3 platinum, -1 none), "photo" (photo
// mode's words), "skip" (the storybook's prompt), "said WORDS" (a message),
// "way X Y" and "book X Y" (the arrows; 0-1 in the picture), "message WORDS"
// (one of the game's, for the controls it names).
#include <SDL3/SDL.h>

#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "command_line.hpp"
#include "gfx.hpp"
#include "goals.hpp"
#include "input.hpp"
#include "menu.hpp"
#include "menu_widgets.hpp"
#include "menu_picture.hpp"
#include "path.hpp"
#include "settings.hpp"
#include "window.hpp"

using namespace qilin;

namespace {

constexpr uint32_t kWidth = 640, kHeight = 480;  // the console's frame

// The settings' picture, for the renderer (as the runtime applies them).
void apply(gfx::Renderer& r, platform::Input& input, const platform::Settings& s, float aspect) {
    gfx::Picture p = r.picture();
    p.scaling = gfx::Picture::Scaling(uint8_t(s.scaling));
    p.smooth = s.smooth;
    p.fsr = s.fsr;
    p.sharpness = float(s.sharpness) / 100.0f;
    p.smaa = s.smaa;
    p.fsr3 = s.fsr3 != platform::Settings::Fsr3::Off;
    p.fsr3_ratio = platform::fsr3_ratio(s.fsr3);
    p.fsr3_fg = p.fsr3 && s.fsr3_fg;
    p.look = gfx::Picture::Look(uint8_t(s.look));
    p.scanlines = float(s.scanlines) / 100.0f;
    p.mask = float(s.mask) / 100.0f;
    p.brightness = float(s.brightness) / 100.0f, p.contrast = float(s.contrast) / 100.0f, p.gamma = float(s.gamma) / 100.0f;
    p.saturation = float(s.saturation) / 100.0f;
    p.colour_aid = gfx::Picture::ColourAid(uint8_t(s.colour_aid));
    p.vsync = s.vsync;
    p.adaptive_vsync = s.adaptive_vsync;
    p.own_rotation = s.own_rotation;
    p.exclusive = s.exclusive_fullscreen;
    p.shortest = s.shortest_delay && s.frame_rate != platform::Settings::FrameRate::Original;
    p.low_latency = s.low_latency || p.shortest;
    p.aspect = aspect;
    r.set_picture(p);
    r.set_anisotropy(s.anisotropy);
    input.set_keys(s.keys);
    input.set_pad(s.pad);
    input.set_rumble(s.rumble);
    // As the game applies them (d3d.cpp), so the preview's controller feels the same.
    input.set_rumble_strength(s.rumble_strength);
    input.set_stick_deadzone(s.stick_deadzone);
}

// The player's data folder, as host/run.cpp's default_data_dir finds it.
std::filesystem::path default_data_folder() {
    auto env = [](const char* name) -> std::filesystem::path {
        const std::string v = qilin::environment_utf8(name);
        return v.empty() ? std::filesystem::path() : qilin::native_path(v);
    };
#if defined(_WIN32)
    std::filesystem::path base = env("LOCALAPPDATA");
#elif defined(__APPLE__)
    std::filesystem::path base = env("HOME");
    if (!base.empty()) base /= "Library/Application Support";
#else
    std::filesystem::path base = env("XDG_DATA_HOME");
    if (base.empty() && !env("HOME").empty()) base = env("HOME") / ".local/share";
#endif
    if (base.empty()) base = ".";
    return base / "qilin" / "ghoulies";
}

// A test card: colour bars, a grey ramp, a border at the frame's edge and a
// bar that moves a pixel a frame (tearing and pacing show on it).
void draw_card(gfx::Renderer& r, uint64_t frame) {
    const float black[4] = {0, 0, 0, 1};
    r.clear(nullptr, 0, gfx::kClearColor | gfx::kClearDepth | gfx::kClearStencil, black, 1.0f, 0);
    auto fill = [&](int32_t x, int32_t y, uint32_t w, uint32_t h, float red, float green, float blue) {
        const gfx::Rect rect{x, y, w, h};
        const float c[4] = {red, green, blue, 1};
        r.clear(&rect, 1, gfx::kClearColor, c, 1.0f, 0);
    };
    fill(0, 0, kWidth, kHeight, 1, 1, 1);
    fill(2, 2, kWidth - 4, kHeight - 4, 0.08f, 0.08f, 0.10f);
    static const float kBars[7][3] = {{1, 1, 1}, {1, 1, 0}, {0, 1, 1}, {0, 1, 0}, {1, 0, 1}, {1, 0, 0}, {0, 0, 1}};
    for (int k = 0; k < 7; ++k) fill(40 + 80 * k, 60, 80, 200, kBars[k][0] * 0.75f, kBars[k][1] * 0.75f, kBars[k][2] * 0.75f);
    for (int k = 0; k < 16; ++k) fill(40 + 35 * k, 280, 35, 60, float(k) / 15.0f, float(k) / 15.0f, float(k) / 15.0f);
    for (int k = 0; k < 280; k += 2) fill(40 + k, 360, 1, 40, 1, 1, 1);  // single-pixel lines: scaling and smoothing show here
    fill(int32_t(40 + frame % 560), 420, 8, 20, 1, 0.6f, 0.8f);
}

// --marks: a line's sounds given to the menu, and what it drew of them.
void show_marks(ui::Menu& menu, const std::string& line) {
    static std::string words[64];
    std::vector<ui::Menu::SoundMark> marks;
    for (size_t at = line.find(';'); at != std::string::npos && marks.size() < std::size(words); at = line.find(';', at + 1)) {
        float azimuth = 0, strength = 0;
        int read = 0;
        if (std::sscanf(line.c_str() + at, ";%f:%f:%n", &azimuth, &strength, &read) != 2 || !read) continue;
        std::string who = line.substr(at + size_t(read), line.find(';', at + 1) - at - size_t(read));
        const bool foe = who.starts_with('!');
        std::string& kept = words[marks.size()] = foe ? who.substr(1) : who;
        marks.push_back({azimuth, strength, kept.c_str(), foe});
    }
    menu.sound_marks(std::move(marks));
    menu.scene_clock({}, {}, false), menu.medal_in_reach({}), menu.run_clock({}), menu.photo_mode(false, false), menu.skip_prompt(false), menu.goes_fast(false), menu.way_mark({}), menu.book_mark({}), menu.message_up({});
    std::vector<ui::Menu::GhoulMark> ghouls;
    std::vector<RoomRule> rules;
    std::array<std::array<float, 4>, 4> corners{};
    size_t corner = 0;
    for (size_t at = line.find(';'); at != std::string::npos; at = line.find(';', at + 1)) {
        const std::string item = line.substr(at + 1, line.find(';', at + 1) - at - 1);
        char first[32] = {}, second[32] = {}, third[32] = {};
        int medal = 0, has = 0;
        std::array<float, 4> r{};
        if (std::sscanf(item.c_str(), "hud %f %f %f %f", &r[0], &r[1], &r[2], &r[3]) == 4) corners[corner++ % 4] = r;
        else if (std::sscanf(item.c_str(), "clock %31s %31s", first, second) >= 1) menu.scene_clock(first, second, false);
        else if (std::sscanf(item.c_str(), "run %31s %31s %31s", first, second, third) >= 2) menu.run_clock({first, second, third});
        else if (std::sscanf(item.c_str(), "medal %d %d %31s %31s", &medal, &has, first, second) == 4 && medal >= 0 && medal < 4 && has >= -1 && has < 4)
            menu.medal_in_reach({MedalInReach::kAt, medal, has, first, second});
        else if (item == "photo") menu.photo_mode(true, true);
        else if (std::sscanf(item.c_str(), "way %f %f", &r[0], &r[1]) == 2)
            menu.way_mark(ui::Menu::WayMark{r[0], r[1], r[0] < 0 || r[0] > 1 || r[1] < 0 || r[1] > 1});
        else if (std::sscanf(item.c_str(), "book %f %f", &r[0], &r[1]) == 2)
            menu.book_mark(ui::Menu::WayMark{r[0], r[1], r[0] < 0 || r[0] > 1 || r[1] < 0 || r[1] > 1});
        else if (std::sscanf(item.c_str(), "ghoul %f %f %f %f", &r[0], &r[1], &r[2], &r[3]) >= 3) ghouls.push_back({r[0], r[1], false, r[3] > 0, r[2]});  // (its health, 1: marked too)
        else if (std::sscanf(item.c_str(), "rule %d %d %f", &medal, &has, &r[0]) == 3) rules.push_back({uint32_t(medal), has, uint32_t(r[0])});  // (kind, number, ghoul)
        else if (item.starts_with("message ")) menu.message_up(item.substr(8));
        else if (item == "skip") menu.skip_prompt(true);
        else if (item == "fast") menu.goes_fast(true);
        else if (item.starts_with("said ")) menu.banner(item.substr(5));
    }
    menu.ghoul_marks(std::move(ghouls)), menu.room_rules(std::move(rules));
    menu.hud_corners(corners);
}
bool write_marks(const std::filesystem::path& folder, const std::string& line) {
    std::error_code ec;
    std::filesystem::create_directories(folder, ec);
    const std::string file = qilin::utf8_path(folder / qilin::native_path(line.substr(0, line.find(';'))).filename());
    const ImDrawData* drawn = ImGui::GetDrawData();
    if (drawn && gfx::write_png(file, ui::menu_picture(*drawn, uint32_t(drawn->DisplaySize.x), uint32_t(drawn->DisplaySize.y), true))) return true;
    std::fprintf(stderr, "qilin_menu_preview: can't write %s\n", file.c_str());
    return false;
}

}  // namespace

int main(int argc, char** argv) {
    // On Windows the arguments as UTF-16 made UTF-8 (a data folder outside
    // the code page), as qilin_run reads them.
    const qilin::CommandLine command_line(argc, argv);
    argc = command_line.count();
    argv = command_line.values();
    std::filesystem::path folder = default_data_folder();
    long frames = -1;
    bool open_menu = false, hidden = false;
    int gpu = -1;
    unsigned size_w = 0, size_h = 0;
    std::filesystem::path pictures;
    std::string find;
    std::vector<std::string> marks;  // --marks' lines
    for (int k = 1; k < argc; ++k) {
        const std::string a = argv[k];
        if (a == "--data-dir" && k + 1 < argc) folder = qilin::native_path(argv[++k]);
        else if (a == "--frames" && k + 1 < argc) frames = std::atol(argv[++k]);
        else if (a == "--gpu" && k + 1 < argc) gpu = std::atoi(argv[++k]);
        else if (a == "--open-menu") open_menu = true;
        else if (a == "--size" && k + 1 < argc && std::sscanf(argv[k + 1], "%ux%u", &size_w, &size_h) == 2 && size_w && size_h) ++k;
        else if (a == "--pictures" && k + 1 < argc) pictures = qilin::native_path(argv[++k]), open_menu = hidden = true;
        else if (a == "--find" && k + 1 < argc) find = argv[++k];
        else if (a == "--marks" && k + 1 < argc) {
            std::ifstream in(qilin::native_path(argv[++k]));
            for (std::string line; std::getline(in, line);)
                if (const size_t at = line.find("picture "); at != std::string::npos) marks.push_back(line.substr(at + 8));
            if (marks.empty()) {
                std::fprintf(stderr, "qilin_menu_preview: no line \"picture NAME.png;...\" in %s\n", argv[k]);
                return 2;
            }
        }
        else if (a == "--open-folds") ui::menu_imgui::g_state.folds_open = true;
        else if (a == "--hidden") hidden = true;
        else {
            std::fprintf(stderr, "usage: qilin_menu_preview [--data-dir DIR] [--frames N] [--open-menu] [--hidden] [--gpu N] [--size WxH] [--pictures DIR [--find WORDS | --marks FILE]]\n");
            return 2;
        }
    }
    if (!marks.empty()) open_menu = false;
    static platform::Settings settings = platform::load_settings(folder);
    std::printf("qilin_menu_preview: settings in %s\n", qilin::utf8_path(platform::settings_file(folder)).c_str());

    const float aspect = platform::aspect_ratio(settings, platform::Window::main_screen_aspect());
    std::string why;
    std::unique_ptr<platform::Window> window = platform::Window::create(
        "Grabbed by the Ghoulies", size_w ? size_w : uint32_t(480.0f * (aspect > 0 ? aspect : 4.0f / 3.0f) + 0.5f), size_w ? size_h : 480,
        settings.fullscreen && pictures.empty(), &why, hidden);
    if (!window) {
        std::fprintf(stderr, "qilin_menu_preview: no window: %s\n", why.c_str());
        return 77;  // nothing to show it on: skipped, not failed
    }
    platform::Input input;
    input.start();

    gfx::Config gc;
    gc.width = kWidth;
    gc.height = kHeight;
    gc.gpu = gpu;
    gc.card = settings.graphics_card;
    platform::Window* w = window.get();
    gc.surface.instance_extensions = w->vulkan_instance_extensions();
    gc.surface.loader = w->vulkan_loader();
    gc.surface.create = [w](void* instance, std::string* error) { return w->create_surface(instance, error); };
    gc.surface.size = [w](uint32_t* pw, uint32_t* ph) {
        if (w->minimized()) *pw = *ph = 0;
        else w->pixel_size(pw, ph);
    };
    std::unique_ptr<gfx::Renderer> renderer = gfx::Renderer::create(gc, &why);
    if (!renderer) {
        std::fprintf(stderr, "qilin_menu_preview: can't start the renderer: %s\n", why.c_str());
        return frames >= 0 ? 77 : 3;  // a check on a machine without Vulkan: skipped, not failed
    }
    std::printf("qilin_menu_preview: %s\n", renderer->device_name().c_str());
    auto shape = [&] {
        const float a = platform::aspect_ratio(settings, window->screen_aspect());
        return a > 0 ? a : 4.0f / 3.0f;
    };
    apply(*renderer, input, settings, shape());

    std::unique_ptr<ui::Menu> menu;
    auto last = std::chrono::steady_clock::now();
    int shot_page = find.empty() ? 0 : int(ui::Menu::kFindPage), shot_part = 0, shot_wait = 0;  // --pictures: which is next
    for (uint64_t frame = 0; frames < 0 || frame < uint64_t(frames); ++frame) {
        if (menu) window->pump(&input, [&](const SDL_Event& e) { return menu->handle(e); });
        else window->pump(&input);
        if (window->quit_requested() || (menu && menu->quit_requested())) {
            // The window closed with the menu up: its changes saved, as the game does (d3d.cpp), not lost.
            if (menu && menu->open()) menu->close_and_save();
            break;
        }
        draw_card(*renderer, frame);
        // Each page drawn in turn in a check without a person, each in
        // another of the menu's languages; Find with something to find.
        if (menu && menu->open() && !pictures.empty()) {
            // A few frames for the page to be turned to and for its size to settle, then its picture.
            if (shot_wait == 0 && shot_part == 0) {
                if (find.empty()) menu->show_page(shot_page);
                else menu->look_for(find);
            }
            if (++shot_wait == 5) {
                shot_wait = 0;
                const ImDrawData* drawn = ImGui::GetDrawData();
                std::error_code ec;
                std::filesystem::create_directories(pictures, ec);
                const std::filesystem::path file = pictures / ("page" + std::to_string(shot_page + 1) + "-" + std::to_string(shot_part + 1) + ".png");
                if (!drawn || !gfx::write_png(qilin::utf8_path(file), ui::menu_picture(*drawn, uint32_t(drawn->DisplaySize.x), uint32_t(drawn->DisplaySize.y)))) {
                    std::fprintf(stderr, "qilin_menu_preview: can't write %s\n", qilin::utf8_path(file).c_str());
                    return 5;
                }
                ++shot_part;
                if (!menu->scroll_page(shot_part)) {
                    shot_part = 0;
                    if (++shot_page >= ui::Menu::kPageCount || !find.empty()) break;
                }
            }
        }
        if (menu && !marks.empty() && !pictures.empty()) {
            menu->no_hint();
            // (Each for three frames: ImGui's windows, of photo mode's words, aren't there in their first.)
            if (shot_wait == 3) {
                if (!write_marks(pictures, marks[size_t(shot_page)])) return 5;
                shot_wait = 0, ++shot_page;
            }
            if (size_t(shot_page) >= marks.size()) break;
            show_marks(*menu, marks[size_t(shot_page)]);
            ++shot_wait;
        }
        if (menu && open_menu && pictures.empty() && frames > 0 && frame % 8 == 7) {
            const int page = int(frame / 8 % ui::Menu::kPageCount);
            static constexpr uint32_t kLanguages[ui::Menu::kPageCount] = {3, 4, 5, 6, 3, 4, 5};
            settings.menu_language = kLanguages[page];
            settings.menu_contrast = page == ui::Menu::kGamePage;
            if (page == ui::Menu::kFindPage) menu->look_for("hud");
            else menu->show_page(page);
        }
        if (menu) menu->tick();
        renderer->present();
        const auto now = std::chrono::steady_clock::now();
        if (menu && settings.performance_overlay)
            menu->frame_shown(std::chrono::duration<double, std::milli>(now - last).count(), {"the menu's preview: a test card, no game"});
        last = now;
        // The menu, once the window has shown a frame (it draws with the window's images).
        if (!menu) {
            auto m = std::make_unique<ui::Menu>(*window, *renderer, settings, folder,
                                                [&](const platform::Settings& s) { apply(*renderer, input, s, shape()); }, &input);
            if (!m->ok()) {
                std::fprintf(stderr, "qilin_menu_preview: the menu can't draw on this window\n");
                return 4;
            }
            // As in the game, with made-up best times.
            m->play_tools = true;
            m->last_messages = [] { return std::vector<std::string>{"Crivens: The key is hidden somewhere in this room, sir.", "Look for the Grab icon."}; };
            m->room_rules({{3, 4, 60}, {11, -1, 0}});
            m->scene_times = [] { return std::vector<std::pair<std::string, qilin::SceneTime>>{{"chapter1_scene2", 61300}, {"chapter2a_scene10", {83456, true}}}; };
            m->mods = [](const std::vector<std::string>&, bool) {
                return std::vector<ModShown>{{"Better Kitchen", true, 14, 0, ""}, {"Loud Zombies", true, 3, 1, "xwavebank/099edd10"}, {"My first try", true, 0, 0, ""}, {"Old one", false, 0, 0, ""}};
            };
            m->runs.shown = [] {
                RunsShown shown;
                shown.done = {{"2026-12-24", "2:58:41.3", "3:40:02.9", 3, 0, true}, {"2026-12-20", "2:49:10.0", "4:01:12.5", 1, kNoteFight | kNoteQuick, false}};
                shown.best = {{"1:01.3", {"chapter1_scene1", 61300, 90000}}, {"1:23.4", {"chapter1_scene3", 144700, 201000}}};
                shown.now = RunsShown::Line{"2026-12-24", "12:34.5", "20:11.2", 2, kNoteCutscenes, false};
                return shown;
            };
            m->runs.give_up = m->runs.forget = [] { return true; };
            m->runs.livesplit = [](bool* written) { return *written = true, std::string("C:/Games/ghoulies.lss"); };
            m->goals = [] {
                std::vector<GoalShown> list;
                for (const Goal& goal : kGoals) {
                    const size_t n = list.size();
                    list.push_back({&goal, n % 3 == 0, n % 6 == 0 ? "2026-12-24" : "", goal.needs / 3});
                }
                return list;
            };
            {
                std::array<uint8_t, 13> found{0xFF, 0x0F, 0xF7, 0x5E, 0x21};
                m->bonus_books(books_by_chapter(found));
            }
            menu = std::move(m);
            if (open_menu) {
                SDL_Event e;
                std::memset(&e, 0, sizeof e);
                e.type = SDL_EVENT_KEY_DOWN;
                e.key.key = SDLK_F1;
                e.key.scancode = SDL_SCANCODE_F1;
                e.key.down = true;
                e.key.windowID = SDL_GetWindowID(window->sdl());
                SDL_PushEvent(&e);
            }
        }
        if (!settings.vsync) std::this_thread::sleep_for(std::chrono::milliseconds(4));  // unpaced otherwise: this is a preview
    }
    renderer->flush();
    std::printf("qilin_menu_preview: closed\n");
    return 0;
}
