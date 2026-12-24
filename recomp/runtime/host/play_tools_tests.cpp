// Tests for what a player may ask of the scene they are in (play_tools.cpp):
// the photo camera, the scene's clock and its file, and when a scene may be
// started again, on made-up memory. No game files.
#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <initializer_list>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "../../tests/temp_folder.hpp"
#include "bonus_books.hpp"
#include "clock.hpp"
#include "fast_hold.hpp"
#include "file_store.hpp"
#include "goals.hpp"
#include "host.hpp"
#include "input.hpp"
#include "medal_reach.hpp"
#include "path.hpp"
#include "photo_camera.hpp"
#include "room_cells.hpp"
#include "room_path.hpp"
#include "run_clock.hpp"
#include "scene_clock.hpp"
#include "settings.hpp"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#undef near
#undef far
#endif

using namespace qilin;

namespace {
int failures = 0;
#define CHECK(cond)                                                                      \
    do {                                                                                 \
        if (!(cond)) {                                                                   \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                  \
        }                                                                                \
    } while (0)

bool near(float a, float b, float by = 1e-3f) { return std::fabs(a - b) < by; }

// ---- The photo camera

void photo_camera() {
    using Pose = PhotoCamera::Pose;
    const auto pad = [](std::initializer_list<std::pair<int, int>> thumbs) {
        platform::PadState s;
        for (const auto& [k, v] : thumbs) s.thumbs[k] = int16_t(v);
        return s;
    };
    const Pose own{{0, 20, 50}, {0, 0, 0, 1}, 30};
    PhotoCamera view;
    view.start(own, {0, 0, 0}, 20);
    CHECK(view.pose() == own && !view.moved());
    view.move({}, 1);
    view.move(pad({{0, 3000}}), 1);  // a stick that rests off the middle
    CHECK(view.pose() == own);
    // Ahead is -z, right x; turned to the right, ahead is x.
    view.move(pad({{1, 32767}}), 0.5f);
    CHECK(near(view.pose().at[2], 50 - PhotoCamera::kMove / 2) && near(view.pose().at[0], 0) && view.pose().at[1] == 20);
    view.start_over();
    CHECK(view.pose() == own);
    view.move(pad({{2, 32767}}), 1.5707963f / PhotoCamera::kLook);
    CHECK(near(view.pose().turn[1], -std::sin(0.7853982f)) && near(view.pose().turn[3], std::cos(0.7853982f)) && near(view.pose().at[2], 50));
    view.move(pad({{1, 32767}}), 0.5f);
    CHECK(near(view.pose().at[0], PhotoCamera::kMove / 2, 0.01f) && near(view.pose().at[2], 50, 0.01f));
    // The same way whatever the frame rate.
    const auto after = [&](int frames) {
        PhotoCamera v;
        v.start(own, {0, 0, 0}, 20);
        platform::PadState s = pad({{0, 20000}, {1, -9000}});
        s.analog[platform::kPadBlack] = 255;
        for (int k = 0; k < frames; ++k) v.move(s, 0.5f / float(frames));
        return v.pose();
    };
    const Pose slow = after(15), fast = after(120);
    for (size_t k = 0; k < 3; ++k) CHECK(near(slow.at[k], fast.at[k], 0.01f));
    CHECK(near(slow.focal, fast.focal, 0.01f) && slow.focal > own.focal);
    // Within its ball and over the floor, and the zoom and the look up within theirs.
    platform::PadState all = pad({{0, 32767}, {1, 32767}, {3, 32767}});
    all.analog[platform::kPadLeftTrigger] = 255, all.analog[platform::kPadWhite] = 255;
    view.start_over();
    for (int k = 0; k < 600; ++k) view.move(all, 1 / 30.0f);
    const Pose end = view.pose();
    CHECK(end.at[1] >= PhotoCamera::kOffFloor && near(end.focal, own.focal * PhotoCamera::kFocalLeast));
    CHECK(std::hypot(end.at[0], end.at[1], end.at[2]) <= view.reach() + PhotoCamera::kOffFloor);
    CHECK(end.turn[0] > 0 && end.turn[0] < std::sin(0.75f));
    // A camera that leans, looks down and round keeps its turn when it is only moved.
    float t[4] = {-0.2f, 0.5f, 0.15f, 0.8f}, length = 0;
    for (const float v : t) length += v * v;
    for (float& v : t) v /= std::sqrt(length);
    const Pose odd{{10, 30, -40}, {t[0], t[1], t[2], t[3]}, 24};
    view.start(odd, {0, 0, 0}, 20);
    platform::PadState up;
    up.analog[platform::kPadRightTrigger] = 255;
    view.move(up, 0.1f);
    float same = 0;
    for (size_t k = 0; k < 4; ++k) same += view.pose().turn[k] * t[k];
    CHECK(near(std::fabs(same), 1, 1e-4f) && view.pose().at[1] > 30 && view.pose().focal == 24);
    // A camera far off is not pulled in as it is first moved.
    view.start({{0, 0, 300}, {0, 0, 0, 1}, 1}, {0, 0, 0}, 20);
    view.move(pad({{0, 32767}}), 0.01f);
    CHECK(view.pose().at[2] > 299);
    // One with its lens's own focal length (-1) is zoomed from that one's.
    const Pose lens{{0, 20, 50}, {0, 0, 0, 1}, -1};
    view.start(lens, {0, 0, 0}, 20);
    CHECK(view.pose() == lens);
    view.move(up, 0.1f);
    CHECK(view.pose().focal == 20);
    platform::PadState closer;
    closer.analog[platform::kPadBlack] = 255;
    view.move(closer, 0.5f);
    CHECK(view.pose().focal > 25 && view.pose().focal < 30);
}

// ---- The clock

const std::vector<std::string> kStory = {
    "ghoulies_chapter1_scene6_1playcam", "ghoulies_chapter1_scene7_1playcam", "ghoulies_chapter1_scene7_2book",
    "ghoulies_chapter1_scene7_3playcam", "ghoulies_chapter1_scene8_1playcam", "ghoulies_chapter1_scene11_3viewcam"};

void scene_clock() {
    CHECK(story_scene("ghoulies_chapter2a_scene10_1playcam") == "chapter2a_scene10" && story_scene("ghoulies_challenges_discodivas").empty());
    CHECK(played_part(kStory[0]) && !played_part(kStory[2]) && !played_part(kStory[5]) && !played_part("ghoulies_gameselect_gameselect"));
    CHECK(clock_words(0) == "0:00.0" && clock_words(83456) == "1:23.4" && clock_words(3600000) == "60:00.0");
    SceneClock t;
    const auto play_on = [&](const std::string& script, int frames, bool finish) {
        std::optional<SceneClock::Finished> done;
        for (int k = 0; k < frames; ++k) CHECK(!t.frame(script, kStory, 0.1, false));
        if (finish) {
            done = t.frame(script, kStory, 0, true);
            CHECK(!t.frame(script, kStory, 0.1, true));
        }
        return done;
    };
    const auto play = [&](const std::string& script, int frames, bool finish) {
        t.frame("", kStory, 0, false);
        return play_on(script, frames, finish);
    };
    auto done = play(kStory[0], 20, true);
    CHECK(done && done->scene == "chapter1_scene6" && done->ms == 2000 && !done->helped);
    // Two parts with a page of the book between them; the second one beaten once.
    CHECK(!play(kStory[1], 10, true));
    CHECK(!play(kStory[2], 50, false) && !t.running());
    CHECK(!play(kStory[3], 30, false) && t.running() && t.whole() && t.ms() == 4000);
    done = play(kStory[3], 5, true);
    CHECK(done && done->scene == "chapter1_scene7" && done->ms == 1500);
    // Left for the menus in the first part and begun again; then the second part by itself.
    CHECK(!play(kStory[4], 40, false) && !play("ghoulies_gameselect_gameselect", 9, false));
    done = play(kStory[4], 7, true);
    CHECK(done && done->ms == 700);
    CHECK(!play(kStory[3], 5, true) && !t.whole());
    CHECK(!play(kStory[3], 5, true));
    // The scene played again from its start after that.
    CHECK(!play(kStory[1], 3, true) && t.whole());
    done = play(kStory[3], 4, true);
    CHECK(done && done->ms == 700);
    // Turned on in the middle of a scene's only part: no time to keep, until it is loaded again.
    t.frame("", kStory, 0, false), t.missed("");
    CHECK(!play_on(kStory[0], 5, true) && !t.whole());
    t.frame(kStory[0], kStory, 0, false), t.missed(kStory[0]);
    CHECK(!play_on(kStory[0], 5, false) && !t.whole());
    done = play(kStory[0], 6, true);
    CHECK(done && done->ms == 600);
    // Off for a while in a part, and on again in it.
    CHECK(!play(kStory[0], 5, false) && t.whole());
    t.missed(kStory[0]);
    CHECK(!play_on(kStory[0], 5, true) && !t.whole());
    // Off and on while the next part loads, or on the page before it: nothing was missed.
    CHECK(!play(kStory[1], 10, true) && !play(kStory[2], 5, false));
    t.missed("");
    CHECK(!play_on(kStory[2], 5, false));
    t.frame("", kStory, 0, false), t.missed("");
    done = play(kStory[3], 5, true);
    CHECK(done && done->ms == 1500);
    // The first part played again with the clock off: its time isn't the one of the play before.
    CHECK(!play(kStory[1], 10, true));
    t.missed(kStory[1]);
    CHECK(!play(kStory[3], 5, true) && !t.whole());
    // Off for a while in the last part, which is loaded again: its time goes on from the first's.
    CHECK(!play(kStory[1], 10, true) && !play(kStory[3], 5, false));
    t.missed(kStory[3]);
    done = play(kStory[3], 5, true);
    CHECK(done && done->ms == 1500);
    // With help in a part: that of a try that was lost isn't the scene's, the first part's is.
    const auto helped = [&](const std::string& script) { t.frame("", kStory, 0, false), t.frame(script, kStory, 0.1, false, true); };
    helped(kStory[0]), done = play(kStory[0], 5, true);
    CHECK(done && !done->helped);
    helped(kStory[1]);
    CHECK(!play_on(kStory[1], 5, true));
    done = play(kStory[3], 5, true);
    CHECK(done && done->helped);
    helped(kStory[0]), done = play_on(kStory[0], 5, true);
    CHECK(done && done->helped);
    CHECK(SceneTime(5).better_than(0) && SceneTime(9).better_than({5, true}) && !SceneTime(1, true).better_than(5) && SceneTime(4, true).better_than({5, true}) && !SceneTime(5).better_than(5));
    // One that the story's list doesn't have.
    CHECK(!play("ghoulies_chapter9_scene1_1playcam", 5, true) && !t.whole());
}

void times_file() {
    const SceneTimes times = {{"chapter1_scene2", 5000}, {"chapter1_scene10", {83456, true}}, {"chapter2a_scene1", 1}};
    CHECK(read_scene_times(scene_times_text(times)) == times);
    const SceneTimes odd = read_scene_times("# words\r\nchapter1_scene2 = 5000\r\nchapter1_scene3 = -4\nscene = 7\nchapter1_scene4 = 0\nchapter1_scene5 = 12x\n"
                                            "chapter1_scene6 = 99999999999\nchapter1_scene7_1 = 5\nchapter1_scene8=5");
    CHECK(odd.size() == 1 && odd.at("chapter1_scene2") == 5000);
    const auto list = in_story_order(times);
    CHECK(list.size() == 3 && list[0].first == "chapter1_scene2" && list[1].first == "chapter1_scene10" && list[2].first == "chapter2a_scene1");
    const auto [chapter, scene] = chapter_and_scene("chapter2a_scene10");
    CHECK(chapter == "2a" && scene == "10" && chapter_and_scene("x").first.empty());
}

// ---- In the game

constexpr uint32_t kRam = 0x560000, kActor = 0x20000, kBody = 0x22000, kView = 0x23000, kSave = 0x24000, kList = 0x25000;
std::unique_ptr<uint8_t[]> g_ram;
rt::Context g_c{};
platform::Settings g_s;
std::vector<uint32_t> g_called;
uint32_t g_eax = 0;  // the first one's
uint32_t g_first = 0;  // the first byte of what was seen, as it is put in the save

rt::Mem mem() { return {g_c.mem, g_c.mem_size}; }
uint32_t word(uint32_t a) { return rt::ld32(mem(), a, 0); }
void set(uint32_t a, uint32_t v) { rt::st32(mem(), a, v, 0); }
float get(uint32_t a) { return std::bit_cast<float>(word(a)); }
void put(uint32_t a, float v) { set(a, std::bit_cast<uint32_t>(v)); }
void write(uint32_t a, const std::string& text) {
    for (size_t k = 0; k <= text.size(); ++k) rt::st8(mem(), a + uint32_t(k), uint8_t(text.c_str()[k]), 0);
}

// Cooper walks about in a room of the story.
void walking(const std::string& script = kStory[0]) {
    std::fill_n(g_ram.get(), kRam, uint8_t(0));
    g_c.esp = 0x8000;
    write(0x510E58, "aid_script_" + script);
    set(0x510F5C, 1), rt::st8(mem(), 0x30F144, 1, 0), set(0x5493E0, 1), set(0x4E1C34, ~0u);
    set(0x511B40, kActor + 0x93C), set(kActor + 0x95C, kBody), rt::st16(mem(), kBody + 0x94, 50, 0), rt::st16(mem(), kBody + 0x96, 100, 0);
    set(0x506C74, kSave), set(kSave + 8, kSave + 0x10);
    set(0x4E16A0, kView), put(kView + 0xC, 20), put(kView + 0x10, 50), put(kView + 0x20, 1), put(kView + 0x24, 30);
    set(0x50EA9C, 0x10);
    put(0x5096C0, 0.1f);
    for (size_t k = 0; k < kStory.size(); ++k) write(kList + 0x80 * uint32_t(k), "aid_script_" + kStory[k]);
    set(0x511B64, kList);
    g_called.clear();
}
// A frame, `ms` after the last.
host::PlayNow frame(host::PlayAsk ask = {}, int ms = 100) {
    host::clock::advance_to(host::clock::now() + std::chrono::milliseconds(ms));
    host::frame_shown();
    return host::play_frame(g_c, ask);
}
void press(const std::string& what) {  // from the next frame on, for four
    std::string why;
    CHECK(host::set_input_script(std::to_string(host::frames_shown() + 1) + ":" + what + "/4", &why));
}
constexpr host::PlayAsk kAgain{true, false, false}, kKey{false, true, false}, kPhoto{false, false, true};

void again() {
    walking();
    CHECK(!frame().said && g_called.empty());
    CHECK(!frame(kAgain).said && g_called == std::vector<uint32_t>{0x11EB30} && g_eax == 0x510E58 && word(0x430D0C) == 1 && g_c.esp == 0x8000);
    // The key: twice, within three seconds.
    walking();
    CHECK(frame(kKey).said && g_called.empty());
    CHECK(frame(kKey, 3500).said && g_called.empty());
    CHECK(!frame(kKey, 500).said && g_called.size() == 1);
    CHECK(frame(kKey, 500).said && g_called.size() == 1);  // (the next one is a first press again)
    frame({}, 4000);
    // A challenge, as its own menu does it; not the run of them all.
    walking("ghoulies_challenges_discodivas");
    CHECK(!frame(kAgain).said && (g_called == std::vector<uint32_t>{0x4A310, 0xF2780}) && word(0x430D0C) == 0);
    walking("ghoulies_challenges_discodivas");
    rt::st8(mem(), kSave + 0x10, 8, 0);
    CHECK(frame(kAgain).said && g_called.empty());
    walking("ghoulies_challenges_discodivas");
    set(0x50EA9C, 0x200000);
    CHECK(frame(kAgain).said && g_called.empty());
    // The moments at which nothing is done, for either.
    struct Moment {
        uint32_t address, value;
    };
    for (const Moment& at : {Moment{0x510F5C, 4}, {0x510ED8, 'a'}, {0x5493E0, 0}, {0x4E1C34, 3}, {0x4DE9AC, 1}, {0x510CE8, 1}, {0x50E768, 1}, {0x4EE1EC, 2},
                             {0x50E788, 1}, {0x50E78C, 1}, {0x4312DC, 0x3F800000}, {0x51248C, 1}, {kBody + 0x94, 100u << 16}, {0x511B40, 0}}) {
        walking();
        set(at.address, at.value);
        CHECK(frame(kAgain).said && frame(kKey).said && frame(kPhoto).said && !frame().photo && g_called.empty() && word(0x50EA9C) == 0x10);
    }
    for (const char* script : {"ghoulies_chapter1_scene0_1book", "ghoulies_gameselect_gameselect", "ghoulies_chapter1_scene2_1viewcam"}) {
        walking(script);
        CHECK(frame(kAgain).said && g_called.empty());
    }
    walking();
    set(0x50EA9C, 0x8000);
    CHECK(frame(kAgain).said && g_called.empty());
}

// The storybook skipped (story_skip.cpp): a message over the page is put away
// before its script is told as done, on the first page and on those after it.
void story_skipped() {
    const auto page = [](uint32_t message) {
        walking("ghoulies_chapter1_scene0_1book");
        write(0x510ED8, "aid_script_ghoulies_chapter1_scene0_1book");
        rt::st8(mem(), 0x510ED8, 0, 0);
        set(0x4EE1EC, message);
    };
    const auto look = [](bool a) {
        host::clock::advance_to(host::clock::now() + std::chrono::milliseconds(100));
        return host::story_skip_frame(g_c, a);
    };
    const std::vector<uint32_t> put_away{0x584D0};
    page(2);
    for (int k = 0; k < 3; ++k) look(true), look(false);
    CHECK(look(false) && g_called.empty() && !word(0x50E788));  // the prompt, and nothing done yet
    look(true);
    CHECK(host::story_skipping() && g_called == put_away && word(0x50E788) == 1 && g_c.esp == 0x8000);
    page(0), look(false);
    CHECK(g_called.empty() && word(0x50E788) == 1);
    page(1), look(false);
    CHECK(g_called == put_away && word(0x50E788) == 1 && g_c.esp == 0x8000);
    walking(), look(false);
    CHECK(!host::story_skipping() && g_called.empty() && !word(0x50E788));
}

// What of a scene started again goes into the save, and what of a challenge.
void again_and_the_save() {
    // The game's own loading makes the save: nothing is put in it here.
    walking();
    rt::st8(mem(), kSave + 0x10, 6, 0), rt::st16(mem(), 0x506C90, 'M', 0), set(0x506C84, 7), set(0x506C8C, 4);
    CHECK(!frame(kAgain).said && word(0x430D94) == 1 && word(0x430D0C) == 1 && g_c.esp == 0x8000 && g_called == std::vector<uint32_t>{0x11EB30});
    // A challenge that is over: its medal first.
    for (const uint32_t state : {4u, 5u}) {
        walking("ghoulies_challenges_discodivas");
        set(0x4E17C8, state);
        CHECK(frame(kAgain).said && g_called.empty());
    }
    walking("ghoulies_challenges_discodivas");
    set(0x4E17C8, 3);
    CHECK(!frame(kAgain).said && g_called.size() == 2 && word(0x430D94) == 0);
}

// A save that waits for its turn as the player quits.
void waiting_save() {
    constexpr uint32_t saves = 0x26000;
    walking();
    CHECK(!host::save_unfinished(mem()));  // (none made yet)
    set(0x5462E4, saves), put(saves + 0x14, 2.5f);
    CHECK(!host::save_unfinished(mem()) && get(saves + 0x14) == 2.5f);
    set(saves + 0x10, 1);
    CHECK(host::save_unfinished(mem()) && get(saves + 0x14) == 0);
    put(saves + 0x14, -0.02f);
    CHECK(host::save_unfinished(mem()) && get(saves + 0x14) == -0.02f);
}

// A call of the kernel's, as the game makes it.
uint32_t nt(const char* fn, std::initializer_list<uint32_t> args) {
    const uint32_t esp = g_c.esp;
    uint32_t at = g_c.esp = 0x7000;
    set(at, 0x5555);
    for (const uint32_t a : args) set(at += 4, a);
    rt::call_unlifted(g_c, host::kernel_addr(host::kernel_export(std::string_view(fn))->ordinal));
    g_c.esp = esp;
    return g_c.eax;
}

// What the medals unlock is saved as it is set, once, and not with the console's own frame rate.
void unlocked_by_medals(const std::filesystem::path& folder) {
    constexpr uint32_t seen = 0x26400, marks = seen + 0x10, state = 0x4E17C8;
    const auto over = [&](uint8_t before, uint8_t after, uint32_t last = 0, uint32_t counts = 0) {
        walking("ghoulies_challenges_discodivas");
        set(0x506C6C, seen), set(seen + 8, marks), rt::st16(mem(), 0x506C90, 'M', 0);
        set(state, 4), rt::st8(mem(), marks + 4, before, 0), rt::st8(mem(), marks, 0x81, 0), set(0x4E1A34, last), set(0x4E17CC, counts);
        frame();
        CHECK(g_called.empty());
        set(state, 5), rt::st8(mem(), marks + 4, after, 0);
        frame(), frame();
    };
    const std::vector<uint32_t> saved = {0xF3290, 0x10DA80};
    over(0, 0x30);
    CHECK(g_called == saved && g_c.esp == 0x8000);
    CHECK(g_first == 0x81 && rt::ld8(mem(), marks, 0) == 0x81);
    over(0x30, 0x70, 1);  // the last challenge: a mark of its own isn't to be saved
    CHECK(g_called == saved && g_first == 0x01 && rt::ld8(mem(), marks, 0) == 0x81);
    over(0x30, 0x30);
    CHECK(g_called.empty());
    // The run of every challenge is over: the save has it as not begun, once, with new marks or without.
    const std::vector<uint32_t> begun_anew = {0x10E800, 0x10E850, 0xF3290, 0x10DA80};
    over(0x30, 0x30, 1, 2);
    CHECK(g_called == begun_anew && g_c.esp == 0x8000);
    frame();
    CHECK(g_called == begun_anew);
    over(0x30, 0x70, 1, 2);
    CHECK(g_called == begun_anew);
    over(0, 0x01);  // (not one of theirs)
    CHECK(g_called.empty());
    // No save was chosen.
    walking("ghoulies_challenges_discodivas");
    set(0x506C6C, seen), set(seen + 8, marks), set(state, 5);
    frame();
    rt::st8(mem(), marks + 4, 0x10, 0);
    frame();
    CHECK(g_called.empty());
    g_s.frame_rate = platform::Settings::FrameRate::Original;
    over(0, 0x30);
    CHECK(g_called.empty());
    g_s = {};
    // The medal's own save is still being written: a quit waits for theirs too, and it is
    // made though the messages have been read meanwhile; not once another script is asked for.
    std::filesystem::create_directories(folder / "disc");
    std::filesystem::create_directories(folder / "hdd" / "partition1");
    host::register_kernel_io({folder / "disc", folder / "hdd"});
    const std::string name = "\\Device\\Harddisk0\\Partition1\\save.dat";
    for (const bool leaves : {false, true}) {
        walking("ghoulies_challenges_discodivas");
        set(0x506C6C, seen), set(seen + 8, marks), rt::st16(mem(), 0x506C90, 'M', 0), set(state, 4);
        frame();
        CHECK(!host::save_unfinished(mem()));
        write(0x26600, name);
        set(0x26700, uint32_t(name.size()) | uint32_t(name.size() + 1) << 16), set(0x26704, 0x26600), set(0x26714, 0x26700), set(0x26718, 0x40);
        CHECK(nt("NtCreateFile", {0x26720, 0xC0100000, 0x26710, 0x26730, 0, 0x80, 0, 5, 0x60}) == 0);
        set(state, 5), rt::st8(mem(), marks + 4, 0x20, 0);
        frame();
        CHECK(g_called.empty() && host::save_being_written());
        set(state, 6);
        frame();
        CHECK(nt("NtClose", {word(0x26720)}) == 0 && !host::save_being_written());
        CHECK(g_called.empty() && host::save_unfinished(mem()));
        if (leaves) rt::st8(mem(), 0x510ED8, 'a', 0);
        frame(), frame();
        CHECK(g_called == (leaves ? std::vector<uint32_t>{} : saved) && !host::save_unfinished(mem()));
    }
    host::finish_file_work();
}

void medals() {
    using M = MedalInReach;
    const auto is = [](const M& r, M::Kind kind, int medal, int has, int32_t at) { return r.kind == kind && r.medal == medal && r.has == has && r.at == at; };
    const std::array<int32_t, 4> more = {10, 20, 30, 40}, less = {40, 30, 20, 10};
    CHECK(is(medal_in_reach(more, 9, false), M::kAt, 0, -1, 10) && is(medal_in_reach(more, 10, false), M::kAt, 1, 0, 20));
    CHECK(is(medal_in_reach(more, 39, false), M::kAt, 3, 2, 40) && is(medal_in_reach(more, 40, false), M::kBest, 3, 3, 40));
    CHECK(is(medal_in_reach(more, 41, true), M::kUntil, 3, 3, 40) && is(medal_in_reach(more, 39, true), M::kUntil, 2, 2, 30));
    CHECK(medal_in_reach(more, 9, true).kind == M::kGone && medal_in_reach(less, 41, false).kind == M::kGone);
    CHECK(is(medal_in_reach(less, 10, false), M::kUntil, 3, 3, 10) && is(medal_in_reach(less, 11, false), M::kUntil, 2, 2, 20));
    CHECK(is(medal_in_reach(less, 41, true), M::kAt, 0, -1, 40));
    // In the game: each kind of count, as 0x4AE80 has it.
    constexpr uint32_t goals = 0x26000, first = 0x26020;
    const auto playing = [&](uint32_t kind) {
        walking("ghoulies_challenges_discodivas");
        set(0x4E17C8, 3), set(0x4E17CC, kind), set(0x4E17D8, goals), rt::st16(mem(), goals, 0x14, 0), set(goals + 4, first), set(goals + 8, first + 0x28);
        for (uint32_t k = 0; k < 4; ++k) set(0x4E17DC + 4 * k, 10 * (k + 1));
    };
    playing(1), set(0x505680, 25);
    CHECK(frame().medal.kind == M::kNone);  // (off)
    g_s.medal_in_reach = true;
    auto shown = frame().medal;
    CHECK(shown.kind == M::kAt && shown.medal == 2 && shown.has == 1 && shown.at == "30" && shown.value == "25");
    playing(0), set(0x5251FC, 4), set(0x525B84, 7);
    CHECK(frame().medal.value == "11");
    playing(3), set(0x54597C, 8);
    CHECK(frame().medal.value == "8");
    playing(4);
    shown = frame().medal;
    CHECK(shown.kind == M::kUntil && shown.medal == 3 && shown.at == "40" && shown.value == "50");
    playing(5), set(0x512C6C, 1), set(0x5149F8, 2), set(0x5138D0, 3), set(0x512F48, 30), set(first, 4), rt::st16(mem(), first + 8, 5, 0), set(0x512B78 + 20, 6);
    CHECK(frame().medal.value == "30");
    playing(6), set(0x5138D0, 30), set(0x512F48, 5), set(first + 0x14, 7), set(first + 0x20, 12);
    CHECK(frame().medal.value == "0");
    set(first + 0x24, 1);
    CHECK(frame().medal.value == "23");
    for (const uint32_t kind : {7u, 8u}) {
        playing(kind);
        CHECK(frame().medal.kind == M::kNone);
        set(first + 0x14, 16), put(first + 0x1C, 83.9f), set(0x4E17E8, 70);
        shown = frame().medal;
        CHECK(shown.kind == M::kBest && shown.medal == 3 && shown.value == "1:23");
        for (uint32_t k = 0; k < 4; ++k) set(0x4E17DC + 4 * k, 120 - 20 * k);  // the quicker the better
        shown = frame().medal;
        CHECK(shown.kind == M::kUntil && shown.medal == 1 && shown.has == 1 && shown.at == "1:40" && shown.value == "1:23");
    }
    playing(2);
    CHECK(frame().medal.kind == M::kNone);
    // Not over, before, in the run of them all, in the pause menu, or without medals.
    for (const auto& [address, value] : {std::pair{0x4E17C8u, 4u}, {0x4E17C8u, 2u}, {0x50EA9Cu, 0x200000u}, {0x510CE8u, 1u}, {0x4E1C34u, 3u}, {0x510F5Cu, 4u}, {kSave + 0x10, 8u}, {0x4E17E8u, 10u}}) {
        playing(1);
        set(address, value);
        CHECK(frame().medal.kind == M::kNone);
    }
    g_s.medal_in_reach = false;
}

void photo() {
    std::string why;
    CHECK(host::set_input_script("4000000000:back", &why));
    walking();
    const std::vector<uint8_t> before(g_ram.get() + kView, g_ram.get() + kView + 0x100);
    const auto as_before = [&] { return std::equal(before.begin(), before.end(), g_ram.get() + kView) && word(0x50EA9C) == 0x10; };
    // Two texts over the picture: a list of pointers, each with the flags with which it isn't drawn.
    set(0x5043CC, 0x26000), set(0x26000, 4), set(0x26004, 0x26010), set(0x26008, 0x26018), set(0x26010, 0x26100), set(0x26014, 0x26200);
    set(0x2610C, 1), set(0x2620C, 0x40040);
    auto now = frame(kPhoto);
    CHECK(word(0x2610C) == 0x40001 && word(0x2620C) == 0x40040);
    CHECK(now.photo && now.words && !now.said && word(0x50EA9C) == 0x40010 && std::equal(before.begin(), before.end(), g_ram.get() + kView));
    // The HUD isn't drawn, nor the ghouls' marks; everything else sees the bit clear (it hides the player too).
    CHECK(host::comfort_begin(g_c, 0x132290) && word(0x50EA9C) == 0x40014 && host::comfort_end(g_c, 0x132290) && word(0x50EA9C) == 0x40010);
    press("lu");
    for (int k = 0; k < 5; ++k) frame();
    CHECK(near(get(kView + 0x10), 50 - 0.4f * PhotoCamera::kMove, 0.05f));
    press("y");
    frame();
    CHECK(get(kView + 0x10) == 50);
    press("rr+x");
    now = frame();
    CHECK(!now.words && now.photo && !frame().words && get(kView + 0x18) < 0);
    for (int k = 0; k < 4; ++k) frame();
    press("a");
    int pictures = 0;
    for (int k = 0; k < 6; ++k) pictures += frame().take_picture;
    CHECK(pictures == 1);
    CHECK(frame(kAgain).said && g_called.empty());
    press("b");
    now = frame();
    CHECK(!now.photo && as_before() && word(0x2610C) == 1 && word(0x2620C) == 0x40040);
    CHECK(host::comfort_begin(g_c, 0x132290) && word(0x50EA9C) == 0x10 && host::comfort_end(g_c, 0x132290));
    // A camera whose turn is three angles (up, round, leaning).
    walking();
    set(kView + 0x54, 0x100), put(kView + 0x14, -0.3f), put(kView + 0x18, 2.5f), put(kView + 0x1C, 0.05f), set(kView + 0x20, 0x7FC00001);
    const auto angles_are = [](float up, float round, float lean) {
        return near(get(kView + 0x14), up) && near(get(kView + 0x18), round) && near(get(kView + 0x1C), lean) && word(kView + 0x20) == 0x7FC00001;
    };
    CHECK(frame(kPhoto).photo);
    press("lu");
    for (int k = 0; k < 5; ++k) frame();
    CHECK(get(kView + 0x10) > 50 && angles_are(-0.3f, 2.5f, 0.05f));  // (it looks towards +z: ahead is there)
    press("rr");
    for (int k = 0; k < 5; ++k) frame();
    CHECK(angles_are(-0.3f, 2.5f - 0.4f * PhotoCamera::kLook, 0.05f));
    CHECK(!frame(kPhoto).photo && get(kView + 0x18) == 2.5f && get(kView + 0x10) == 50);
    walking();
    // Flags that were set already stay; F8 ends it too, and so does the script's end.
    set(0x50EA9C, 0x14);
    CHECK(frame(kPhoto).photo && word(0x50EA9C) == 0x40014 && !frame(kPhoto).photo && word(0x50EA9C) == 0x14);
    set(0x50EA9C, 0x10);
    CHECK(frame(kPhoto).photo);
    set(0x510F5C, 4);
    CHECK(!frame().photo && as_before());
    walking();
    set(0x433BE8, 1);  // the health roulette
    CHECK(frame(kPhoto).said && word(0x50EA9C) == 0x10);
}

// A room of 10 by 10 cells of 4 units from (-20, -20), its floor at 0 and its
// ceiling at 30; the cells from x = 8 on are walls.
void room() {
    constexpr uint32_t grid = 0x27000, cells = 0x27100;
    set(0x50E240, grid), set(0x50E250, 1), set(0x50E264, uint32_t(-20)), set(0x50E26C, uint32_t(-20));
    set(grid, 10), set(grid + 4, 10), set(grid + 8, 4), set(grid + 0x10, cells);
    for (uint32_t k = 0; k < 100; ++k) {
        rt::st16(mem(), cells + 0x12 * k + 0xE, 30, 0);
        rt::st8(mem(), cells + 0x12 * k + 7, k % 10 < 7 ? 4 : 0, 0);
    }
}

void walls() {
    walking();
    CHECK(!host::RoomCells::open(mem(), {0, 10, 0}));  // no map
    room();
    const auto open = [](float x, float y, float z) { return host::RoomCells::open(mem(), {x, y, z}); };
    CHECK(open(0, 10, 0) && open(6, 10, 0) && !open(7, 10, 0) && !open(9, 10, 0) && open(-18, 10, -18) && !open(-19, 10, 0) && !open(0, 10, -21));
    CHECK(!open(0, 1, 0) && !open(0, 29, 0) && open(0, 28, 0));
    // The photo camera stops at the wall, and slides along it; the picture is drawn from there.
    put(kView + 0xC, 10), put(kView + 0x10, 0);
    CHECK(frame(kPhoto).photo);
    press("lr+lu");
    for (int k = 0; k < 4; ++k) frame();
    CHECK(get(kView + 8) > 5 && get(kView + 8) <= 6.5f && get(kView + 0x10) < -10);
    CHECK(!frame(kPhoto).photo);
    // One that stands outside, as the game's own can, comes in, and is held then.
    walking(), room();
    put(kView + 0xC, 10), put(kView + 0x10, 40);
    CHECK(frame(kPhoto).photo);
    press("lu");
    for (int k = 0; k < 4; ++k) frame();
    CHECK(get(kView + 0x10) < 25 && get(kView + 0x10) > 18);
    for (int turn = 0; turn < 3; ++turn) {
        press("lu");
        for (int k = 0; k < 5; ++k) frame();
    }
    CHECK(get(kView + 0x10) < -17 && get(kView + 0x10) >= -18.5f);
    CHECK(!frame(kPhoto).photo);
}

// Photo mode, a moment on: the game's own frame gets everything as it was.
void moments() {
    walking();
    put(0x5096C0, 1.0f / 60);
    set(0x5043CC, 0x26000), set(0x26000, 4), set(0x26004, 0x26010), set(0x26008, 0x26014), set(0x26010, 0x26100), set(0x2610C, 1);
    CHECK(frame(kPhoto, 16).photo);
    press("lu");
    frame({}, 16), frame({}, 16);
    const float moved = get(kView + 0x10);
    CHECK(moved < 50);
    press("y");  // (nothing held but this)
    for (int k = 0; k < 5; ++k) frame({}, 16);
    CHECK(get(kView + 0x10) == 50);
    press("lu");
    for (int k = 0; k < 5; ++k) frame({}, 16);
    const float there = get(kView + 0x10);
    press("right");
    int updates = 0;
    for (int k = 0; k < 8; ++k) {
        frame({}, 16);
        if (word(0x50EA9C) & 0x40000) continue;
        ++updates;
        CHECK(get(kView + 0x10) == 50.0f + float(updates - 1) && word(0x2610C) == 1);
        put(kView + 0x10, 50.0f + float(updates));  // the game's update: its camera and the player go on
        put(kActor + 0x10, float(updates));
        host::photo_moment_done(mem());
        CHECK(word(0x50EA9C) == 0x40010 && word(0x2610C) == 0x40001 && near(get(kView + 0x10), there + float(updates), 0.01f));
    }
    CHECK(updates == 2);  // two frames of 1/60 s
    CHECK(!frame(kPhoto, 16).photo && word(0x50EA9C) == 0x10 && get(kView + 0x10) == 52 && word(0x2610C) == 1);
    // A message comes up in that moment: the game's own again, and said.
    walking();
    CHECK(frame(kPhoto).photo);
    press("y");
    frame();
    press("right");
    frame();
    CHECK(!(word(0x50EA9C) & 0x40000));
    set(0x4EE1EC, 1);
    host::photo_moment_done(mem());
    const auto now = frame();
    CHECK(!now.photo && now.said && word(0x50EA9C) == 0x10);
    host::photo_moment_done(mem());
    CHECK(word(0x50EA9C) == 0x10);
    // Its end is asked for before the game got to that frame.
    walking();
    CHECK(frame(kPhoto).photo);
    press("y");
    frame();
    press("right");
    frame();
    CHECK(!frame(kPhoto).photo && word(0x50EA9C) == 0x10 && get(kView + 0x10) == 50);
}

// Start held in a room's cutscene (fast_hold.hpp), looked at `hz` times a second.
void fast_hold() {
    for (const int hz : {30, 60, 144}) {
        host::FastHold h;
        host::FastHold::Time at{std::chrono::seconds(5)};
        uint64_t frame = 100;
        bool given = false;
        const auto look = [&](bool held, bool scene, int ms) {  // how many looks the game saw it down in
            int down = 0;
            for (const auto end = at + std::chrono::milliseconds(ms); at < end; at += std::chrono::microseconds(1000000 / hz)) down += given = h.look(at, ++frame, held, scene);
            return down;
        };
        // In play: the game's own, held as long as one likes.
        CHECK(look(true, false, 1000) >= hz - 1 && given && !h.wanted(frame) && look(false, false, 100) == 0);
        // In a scene: kept, then fast until it is let go, and the game never hears of it.
        CHECK(look(true, true, 300) == 0 && !h.wanted(frame) && look(true, true, 200) == 0 && h.wanted(frame));
        CHECK(!h.wanted(frame + 3));  // (a controller that isn't read any more)
        CHECK(look(true, false, 500) == 0 && look(true, true, 100) == 0 && h.wanted(frame));  // the scene over, and another
        CHECK(look(false, true, 200) == 0 && !h.wanted(frame));
        // A short press: handed on as it is let go, once.
        CHECK(look(true, true, 200) == 0 && look(false, true, 500) == int(host::FastHold::kPassedOn) && !h.wanted(frame));
        // One begun before the scene is the game's until it counts.
        CHECK(look(true, false, 200) > 0 && look(true, true, 100) > 0 && !h.wanted(frame));
        CHECK(look(true, true, 300) >= 0 && !given && h.wanted(frame) && look(false, false, 300) == 0);
        // Held past the scene's end before it was long enough: swallowed, not a late pause menu.
        CHECK(look(true, true, 200) == 0 && look(true, false, 500) == 0 && !h.wanted(frame) && look(false, false, 300) == 0);
    }
}

// ... and what counts as such a scene (fast_scene.cpp).
void fast_scenes() {
    const auto scene = [] {
        walking();
        set(0x51248C, 1), set(0x4E1C34, 0);
    };
    const auto poll = [](bool held, int frames) {  // whether the game found it down
        bool down = false;
        for (int k = 0; k < frames; ++k) {
            host::clock::advance_to(host::clock::now() + std::chrono::milliseconds(33));
            host::frame_shown();
            platform::PadState s;
            s.buttons = uint16_t(platform::kPadX | (held ? platform::kPadStart : 0));
            host::hold_for_fast(mem(), 0, s);
            down |= (s.buttons & platform::kPadStart) != 0;
            CHECK(s.buttons & platform::kPadX);
        }
        return down;
    };
    for (int k = 0; k < 4; ++k) host::frame_shown();
    scene();
    CHECK(host::cutscene_in_room(mem()));
    CHECK(poll(true, 20) && !host::fast_scene_frame(mem(), false) && !poll(false, 5));  // off: untouched
    g_s.fast_cutscenes = true;
    CHECK(!poll(true, 20) && host::fast_scene_frame(mem(), false) && host::fast_scene_on());
    CHECK(!host::fast_scene_frame(mem(), true) && host::fast_scene_frame(mem(), false));  // the settings menu
    set(0x4EE1EC, 2);
    CHECK(!host::fast_scene_frame(mem(), false) && !poll(true, 5));  // a message: at its own speed, and fast again after
    set(0x4EE1EC, 0);
    CHECK(!poll(true, 1) && host::fast_scene_frame(mem(), false));
    set(0x51248C, 0), set(0x4E1C34, ~0u);
    CHECK(!host::fast_scene_frame(mem(), false) && !poll(true, 40) && !poll(false, 5));  // over: no pause menu, held or let go
    CHECK(poll(true, 2) && !poll(false, 2));                                                // in play it is the game's
    scene();
    CHECK(!poll(true, 5) && poll(false, 3) && !poll(false, 5) && !host::fast_scene_frame(mem(), false));
    CHECK(!poll(true, 1));  // a tap, let go in a frame of half a second: the game's as well
    host::clock::advance_to(host::clock::now() + std::chrono::milliseconds(450));
    CHECK(poll(false, 3) && !poll(false, 5));
    for (const auto& [address, value] : {std::pair<uint32_t, uint32_t>{0x510F5C, 4}, {0x510ED8, 'a'}, {0x5493E0, 0}, {0x4DE9AC, 1}, {0x510CE8, 1}, {0x4EE1EC, 1},
                                         {0x50E788, 1}, {0x50E78C, 1}, {0x51248C, 3}}) {
        scene();
        set(address, value);
        CHECK(!host::cutscene_in_room(mem()));
    }
    scene();
    set(0x51248C, 0);  // a camera's way while the script's part is play
    CHECK(host::cutscene_in_room(mem()));
    host::fast_scene_buttons();
    CHECK(!host::cutscene_in_room(mem()));
    for (int k = 0; k < 4; ++k) host::frame_shown();
    CHECK(host::cutscene_in_room(mem()));
    walking();
    CHECK(!host::cutscene_in_room(mem()));
    g_s.fast_cutscenes = false;
    poll(false, 1);
    host::fast_scene_frame(mem(), false);
}

// Start twice to skip a cutscene: the second isn't the pause menu's.
void start_twice() {
    using FrameRate = platform::Settings::FrameRate;
    const auto start = [](bool held) {
        host::clock::advance_to(host::clock::now() + std::chrono::milliseconds(100));
        platform::PadState s;
        s.buttons = held ? platform::kPadStart : 0;
        host::hold_back_start(mem(), 0, s);
        return s.buttons != 0;
    };
    const auto cutscene = [](bool on) { set(0x4E1C34, on ? 3 : ~0u); };
    const FrameRate rate = std::exchange(g_s.frame_rate, FrameRate::Display);
    walking();
    CHECK(!start(false) && start(true) && !start(false));  // in play: the game's
    cutscene(true);
    CHECK(!start(false) && start(true));
    cutscene(false);
    CHECK(start(true) && !start(false) && !start(true));  // the skip's own press goes on; the second is kept,
    for (int k = 0; k < 8; ++k) CHECK(!start(true));      // ... held on to as well, until it's let go
    CHECK(!start(false) && start(true) && !start(false));
    // A cutscene that ends by itself, and the next one's skip.
    cutscene(true);
    for (int k = 0; k < 12; ++k) start(false);
    cutscene(false);
    CHECK(!start(false) && start(true) && !start(false));
    cutscene(true);
    CHECK(start(true));
    cutscene(false);
    CHECK(!start(false));
    cutscene(true);
    CHECK(start(true));
    cutscene(false);
    // With the console's frame rate, as on the console.
    g_s.frame_rate = FrameRate::Original;
    CHECK(!start(false) && start(true) && !start(false));
    g_s.frame_rate = rate;
}

// A that repeats while it is held is one press to the storybook, which three and one more skip.
void a_that_repeats() {
    const auto held = [](bool down, int after) {
        host::clock::advance_to(host::clock::now() + std::chrono::milliseconds(after));
        CHECK(host::set_input_script(down ? "0:a/1000000000" : "", nullptr));
        return host::a_held_anywhere();
    };
    CHECK(!held(false, 1000) && held(true, 50) && !held(false, 50));  // as it comes otherwise
    g_s.hold[platform::kCtlA] = platform::Hold::Repeat;
    for (int k = 0; k < 6; ++k) CHECK(held(true, 50) && held(false, 50));
    CHECK(!held(false, 100) && held(true, 50));  // let go, and pressed again
    for (int k = 0; k < 6; ++k) CHECK(held(false, 130) && held(true, 130));  // (in frames of 130 ms)
    CHECK(held(false, 130) && !held(false, 130) && held(true, 50));
    g_s.hold[platform::kCtlA] = platform::Hold::Normal;
    CHECK(!held(false, 0));
}

void fighting() {
    constexpr uint32_t mind = 0x28000, foe = 0x29000, foe_body = 0x2A000, lens = 0x2B000;
    const auto scene = [&] {
        walking();
        set(kActor + 0x958, mind), set(mind + 0xC, foe), set(foe + 0x95C, foe_body), rt::st16(mem(), foe + 0xCDC, 1, 0);
        rt::st16(mem(), foe_body + 0x94, 5, 0), rt::st16(mem(), foe_body + 0x96, 5, 0);
        set(0x511B38, foe + 0x934);
        put(foe + 8, 30), put(foe + 0x10, 0);           // to the world's +x
        set(0x5077A8, lens), put(lens + 0x68, 1);       // the picture's right is +x: ahead is -z
    };
    const auto stick = [](bool held = true, int16_t own = 0) {
        platform::PadState s;
        s.fight = held, s.thumbs[2] = own;
        host::fight_nearest(mem(), s);
        return std::pair<int, int>(s.thumbs[2], s.thumbs[3]);
    };
    const std::pair<int, int> none{0, 0}, right{32700, 0};
    scene();
    CHECK(stick(false) == none && stick() == right);
    CHECK(stick(true, -20000).first == -20000);  // the player's own push goes first
    put(foe + 8, 0), put(foe + 0x10, -30);
    CHECK(stick().second == 32700 && stick().first == 0);
    put(foe + 8, -30);  // as far left as ahead: neither axis short of the other in the game's dead zone
    CHECK(stick().first == -stick().second && stick().second > 20000);
    put(lens + 0x68, 0), put(lens + 0x70, 1);  // the camera a quarter round: ahead is +x
    put(foe + 8, 30), put(foe + 0x10, 0);
    CHECK(stick().second == 32700);
    set(0x5122D8, 1);  // "Reverse Controls!"
    CHECK(stick().second == -32700);
    // Beaten, gone, or a friend: the way Cooper faces, here +z.
    for (const int what : {0, 1, 2, 3}) {
        scene();
        if (what == 0) rt::st16(mem(), foe_body + 0x94, 0, 0);
        if (what == 1) set(0x511B38, 0);
        if (what == 2) rt::st16(mem(), foe + 0xCDC, 4, 0);
        if (what == 3) set(mind + 0xC, 0);
        stick(false);
        CHECK(stick().second == -32700 && std::abs(stick().first) < 10000);
        put(kActor + 0x18, 1.2f);  // (a blow turned him: it goes on where it began)
        CHECK(stick().second == -32700);
    }
    // Two controllers: the other one's, at rest, doesn't have the way he faces taken anew.
    scene();
    set(mind + 0xC, 0);
    stick(false), stick();
    put(kActor + 0x18, 1.2f);
    platform::PadState other;
    host::fight_nearest(mem(), other, 1);
    CHECK(stick().second == -32700 && other.thumbs[3] == 0);
    // Not in a cutscene, a message, the pause menu, nor while another holds him; but in the standstill of a hit.
    for (const auto& [address, value] : {std::pair{0x4E1C34u, 3u}, {0x4EE1ECu, 2u}, {0x510CE8u, 1u}, {0x50E768u, 1u}, {0x510F5Cu, 4u}, {0x5493E0u, 0u}}) {
        scene();
        set(address, value);
        CHECK(stick() == none);
    }
    scene();
    put(0x4312DC, 0.1f);
    CHECK(stick() == right);

    // Where the camera looks (fight_ahead): here -z, whatever Cooper looks at.
    scene();
    g_s.fight_ahead = true;
    const auto rate = std::exchange(g_s.frame_rate, platform::Settings::FrameRate::Display);
    set(foe + 0x124, 1);
    const std::pair<int, int> ahead{0, 32700};
    CHECK(stick() == ahead);
    put(foe + 8, 5), put(foe + 0x10, -10);  // 27 degrees off the middle, and near
    CHECK(stick().first > 9800 && stick().second > stick().first);
    set(foe + 0x124, 0);  // it lies in wait
    CHECK(stick() == ahead);
    set(foe + 0x124, 1), put(foe + 0x10, -40);
    CHECK(stick() == ahead);
    g_s.frame_rate = platform::Settings::FrameRate::Original;
    CHECK(stick() != ahead);
    g_s.frame_rate = rate, g_s.fight_ahead = false;

    // By himself (fight_auto): the one within reach that the room's rules let him hit, unless he walks away from it.
    constexpr uint32_t rules = 0x2C000;
    g_s.fight_auto = true;
    const auto near_by = [&](uint32_t rule = ~0u) {
        scene();
        put(foe + 8, 10), set(foe + 0x124, 1), rt::st16(mem(), foe + 6, 40, 0);
        if (rule == ~0u) return;
        rt::st16(mem(), rules, 0x20, 0), set(rules + 4, rules + 0x40), set(rules + 8, rules + 0x60);
        set(rules + 0x40, rule), rt::st16(mem(), rules + 0x58, 40, 0);
        set(0x5064E0, rules), set(0x5064D8, 3);
    };
    near_by();
    CHECK(stick(false) == right);
    platform::PadState away;
    away.thumbs[0] = -30000;
    host::fight_nearest(mem(), away);
    CHECK(away.thumbs[2] == 0);
    put(foe + 8, 14);  // too far
    CHECK(stick(false) == none);
    near_by(), set(foe + 0x124, 0);  // not to be seen
    CHECK(stick(false) == none);
    near_by(0);  // all are to be beaten
    CHECK(stick(false) == right);
    for (const uint32_t rule : {7u, 9u, 12u, 16u, 17u}) {  // not this kind, only with weapons, nothing broken, few attacks, none beaten
        near_by(rule);
        CHECK(stick(false) == none);
    }
    near_by(9), set(kBody + 0x48, 0x2D000);
    CHECK(stick(false) == right);
    near_by(10), set(kBody + 0x48, 0x2D000);  // bare hands only, with something in them
    CHECK(stick(false) == none);
    // Another kind beside the one that mustn't be beaten (rule 7): hit where the blow lands on it alone.
    constexpr uint32_t imp = 0x2E000, imp_body = 0x2F000;
    const auto beside = [&](float x, float z) {
        near_by(7);
        rt::st16(mem(), foe + 6, 41, 0), set(0x511B38, foe + 0x934), set(foe + 0x934 + 4, imp + 0x934), set(imp + 0x934 + 4, 0);
        rt::st16(mem(), imp + 6, 40, 0), rt::st16(mem(), imp + 0xCDC, 1, 0), set(imp + 0x124, 1), set(imp + 0x95C, imp_body);
        rt::st16(mem(), imp_body + 0x94, 5, 0), rt::st16(mem(), imp_body + 0x96, 5, 0), put(imp + 8, x), put(imp + 0xC, 0), put(imp + 0x10, z);
    };
    beside(-10, 0);
    CHECK(stick(false) == right);
    for (const auto& [x, z] : {std::pair{6.0f, 0.0f}, {14.0f, 3.0f}, {-2.0f, 0.0f}}) {
        beside(x, z);
        CHECK(stick(false) == none);
    }
    beside(35, 2);
    CHECK(stick(false) == right);
    set(kBody + 0x48, 0x2D000);  // (what he throws goes on)
    CHECK(stick(false) == none);
    set(kBody + 0x48, 0);
    // A challenge that allows so many blows (goal 11), or counts them (0).
    constexpr uint32_t contest = 0x2D800;
    for (const uint32_t what : {0u, 1u, 2u}) {
        near_by();
        rt::st16(mem(), contest, 0x14, 0), set(contest + 4, contest + 0x20), set(contest + 8, contest + 0x34), set(contest + 0x20, what == 1 ? 11 : 16), set(contest + 0x28, 0);
        set(0x4E17D8, contest), set(0x4E17C8, 3), set(0x4E17CC, what == 2 ? 0 : 5);
        CHECK(stick(false) == (what ? none : right));
    }
    set(0x4E17C8, 0), set(0x4E17D8, 0);
    g_s.fight_auto = false, near_by();
    CHECK(stick(false) == none);
}

// An event for haunted chairs in a room whose chairs are all broken.
void chairs_all_broken() {
    constexpr uint32_t rules = 0x2C000, rule = rules + 0x40, places = 0x2D000, thing = 0x2E000, ghoul = 0x2F000;
    const auto yard = [&](uint16_t who = 0x10) {
        walking("ghoulies_chapter3c_scene4_1playcam");
        put(0x5096C0, 0.5f);
        set(rules + 4, rule), set(rules + 8, rule + 0x88), set(rule, 2), rt::st16(mem(), rule + 0x18, who, 0), set(rule + 0x1C, 0);
        set(0x5064E0, rules), set(0x5064D8, 3);
        rt::st16(mem(), places, 8, 0), set(places + 4, places + 0x20), set(places + 8, places + 0x28);
        set(places + 0x20, 11), set(places + 0x24, thing), rt::st16(mem(), thing + 6, 0x20, 0);
        set(0x512B74, places), set(0x51056C, 0), set(0x511B48, 0), set(0x512B78 + 4 * who, 0);
    };
    const auto ends_after = [&] {
        for (int k = 1; k <= 8; ++k) {
            host::play_frame(g_c, {});
            if (word(rule + 0x1C)) return k;
        }
        return 0;
    };
    yard();
    CHECK(ends_after() == 4);
    yard(), rt::st16(mem(), thing + 6, 0x89, 0);  // a chair is left
    CHECK(ends_after() == 0);
    yard(), rt::st16(mem(), thing + 6, 0x89, 0), set(thing + 0x9A0, 1);  // its pieces are
    CHECK(ends_after() == 4);
    yard(0x15), rt::st16(mem(), thing + 6, 0x89, 0);  // for a television a chair is nothing
    CHECK(ends_after() == 4);
    yard(), set(0x51056C, 0x30000);  // one is on its way
    CHECK(ends_after() == 0);
    yard(), set(0x511B48, ghoul + 0x944), set(ghoul + 0x948, 0), rt::st16(mem(), ghoul + 6, 0x10, 0);  // and there
    CHECK(ends_after() == 0);
    yard(0x20);  // others come out of anything
    CHECK(ends_after() == 0);
    yard(), set(0x5064D8, 4);
    CHECK(ends_after() == 0);
    yard();
    const auto rate = std::exchange(g_s.frame_rate, platform::Settings::FrameRate::Original);
    CHECK(ends_after() == 0);
    g_s.frame_rate = rate;
    set(0x5064E0, 0), set(0x5064D8, 0), set(0x512B74, 0), set(0x51056C, 0), set(0x511B48, 0);
}

// The scene's bonus book: lying about, in a thing of the room, found.
void bonus_books() {
    CHECK(book_of("1", "1") == 0u && book_of("2a", "17") == 28u && book_of("5", "13") == kBooks - 1 && !book_of("2a", "18") && !book_of("6", "1") && !book_of("1", "0") && !book_of("1", ""));
    constexpr uint32_t save = 0x26000, bits = 0x26100, thing = 0x27000, other = 0x28000, markers = 0x2C000;
    walking("ghoulies_chapter2a_scene3_1playcam");  // the 15th book
    CHECK(host::bonus_books(mem()).empty() && !host::missing_book(mem()));
    set(0x506C54, save), set(save + 4, 13), set(save + 8, bits), rt::st8(mem(), bits, 0xFF, 0);
    set(0x511AA4, thing + 0x900), set(thing + 0x904, other + 0x900);
    rt::st16(mem(), thing + 0x1FC, 7, 0), put(thing + 8, 5), put(thing + 0x10, -30);
    rt::st16(mem(), other + 0x1FC, 9, 0), put(other + 8, 20), put(other + 0x10, -40);
    CHECK(!host::missing_book(mem()));
    set(0x51108C, markers), set(markers, 2), set(markers + 4, 0x90);
    set(markers + 8, 0x20), rt::st16(mem(), markers + 0xE, 7, 0);
    set(markers + 0x28, 0x70), rt::st16(mem(), markers + 0x2E, 9, 0), write(markers + 0x28 + 0x2C, "aid_ghoulybox_powerups_bonusbooks_box");
    const auto at = host::missing_book(mem());
    CHECK(at && (*at)[0] == 20 && (*at)[2] == -40);
    // A ghoul has it: over him, wherever else a thing names one; not once he has let it out.
    constexpr uint32_t ghoul = 0x29000, gives = 0x2A000;
    const uint32_t others = word(0x511B38);
    set(0x511B38, ghoul + 0x934), set(ghoul + 0x938, 0), put(ghoul + 8, 33);
    set(ghoul + 0xB98, gives), set(gives + 8, gives + 0x20), rt::st16(mem(), gives + 0x20, 0x288, 0);
    set(gives + 0x24, gives + 0x40), set(gives + 0x28, gives + 0x40 + 2 * 0x288);
    write(gives + 0x40 + 0x204, "aid_objparams_ghoulies_powerup_energyboost_25");
    CHECK(host::missing_book(mem()).value_or(std::array<float, 3>{})[0] == 20);
    write(gives + 0x40 + 0x288 + 0x204, "aid_objparams_ghoulies_powerup_book_chap2a_scene3");
    CHECK(host::missing_book(mem()).value_or(std::array<float, 3>{})[0] == 33);
    set(ghoul + 0xB98, 0);
    CHECK(host::missing_book(mem()).value_or(std::array<float, 3>{})[0] == 20);
    set(ghoul + 0xB98, gives);
    rt::st16(mem(), thing + 6, 108, 0), set(thing + 0x940, 1);  // come out: it, not the thing
    CHECK(host::missing_book(mem()).value_or(std::array<float, 3>{})[0] == 5);
    set(0x511B38, others);
    constexpr uint32_t lens = 0x2B000;
    set(0x5077A8, lens), set(lens + 0x60, 640), set(lens + 0x64, 480), put(lens + 0x40, 0.75f), put(lens + 0x44, 480), put(lens + 0x68, 1), put(lens + 0x7C, 1), put(lens + 0x90, 1);
    host::book_frame(mem(), true);
    const auto mark = host::take_book_mark();
    CHECK(mark && !mark->outside && mark->x > 0.5f && !host::take_book_mark());
    host::book_frame(mem(), false);
    CHECK(!host::take_book_mark());
    auto list = host::bonus_books(mem());
    CHECK(list.size() == 9 && list[0].found() == 8 && list[0].missing == std::vector<uint32_t>({9, 10, 11, 12}) && list[1].missing.size() == 17);
    rt::st8(mem(), bits + 1, 1 << 6, 0);
    list = host::bonus_books(mem());
    CHECK(!host::missing_book(mem()) && list[1].found() == 1 && list[1].missing[2] == 4);
    write(0x510E58, "aid_script_ghoulies_challenges_discodivas");
    rt::st8(mem(), bits + 1, 0, 0);
    CHECK(!host::missing_book(mem()));
}

void clock_in_play(const std::filesystem::path& folder) {
    g_s.scene_clock = true;
    const auto finish = [](int frames) {
        walking();
        set(0x510F5C, 4), frame(), set(0x510F5C, 1);
        host::PlayNow now;
        for (int k = 0; k < frames; ++k) now = frame();
        set(0x4EE1EC, 2);  // under a message it stands
        const std::string at = now.clock;
        CHECK(frame().clock == at && !at.empty());
        set(0x4EE1EC, 0), set(0x50E78C, 1);
        if (frames == 20) write(0x510ED8, "aid_script_" + kStory[1]);  // the next one is asked for at once, or after a second
        return frame();
    };
#if defined(_WIN32)
    // A file held by another program as it is first needed isn't written over by the times of this start.
    CHECK(platform::atomic_write(folder / "scene_times.txt", "chapter1_scene6 = 7\n"));
    const HANDLE held = CreateFileW((folder / "scene_times.txt").c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(held != INVALID_HANDLE_VALUE && host::best_scene_times().empty());
    CloseHandle(held);
    std::string whole;
    CHECK(finish(20).said && platform::read_file(folder / "scene_times.txt", whole) && whole == "chapter1_scene6 = 7\n");
    CHECK(host::forget_scene_times());
#endif
    auto now = finish(20);
    CHECK(now.said && now.values[0] == "0:02.0" && host::best_scene_times().size() == 1);
    now = finish(30);
    CHECK(now.said && now.values[1] == "0:02.0" && now.best == "0:02.0" && host::best_scene_times()[0].second == 2000);
    now = finish(10);
    CHECK(now.values[0] == "0:01.0" && now.values[1] == "0:02.0");
    std::string text;
    CHECK(platform::read_file(folder / "scene_times.txt", text) && read_scene_times(text) == (SceneTimes{{"chapter1_scene6", 1000}}));
    // A quicker one with help doesn't take the best one's place; one without takes that of one with.
    g_s.damage_dealt = 300;
    now = finish(5);
    CHECK(now.said && std::string_view(now.said).find("with help") != std::string_view::npos && host::best_scene_times()[0].second == 1000);
    CHECK(host::forget_scene_times());
    now = finish(5);
    CHECK((now.said && host::best_scene_times()[0].second == SceneTime(500, true)));
    g_s.damage_dealt = 100;
    now = finish(10);
    CHECK((now.said && std::string_view(now.said).find("without help") != std::string_view::npos && host::best_scene_times()[0].second == SceneTime(1000)));
    // The pause menu, for which the loader's state is 6: the time stands, and goes on from there.
    walking();
    set(0x510F5C, 4), frame(), set(0x510F5C, 1);
    for (int k = 0; k < 10; ++k) frame();
    set(0x510F5C, 6), set(0x510CE8, 1);
    for (int k = 0; k < 5; ++k) CHECK(frame().clock.empty());
    set(0x510CE8, 0), frame(), set(0x510F5C, 1);
    CHECK(frame().clock == "0:01.1");
    // Photo mode's standstill isn't counted, and shows no clock.
    walking();
    set(0x510F5C, 4), frame(), set(0x510F5C, 1), frame();
    CHECK(frame(kPhoto).clock.empty() && frame().clock.empty() && !frame(kPhoto).photo && frame().clock == "0:00.3");
    CHECK(host::forget_scene_times() && host::best_scene_times().empty() && !std::filesystem::exists(folder / "scene_times.txt"));
    CHECK(host::forget_scene_times());
    g_s.scene_clock = false;
    CHECK(frame().clock.empty());
    // On again in the same part: what went by isn't known. Nor is it a time as the scene ends.
    g_s.scene_clock = true;
    CHECK(frame().part_only && frame().part_only);
    set(0x50E78C, 1);
    CHECK(!frame().said && host::best_scene_times().empty());
    now = finish(20);
    CHECK(now.said && !now.part_only && now.values[0] == "0:02.0");
    CHECK(host::forget_scene_times());
    // Over in a moment that photo mode let pass: its time is said, not photo mode's end.
    walking();
    set(0x510F5C, 4), frame(), set(0x510F5C, 1);
    for (int k = 0; k < 5; ++k) frame();
    CHECK(frame(kPhoto).photo);
    frame();
    press("right");
    for (int k = 0; k < 3 && word(0x50EA9C) & 0x40000; ++k) frame();
    set(0x50E78C, 1);
    now = frame();
    CHECK(!now.photo && now.said && now.values.size() == 2 && now.values[0] == "0:00.5" && std::string_view(now.said).starts_with("This scene") && host::best_scene_times().size() == 1);
    CHECK(host::forget_scene_times());
    g_s.scene_clock = false;
}

// ---- Goals

bool same_goals(const GoalsKept& a, const GoalsKept& b) {
    return a.reached == b.reached && a.counts == b.counts && a.things == b.things && a.unknown == b.unknown && a.version == b.version;
}

void goals_file() {
    GoalsKept kept;
    kept.reached = {{"chapter1", 0}, {"brush", 1766570000}}, kept.counts = {{"ghouls", 41}, {"imps", 7}}, kept.things = {137, 219};
    const std::string text = goals_text(kept);
    const auto again = read_goals(text);
    CHECK(again && same_goals(*again, kept) && goals_text(*again) == text);
    // A newer version's lines stay, whatever else it is; so does what can't be read.
    const auto newer = read_goals("version = 7\r\nreached.sings = 5\nsong.3 = la la\ncount.ghouls = many\nthing.999 = 1\ncount.ghouls = 5\ncount.ghouls = 3\nreached.story = -1\n");
    CHECK(newer && newer->version == 7 && newer->reached.at("sings") == 5 && newer->value("ghouls") == 5 && newer->things.empty() && newer->reached.size() == 1);
    CHECK(newer && newer->unknown == (std::vector<std::string>{"song.3 = la la", "count.ghouls = many", "thing.999 = 1", "reached.story = -1"}));
    CHECK(newer && same_goals(*read_goals(goals_text(*newer)), *newer));
    CHECK(!read_goals("") && !read_goals(std::string(300, '\0')) && !read_goals(text + '\0') && !read_goals("something else\n"));
    CHECK(read_goals(goals_text({})));
    // The list itself: each goal by its own name, and each thing counted by something that is.
    for (const Goal& a : kGoals) {
        CHECK(a.needs && std::ranges::count_if(kGoals, [&](const Goal& b) { return std::string_view(a.id) == b.id; }) == 1);
        CHECK(!std::string_view(a.id).contains(' ') && !std::string_view(a.id).contains('='));
    }
    CHECK(kGoals[0].group);
    kept.add("ghouls", UINT32_MAX);
    CHECK(kept.value("ghouls") == UINT32_MAX && !kept.most("imps", 7) && kept.most("imps", 8));
    CHECK(kept.value("furniture") == 1 && kept.value("brush") == 1 && kept.value("fish") == 0 && kept.value("weapons") == 2 && kept.value("kinds") == 1);
    CHECK(chapters_done("ghoulies_chapter1_scene3_1playcam") == 0 && chapters_done("ghoulies_chapter2c_scene3_2book") == 1 && chapters_done("ghoulies_chapter5_scene13_2playcam") == 4 &&
          chapters_done("ghoulies_chapter5_scene13_3book") == 5 && chapters_done("") == 0 && chapters_done("ghoulies_challenges_discodivas") == 0);
}

// What a room asks: a rule of each kind, its number as 0xD0F20 has it, and the order.
void rooms_rules() {
    constexpr uint32_t list = 0x2C000, first = list + 0x40, step = 0x88, counts = 0x512B78;
    const auto clear = [] { for (uint32_t a = counts; a < counts + 6 * 0x3A24; a += 4) set(a, 0); };
    clear();
    const auto asked = [&](std::vector<std::array<uint32_t, 3>> of) {
        rt::st16(mem(), list, step, 0), set(list + 4, first), set(list + 8, first + uint32_t(of.size()) * step);
        for (uint32_t k = 0; k < of.size(); ++k) set(first + k * step, of[k][0]), set(first + k * step + 0x18, of[k][1]), set(first + k * step + 0x1C, of[k][2]);
        set(0x5064E0, list);
        return host::room_rules(mem());
    };
    const auto seconds = [](float s) { return std::bit_cast<uint32_t>(s); };
    set(0x5064D8, 2), set(0x50653C, 0);
    CHECK(asked({{0, 0, 0}}).empty());  // (the signs still fly to their places)
    set(0x5064D8, 3);
    set(counts + 4 * 60, 3), set(counts + 4 * 52, 9);                                          // three zombies, nine skeletons
    using Rule = qilin::RoomRule;
    CHECK(asked({{3, 5, 60}, {18, 52, 8}, {2, 37, 0}}) == std::vector<Rule>({{3, 2, 60}, {18, 0, 52}, {2, -1, 37}}));
    CHECK(asked({{4, seconds(29.9f), 0}, {5, seconds(-0.1f), 0}, {6, 0, 0}, {1, 0, 0}}) == std::vector<Rule>({{5, 0, 0}, {1, -1, 0}, {4, 29, 0}}));  // what opens the doors first
    // Of any kind: whoever beat them, but not the player's own defeats; and the blows, Cooper's and Amber's.
    set(counts + 0xF4 * 4, 4), set(counts + 0xF4 * 60, 1), set(counts + 0xF4 * 60 + 4 * 4, 1), set(counts + 0xF4 * 23, 2);
    set(counts + 5 * 0x3A24 + 0xF4 * 4, 3), set(counts + 5 * 0x3A24 + 0xF4 * 14, 1);
    CHECK(asked({{14, 10, 0}, {16, 9, 0}, {16, 2, 0}}) == std::vector<Rule>({{14, 4, 0}, {16, 5, 0}, {16, 0, 0}}));
    set(0x50653C, 1);  // as good as won: nothing is forbidden any more
    CHECK(asked({{0, 0, 0}, {9, 0, 0}, {11, 0, 0}, {8, 60, 0}}) == std::vector<Rule>({{0, -1, 0}}));
    set(0x50653C, 0), set(0x5064E0, 0), set(0x5064D8, 0), clear();
    CHECK(host::room_rules(mem()).empty());
    CHECK(room_rule_words({8, -1, 0}) != room_rule_words({8, -1, 60}) && !room_rule_words({kRoomRuleKinds, 0, 0}));
}

void goal_rules() {
    GoalScenes scenes;
    GoalsKept kept;
    GoalLook now;
    const auto load = [&](const std::string& script) {
        now.script.clear(), now.over = false;
        scenes.frame(now, kStory, kept);
        now = {}, now.script = script, now.free = true, now.seconds = 1;
        scenes.frame(now, kStory, kept);
    };
    const auto step = [&](int frames = 1) { for (int k = 0; k < frames; ++k) scenes.frame(now, kStory, kept); };
    const auto over = [&] { now.over = true, step(3), now.over = false; };
    const auto beat = [&](uint32_t n, uint32_t kind = 60) { for (uint32_t k = 0; k < n; ++k) now.beaten[kind]++, step(11); };
    // A scene unhurt, with five beaten; not with four, nor hurt, nor with help at any time in it.
    load(kStory[0]), beat(5), over();
    CHECK(kept.value("unhurt") == 1 && kept.value("zombies") == 5 && kept.value("ghouls") == 5 && kept.value("bursts") == 0);
    load(kStory[0]), beat(4), over();
    load(kStory[0]), beat(5), now.hits_taken = 1, step(), over();
    load(kStory[0]), now.hurt = true, step(), now.hurt = false, beat(5), over();
    load(kStory[0]), now.help.fight = true, step(), now.help.fight = false, beat(5), over();
    load(kStory[0]), now.help.slow = true, beat(5), over();
    CHECK(kept.value("unhurt") == 1 && kept.value("quick") == 0);
    // Hurt, but begun again: the attempt that went well is the one that counts.
    load(kStory[0]), now.hits_taken = 3, step(), load(kStory[0]), beat(5), over();
    CHECK(kept.value("unhurt") == 2);
    // Over two parts, with a page between: hurt in the first is hurt; the second begun again isn't.
    load(kStory[1]), beat(3), over(), load(kStory[2]), load(kStory[3]), beat(2), over();
    CHECK(kept.value("unhurt") == 3);
    load(kStory[1]), beat(3), now.hits_taken = 1, step(), over(), load(kStory[2]), load(kStory[3]), beat(5), over();
    CHECK(kept.value("unhurt") == 3);
    load(kStory[1]), beat(3), over(), load(kStory[3]), now.hits_taken = 1, step(), load(kStory[3]), beat(2), over();
    CHECK(kept.value("unhurt") == 4);
    load(kStory[3]), beat(5), over();  // (entered in its middle: not the whole of it)
    CHECK(kept.value("unhurt") == 4);
    // Ten beaten in less than two minutes; five at once.
    load(kStory[0]), now.beaten[23] = 4, step(5), now.beaten[27] = 1, step();
    CHECK(kept.value("bursts") == 1 && kept.value("imps") == 5);
    now.beaten[52] = 5, step(), over();
    CHECK(kept.value("quick") == 1 && kept.value("bursts") == 2 && kept.value("kinds") == 3);
    load(kStory[0]), now.beaten[23] = 10, step(150), over();
    CHECK(kept.value("quick") == 1);
    // Whoever isn't a ghoul doesn't count; nor what was there as the goals were turned on.
    const uint32_t ghouls = kept.value("ghouls");
    now.script.clear(), scenes.forget();
    now = {}, now.script = kStory[0], now.beaten[60] = 30, now.broken = 9000, step(2), now.beaten[38] = 4, step();
    CHECK(kept.value("ghouls") == ghouls && kept.value("broken") == 0);
    // The Reaper there, and not only in a cutscene; three defeats.
    load(kStory[0]), now.free = false, now.reaper = true, step(), now.free = true, now.reaper = false, step(), over();
    CHECK(kept.value("reaper") == 0);
    load(kStory[0]), now.defeats = 2, now.reaper = true, step(), now.reaper = false, over();
    CHECK(kept.value("reaper") == 1 && kept.value("again") == 0);
    load(kStory[1]), load(kStory[0]), now.defeats = 3, step(), now.defeats = 0, over();
    CHECK(kept.value("again") == 1);
    // Things: in the hand, or thrown shortly before; what isn't one, or none, no.
    load(kStory[0]), now.held = 137, step(), now.held = 0, step(2), now.thing_hits = 1, step();
    CHECK(kept.things == std::set<uint32_t>{137});
    now.held = 219, step(), now.held = 0, step(5), now.thing_hits = 2, step(), now.held = 60, now.thing_hits = 3, step();
    CHECK(kept.things.size() == 1);
    // What is broken adds up over a scene's parts, but not over attempts; in all it does.
    load(kStory[1]), now.broken = 2000, step(), over(), load(kStory[3]), now.broken = 1000, step(), load(kStory[3]), now.broken = 1500, step();
    CHECK(kept.value("broken") == 3500 && kept.value("broken_all") == 4500);
    // Buttons: all right; a wrong one; help; too few; another scene at the same place.
    GoalButtons buttons;
    const auto run = [&](uint32_t pressed, float locked, bool helped) {
        buttons.look({1, 5, 0, 3, 0, false}), buttons.look({1, 6, 1, 3, locked, helped});
        const bool all = buttons.look({1, 8, pressed, 3, 0, false});
        return all && !buttons.look({1, 8, pressed, 3, 0, false});
    };
    CHECK(run(3, 0, false) && !run(3, 1, false) && !run(3, 0, true) && !run(2, 0, false) && run(3, 0, false));
    CHECK(!buttons.look({2, 8, 3, 3, 0, false}) && !buttons.look({1, 10, 3, 3, 0, false}));
}

// In the game's memory, with the file damaged and that of the last start beside it.
void goals_in_play(const std::filesystem::path& folder) {
    std::string why, text;
    CHECK(host::set_input_script("", &why));
    GoalsKept old;
    old.counts["ghouls"] = 98;
    CHECK(platform::atomic_write(folder / "goals.txt", std::string(64, '\0')) && platform::atomic_write(folder / "goals.txt.last", goals_text(old)));
    const auto look = [](bool room = true) {
        host::clock::advance_to(host::clock::now() + std::chrono::milliseconds(100));
        return host::goals_frame(mem(), room);
    };
    walking();
    CHECK(!look().name && !std::filesystem::exists(folder / "goals.txt.damaged"));  // off: nothing is even read
    g_s.goals = true;
    // A save with a chapter done, ten books and a gold medal: said together, once.
    constexpr uint32_t books = 0x26000, saves = 0x26200, list = 0x26220, entry = 0x26240, record = 0x26300;
    set(0x506C54, books), set(books + 4, 13), set(books + 8, books + 0x20), set(books + 0x20, 0x3FF);
    rt::st16(mem(), 0x506C90, 'M', 0), set(0x4E194C + 8, 5), set(0x4E194C + 12, 2);
    set(0x5462E4, saves), set(saves, list), rt::st16(mem(), list, 8, 0), set(list + 4, entry), set(list + 8, entry + 8), set(entry + 4, record);
    rt::st16(mem(), record + 2, 'M', 0), write(record + 0x102, "aid_script_ghoulies_chapter2a_scene1_1playcam");
    uint32_t known = 0;
    for (int k = 0; k < 90; ++k) {
        const auto said = look();
        CHECK(!said.name);
        if (said.known) CHECK(!std::exchange(known, said.known));
    }
    CHECK(known == 4);  // chapter 1, 10 books, a medal, a gold one
    CHECK(platform::read_file(folder / "goals.txt.damaged", text) && text == std::string(64, '\0'));
    // Two ghouls beaten with a toilet brush: the hundredth, and the brush, one after the other.
    constexpr uint32_t beaten = 0x52C274, brush = 0x27000;
    rt::st16(mem(), kActor + 6, 4, 0), set(kBody + 0x48, brush), rt::st16(mem(), brush + 6, 219, 0);
    look();
    set(beaten + 4 * 0xF4 + 4 * 60, 2), set(beaten + 3 * 0x3A24 + 4 * 0xF4, 5);
    CHECK(!look(false).name);  // (another line is being said)
    std::vector<std::string> names;
    for (int k = 0; k < 150; ++k)
        if (const char* name = look().name) names.emplace_back(name);
    CHECK(names == (std::vector<std::string>{"Unhygienic", "Ghoul grabber"}));
    CHECK(platform::read_file(folder / "goals.txt", text));
    const auto kept = read_goals(text);
    CHECK(kept && kept->reached.at("chapter1") == 0 && kept->reached.at("brush") > 0 && kept->reached.size() == 6 && kept->value("ghouls") == 100);
    const auto shown = host::goals_shown();
    CHECK(shown.size() == kGoalCount && shown[0].reached && shown[0].when.empty() && !shown[1].reached && shown[6].have == 10 && !shown[5].when.size());
    // A medal more is told as it comes. A run that plays itself reaches nothing.
    set(0x4E194C, 6);
    names.clear();
    for (int k = 0; k < 100; ++k)
        if (const char* name = look().name) names.emplace_back(name);
    CHECK(names == std::vector<std::string>{"Better than gold"});
    // A scary scene, by way of its hook.
    constexpr uint32_t scene = 0x28000;
    const auto buttons = [&](uint32_t state, uint32_t pressed) {
        host::goals_buttons_begin(scene);
        set(scene + 0x34, state), set(scene + 0x20C, pressed), set(scene + 0x210, 2);
        host::goals_buttons_end(mem());
    };
    buttons(5, 0), buttons(6, 1), buttons(8, 2);
    names.clear();
    for (int k = 0; k < 100; ++k)
        if (const char* name = look().name) names.emplace_back(name);
    CHECK(names == std::vector<std::string>{"Steady nerves"});
    CHECK(host::set_input_script("999999:a", &why));
    set(beaten + 4 * 0xF4 + 4 * 60, 900);
    look();
    CHECK(host::goals_shown()[31].reached && host::goals_shown()[32].have == 100);
    CHECK(host::set_input_script("", &why));
    // A pause (the loader's state is 6) doesn't make a scene one without a hit.
    const auto unhurt = [&](bool hit) {
        set(0x510F5C, 4), look(), set(0x510F5C, 1), look();
        if (hit) rt::st16(mem(), kBody + 0x94, uint16_t(rt::ld16(mem(), kBody + 0x94, 0) - 1), 0), look();
        set(0x510F5C, 6), set(0x510CE8, 1), look(), set(0x510F5C, 1), set(0x510CE8, 0), look();
        set(beaten + 4 * 0xF4 + 4 * 60, word(beaten + 4 * 0xF4 + 4 * 60) + 5), look();
        set(0x50E78C, 1), look(), set(0x50E78C, 0);
        uint32_t have = 0;
        for (const GoalShown& line : host::goals_shown())
            if (std::string_view(line.goal->id) == "unhurt10") have = line.have;
        return have;
    };
    CHECK(unhurt(true) == 0);
    CHECK(unhurt(false) == 1);
    g_s.goals = false;
    CHECK(!look().name);
}

// ---- A whole run

// The whole story, as short as it can be: a new one's first page, a scene of two parts, one, and the last.
const std::vector<std::string> kWhole = {"ghoulies_gameselect_gameselect",      "ghoulies_chapter1_scene0_1book",      "ghoulies_chapter1_scene1_2playcam",
                                         "ghoulies_chapter1_scene2_1viewcam",   "ghoulies_chapter1_scene7_1playcam",   "ghoulies_chapter1_scene7_2book",
                                         "ghoulies_chapter1_scene7_3playcam",   "ghoulies_chapter5_scene13_2playcam",  "ghoulies_chapter5_scene13_3book",
                                         "ghoulies_chapter5_scene13_1bookfail", "ghoulies_finalscore_finalscore"};

void run_rules() {
    CHECK(whole_story(kWhole) && !whole_story(kStory) && !whole_story({kWhole[0], kWhole[1], kWhole[0]}) && !whole_story({kWhole[2], kWhole[7]}) && !whole_story({}));
    CHECK(run_words(83456) == "1:23.4" && run_words(3723400) == "1:02:03.4" && apart(-5) == 5);
    RunClock clock;
    RunsKept kept;
    std::string save = "M";
    uint32_t notes = 0;
    int64_t when = 1000;
    // A second for each frame, two of real time; `frames` of them, and over.
    const auto play = [&](const std::string& script, int frames, bool finish, const std::vector<std::string>& story = kWhole) {
        ++when;
        clock.frame("", false, 0, 2, notes, when, kept);
        RunEvent event = clock.begins(script) ? clock.begin(script, story, save, when, kept) : RunEvent{};
        for (int k = 0; k < frames; ++k) CHECK(clock.frame(script, false, played_part(script) ? 1 : 0, 2, notes, when, kept).kind == RunEvent::None);
        if (!finish) return event;
        event = clock.frame(script, true, 0, 2, notes, when, kept);
        CHECK(clock.frame(script, true, 0, 0, notes, when, kept).kind == RunEvent::None);
        return event;
    };
    const auto new_story = [&] { return play(kWhole[1], 3, true).kind == RunEvent::None && clock.in_story() && kept.of(save) && kept.of(save)->splits.empty(); };
    {  // A part the player is never in control of is done all the same, once it was seen running; the word of the one before isn't its own.
        RunClock other;
        RunsKept none;
        other.begin(kWhole[1], kWhole, "M", when, none), other.frame(kWhole[1], false, 0, 1, 0, when, none), other.frame("", false, 0, 1, 0, when, none);
        other.begin(kWhole[2], kWhole, "M", when, none);
        CHECK(other.frame(kWhole[2], true, 0, 1, 0, when, none).kind == RunEvent::None && other.frame(kWhole[2], false, 0, 1, 0, when, none).kind == RunEvent::None);
        CHECK(other.frame(kWhole[2], true, 0, 1, 0, when, none).kind == RunEvent::Split && none.of("M")->splits.size() == 1);
    }
    // The story gone on with isn't a run; a new one is.
    CHECK(play(kWhole[2], 3, true).kind == RunEvent::None && !clock.playing());
    CHECK(play(kWhole[1], 1, false).kind == RunEvent::Begun && new_story());
    auto event = play(kWhole[2], 10, true);
    CHECK(event.kind == RunEvent::Split && event.played == 10000 && event.real == 30000 && !event.behind);
    CHECK(play(kWhole[3], 2, true).kind == RunEvent::None);
    // Beaten, and begun again: the time goes on. A scene ends with its last part.
    play(kWhole[4], 5, false), play(kWhole[4], 4, false);
    CHECK(play(kWhole[4], 1, true).kind == RunEvent::None && play(kWhole[5], 1, true).kind == RunEvent::None);
    event = play(kWhole[6], 5, true);
    CHECK(event.kind == RunEvent::Split && event.played == 25000 && kept.of(save)->splits.size() == 2 && kept.of(save)->notes == 0);
    // Challenges, and scenes played again, are no part of it, but real time; the menus with another save, or none, aren't.
    const double real = kept.of(save)->real;
    play("ghoulies_challenges_discodivas", 4, true, kStory), play(kWhole[2], 4, true, {kWhole[0], kWhole[2], kWhole[0]});
    CHECK(kept.of(save)->played == 25 && kept.of(save)->real == real + 24 && kept.of(save)->splits.size() == 2);
    save.clear(), play(kWhole[0], 50, false);
    CHECK(!clock.playing() && kept.under_way.size() == 1);
    save = "N", play(kWhole[2], 4, true);
    CHECK(!clock.playing());
    save = "M", event = play(kWhole[7], 0, false);
    CHECK(event.kind == RunEvent::Resumed && event.played == 25000 && kept.of(save)->sittings == 2 && kept.of(save)->notes == 0);
    // Chapter 5 failed is no end; the last part won is.
    CHECK(play(kWhole[9], 5, true).kind == RunEvent::None);
    event = play(kWhole[7], 5, true);
    CHECK(event.kind == RunEvent::Done && event.played == 30000 && event.is_best && kept.under_way.empty() && kept.done.size() == 1 && !clock.playing());
    CHECK(kept.done[0].splits.size() == 3 && kept.done[0].save.empty() && kept.done[0].ended == when);
    CHECK(play(kWhole[8], 5, true).kind == RunEvent::None);
    // Against it: ahead, then behind; with help it is quicker, but not the best.
    CHECK(new_story());
    CHECK(play(kWhole[2], 7, true).behind == -3000);
    notes = kNoteSlow | kNoteQuick, play(kWhole[4], 1, true), notes = 0;
    CHECK(play(kWhole[6], 1, true).behind == -16000 && kept.of(save)->notes == (kNoteSlow | kNoteQuick));
    event = play(kWhole[7], 1, true);
    CHECK(event.kind == RunEvent::Done && !event.is_best && event.best == 30000 && kept.done.size() == 2 && kept.best() == &kept.done[1]);
    // An older save put back: what is played again is timed again, and the time goes on.
    CHECK(new_story());
    play(kWhole[2], 5, true), play(kWhole[4], 5, true), play(kWhole[6], 5, true);
    event = play(kWhole[2], 6, true);
    CHECK(event.played == 21000 && event.behind == 11000 && kept.of(save)->splits.size() == 1);
    // A scene left out, and a part played while the clock was off: noted, and never the best.
    play(kWhole[7], 1, true);
    CHECK(kept.done.size() == 3 && kept.done[1].gap() && kept.best() == &kept.done[2]);
    CHECK(new_story());
    play(kWhole[2], 5, true);
    clock.missed("", false, save), clock.missed(kWhole[4], true, save), clock.missed("", false, save);
    CHECK(!clock.playing() && play(kWhole[4], 5, true).kind == RunEvent::None && kept.of(save)->gap());
    // Turned on in the middle of a new story's first page: too late for it.
    clock.missed(kWhole[1], true, "K");
    CHECK(!clock.begins(kWhole[1]) && clock.frame(kWhole[1], false, 0, 1, 0, when, kept).kind == RunEvent::None && !kept.of("K"));
    // One run for a save; without a save it lasts as long as the story is played.
    CHECK(new_story() && !kept.of(save)->gap() && kept.under_way.size() == 1);
    save.clear();
    CHECK(new_story() && play(kWhole[2], 3, true).kind == RunEvent::Split && kept.under_way.size() == 2);
    play(kWhole[0], 1, false);
    CHECK(!clock.playing() && kept.under_way.size() == 1);
    for (int k = 0; k < 20; ++k) {
        save = std::to_string(k);
        CHECK(new_story());
    }
    CHECK(kept.under_way.size() == kRunsUnderWay && kept.of("19") && !kept.of("M"));
    kept.give_up("19");
    CHECK(play(kWhole[2], 3, true).kind == RunEvent::None && !clock.playing());
    // As many as there is room for, and the best whatever was quicker.
    RunsKept full;
    for (int k = 0; k < 30; ++k) {
        Run run;
        run.played = k == 0 ? 500 : 100 + k, run.notes = k == 0 ? 0u : uint32_t(kNoteFight);
        full.finish(run);
    }
    CHECK(full.done.size() == kRunsDone && full.best() == &full.done.back() && full.done.back().played == 500 && full.done[0].played == 101);
}

void runs_file() {
    RunsKept kept;
    Run run;
    run.began = 1766570000, run.ended = 1766580000, run.played = 61.3, run.real = 90, run.sittings = 2, run.notes = kNoteSlow | kNoteCutscenes;
    run.splits = {{"chapter1_scene1", 20000, 30000}, {"chapter2a_scene10", 61300, 90000}};
    kept.finish(run);
    run.save = "Ann = [B] \xc3\xa9 ", run.ended = 0, kept.under_way.push_back(run);
    const std::string text = runs_text(kept);
    const auto again = read_runs(text);
    CHECK(again && runs_text(*again) == text && again->done.size() == 1 && again->done[0].splits == run.splits && again->under_way.size() == 1);
    CHECK(again && again->under_way[0].save == run.save && again->under_way[0].notes == run.notes && Run::ms(again->done[0].played) == 61300);
    run.save.clear(), kept.under_way.push_back(run);
    CHECK(runs_text(kept) == text);  // (one without a save isn't kept)
    // A newer version's lines and parts stay; a note that isn't known makes a run no best one while there's another.
    const std::string newer = "version = 7\r\nsong = la\r\n[done]\r\ntime = 5000 6000\r\nnote = wings\r\nshoes = red\r\n[done]\ntime = 9000 9000\nsplit.chapter1_scene1 = 5\n"
                              "[friends]\nBob = 3\n[under way]\ntime = 1 1\n[under way]\nsave = A\ntime = 1 1\n[under way]\nsave = A\ntime = 2 2\n[done]\nbegan = 5\n";
    const auto read = read_runs(newer);
    CHECK(read && read->version == 7 && read->done.size() == 2 && read->best() == &read->done[1] && read->under_way.size() == 1 && read->under_way[0].played == 0.002);
    CHECK(read && read->done[0].unknown == std::vector<std::string>{"shoes = red"} && read->done[1].splits.empty() && read->sections.size() == 2);
    const std::string kept_on = read ? runs_text(*read) : "";
    for (const char* line : {"version = 7\n", "song = la\n", "note = wings\n", "shoes = red\n", "split.chapter1_scene1 = 5\n", "[friends]\nBob = 3\n"}) CHECK(kept_on.contains(line));
    CHECK(!read_runs("") && !read_runs(std::string(300, '\0')) && !read_runs(text + '\0') && !read_runs("something else\n") && read_runs(runs_text({})));
    // LiveSplit's: the times at each scene's end, and what each took.
    const std::string lss = livesplit_text(kept.done[0]);
    CHECK(lss.contains("<Name>Chapter 2a, scene 10</Name>") && lss.contains("<RealTime>00:01:30.0000000</RealTime><GameTime>00:01:01.3000000</GameTime></SplitTime>"));
    CHECK(lss.contains("<BestSegmentTime><RealTime>00:01:00.0000000</RealTime><GameTime>00:00:41.3000000</GameTime></BestSegmentTime>"));
    CHECK(lss.contains("started=\"12/24/2025 09:53:20\"") && lss.contains("The story (with a slower game, cutscenes or pages of the book skipped)"));
    run.real = 90000, run.ended = 1;
    CHECK(livesplit_text(run).contains("<RealTime>1.01:00:00.0000000</RealTime>"));
}

// In the game's memory, by way of the scene's clock's look at it.
void run_in_play(const std::filesystem::path& folder) {
    std::string why, text;
    CHECK(host::set_input_script("", &why));
    RunsKept old;
    Run before;
    before.played = 3, before.real = 9, before.splits = {{"chapter1_scene1", 1000, 2000}, {"chapter5_scene13", 3000, 9000}};
    old.finish(before);
    CHECK(platform::atomic_write(folder / "runs.txt", std::string(64, '\0')) && platform::atomic_write(folder / "runs.txt.last", runs_text(old)));
    const auto look = [] { return host::run_frame(mem(), frame().scene); };
    const auto load = [&](const std::string& script) {
        walking(script);
        for (size_t k = 0; k < kWhole.size(); ++k) write(kList + 0x80 * uint32_t(k), "aid_script_" + kWhole[k]);
        rt::st16(mem(), 0x506C90, 'M', 0), rt::st16(mem(), 0x506C92, 0xE9, 0);
        set(0x510F5C, 4), look(), set(0x510F5C, 1);
    };
    load(kWhole[1]);
    CHECK(!look().said && !std::filesystem::exists(folder / "runs.txt.damaged"));  // off: nothing is even read
    g_s.run_clock = true;
    load(kWhole[1]);
    CHECK(look().said && host::runs_shown().now && host::runs_shown().done.size() == 1);
    CHECK(platform::read_file(folder / "runs.txt.damaged", text) && text == std::string(64, '\0'));
    load(kWhole[2]);
    host::RunNow now;
    for (int k = 0; k < 20; ++k) now = look();
    CHECK(now.shown.played == "0:02.0" && now.shown.behind.empty());
    set(0x510CE8, 1);  // the pause menu: real time only, and nothing over it
    const std::string real = host::runs_shown().now->real;
    CHECK(look().shown.played.empty() && host::runs_shown().now->played == "0:02.0" && host::runs_shown().now->real != real);
    // A phone with another app in front, or a computer asleep, isn't the run's time.
    host::game_left(true), host::clock::advance_to(host::clock::now() + std::chrono::hours(1)), host::game_left(false), look();
    CHECK(host::runs_shown().now->real.size() == real.size());
    set(0x510CE8, 0), look(), set(0x50E78C, 1);
    now = look();
    CHECK(now.said && std::string_view(now.said).contains("behind") && now.values[0] == "0:02.1" && now.values[1] == "0:01.1");
    CHECK(platform::read_file(folder / "runs.txt", text) && read_runs(text)->of("M\xc3\xa9")->splits.size() == 1);
    // Photo mode's standstill isn't played.
    load(kWhole[7]);
    now = look();
    CHECK(now.shown.played == "0:02.2" && now.shown.behind == "+0:01.1");
    host::run_frame(mem(), frame(kPhoto).scene);
    for (int k = 0; k < 5; ++k) look();
    CHECK(host::runs_shown().now->played == "0:02.3");
    host::run_frame(mem(), frame(kPhoto).scene);
    // The end, with a scene left out.
    set(0x50E78C, 1);
    now = look();
    CHECK(now.said && now.values[2] == "0:03.0" && !host::runs_shown().now && host::runs_shown().done.size() == 2 && host::runs_shown().done[0].notes == kNoteGap);
    bool written = false;
    CHECK(platform::read_file(native_path(host::write_livesplit(&written)), text) && written && text.contains("Chapter 5, scene 13"));
    // Still as it was written it is written over; with the player's own attempts in it, it stays.
    CHECK(native_path(host::write_livesplit(&written)) == folder / "ghoulies.lss" && written);
    CHECK(platform::atomic_write(folder / "ghoulies.lss", text + "<!-- mine -->"));
    for (int k = 0; k < 2; ++k) CHECK(native_path(host::write_livesplit(&written)) == folder / "ghoulies-2.lss" && written);
    std::string mine;
    CHECK(platform::read_file(folder / "ghoulies.lss", mine) && mine == text + "<!-- mine -->" && platform::read_file(folder / "ghoulies-2.lss", mine) && mine == text);
    // Given up, and all of them forgotten.
    load(kWhole[1]), look();
    CHECK(host::runs_shown().now && host::give_up_run() && !host::runs_shown().now && host::forget_runs() && host::runs_shown().done.empty());
    CHECK(platform::read_file(folder / "runs.txt", text) && read_runs(text) && read_runs(text)->done.empty() && read_runs(text)->under_way.empty());
    // A run that plays itself is none.
    CHECK(host::set_input_script("999999:a", &why));
    load(kWhole[1]);
    CHECK(!look().said && !host::runs_shown().now);
    CHECK(host::set_input_script("", &why));
    g_s.run_clock = false;
}
}  // namespace

// In place of the host's: the lifted functions called, and what the first was given.
namespace qilin::host {
void call_guest(rt::Context& c, uint32_t fn, std::initializer_list<uint32_t>) {
    if (g_called.empty()) g_eax = c.eax;
    if (fn == 0xF3290) g_first = rt::ld8(mem(), word(word(0x506C6C) + 8), 0);
    g_called.push_back(fn);
    c.eax = 1234, c.esp -= 4;
}
}  // namespace qilin::host

// --play: the way round a wall, and the stick that follows it to the way out.
void self_play() {
    walking(), room();
    constexpr uint32_t cells = 0x27100, regions = 0x2C000, lens = 0x2B000;
    const auto cell = [](uint32_t x, uint32_t z) { return cells + 0x12 * (z * 10 + x); };
    for (uint32_t z = 0; z < 10; ++z)
        for (uint32_t x = 0; x < 10; ++x) {
            const uint32_t c = cell(x, z);
            rt::st16(mem(), c, uint16_t(int(x) * 4 - 18), 0), rt::st16(mem(), c + 4, uint16_t(int(z) * 4 - 18), 0);
            rt::st8(mem(), c + 0x10, 0xFF, 0), rt::st8(mem(), c + 7, 4, 0);
        }
    for (uint32_t z = 0; z < 9; ++z) rt::st8(mem(), cell(5, z) + 7, 2, 0);  // a wall, but for its last cell
    const auto way = [] { return host::RoomPath::find(mem(), {-18, 0, -18}, {18, 0, -18}, {}); };
    host::RoomPath path = way();
    CHECK(path.left < 1 && path.reached == 91 && path.way.size() >= 17 && path.way.back()[0] == 18);
    CHECK(std::ranges::any_of(path.way, [](const auto& p) { return p[0] == 2 && p[2] == 18; }));
    // A shut door in the gap: only up to the wall; open again, through.
    rt::st16(mem(), cell(5, 9) + 0xC, 0x1005, 0);
    path = way();
    CHECK(path.left == 20 && path.reached == 50);
    rt::st16(mem(), cell(5, 9) + 0xC, 5, 0);
    CHECK(way().left < 1);
    // The way out is a region with bit 1; the picture's right is +x, ahead is -z.
    put(kActor + 8, -18), put(kActor + 0x10, -18);
    set(lens + 0x68, 0), put(lens + 0x68, 1), set(0x5077A8, lens);
    set(0x512344, regions), rt::st16(mem(), regions, 0x38, 0), set(regions + 4, regions + 0x40), set(regions + 8, regions + 0x78);
    set(regions + 0x40, 1), set(regions + 0x44, 1), put(regions + 0x60, 18), put(regions + 0x68, -18);
    // The player's own arrow (show_way): the way out, unless the script waits
    // at a door; what a script only plays something at, once nothing moves on.
    {
        using Way = platform::Settings::ShowWay;
        constexpr uint32_t conditions = 0x2E000, doors = 0x2E100, commands = 0x2E200;
        set(lens + 0x60, 640), set(lens + 0x64, 480), put(lens + 0x40, 0.75f), put(lens + 0x44, 480), put(lens + 0x7C, 1), put(lens + 0x90, 1);
        const auto at = [](bool stuck) { return host::scene_waits_for(mem(), stuck).value_or(std::array<float, 3>{}); };
        CHECK(at(false)[0] == 18 && at(false)[2] == -18);
        // In a room whose rules only forbid something (12, no damage) or set a time (4) too, but not while they ask for ghouls (0).
        constexpr uint32_t rules = 0x2E400;
        rt::st16(mem(), rules, 0x88, 0), set(rules + 4, rules + 0x40), set(rules + 8, rules + 0x40 + 2 * 0x88), set(0x5064E0, rules), set(0x5064D8, 3);
        set(rules + 0x40, 12), set(rules + 0x40 + 0x88, 4);
        CHECK(at(false)[0] == 18);
        set(rules + 0x40, 0);
        CHECK(!host::scene_waits_for(mem(), false));
        set(0x5064E0, 0), set(0x5064D8, 0);
        rt::st16(mem(), doors, 0x20, 0), set(doors + 4, doors + 0x40), set(doors + 8, doors + 0x60), set(0x4EE2B8, doors);
        rt::st16(mem(), doors + 0x44, 7, 0), put(doors + 0x4C, 40), put(doors + 0x50, 0), put(doors + 0x54, -90);
        rt::st16(mem(), conditions, 0x20, 0), set(conditions + 4, conditions + 0x40), set(conditions + 8, conditions + 0x60);
        set(conditions + 0x40, 6), set(conditions + 0x44, commands), set(conditions + 0x48, 7);  // near a door
        set(commands, 8), set(commands + 4, 0x11);
        const uint64_t before = host::scene_standing(mem());
        set(0x51234C, conditions);
        CHECK(host::scene_standing(mem()) != before && at(false)[0] == 40);
        set(commands + 4, 0x3C), set(0x512344, 0);
        CHECK(!host::scene_waits_for(mem(), false) && at(true)[0] == 40);
        set(0x512344, regions), set(commands + 4, 0x11);
        // Shown: at once with Always, after a minute with Stuck, and not again until another minute once something moved on.
        platform::Settings s;
        s.show_way = Way::Always, put(0x5096C0, 0.1f);
        host::way_frame(mem(), s, false);
        CHECK(!host::take_way_mark());
        host::way_frame(mem(), s, true);
        const auto shown = host::take_way_mark();
        CHECK(shown && !shown->outside && std::abs(shown->x - (0.5f + 40 * 0.75f * 480 / (90 * 640))) < 0.001f && !host::take_way_mark());
        put(doors + 0x54, 90);  // behind: down and to the right
        host::way_frame(mem(), s, true);
        const auto behind = host::take_way_mark();
        CHECK(behind && behind->outside && behind->x > 1);
        s.show_way = Way::Off;
        host::way_frame(mem(), s, true);
        CHECK(!host::take_way_mark());
        s.show_way = Way::Stuck;
        const auto wait = [&] {
            int n = 0;
            for (; n < 1000; ++n)
                if (host::way_frame(mem(), s, true); host::take_way_mark()) break;
            return n;
        };
        CHECK(std::abs(wait() - 600) < 3 && wait() == 0);
        rt::st16(mem(), doors + 0x46, 1, 0);
        CHECK(std::abs(wait() - 600) < 3);
        set(0x51234C, 0), set(0x4EE2B8, 0);
    }
    host::self_play(60);
    host::self_play_scene("a room");
    CHECK(host::self_play_frame(g_c) == host::SelfPlay::GoesOn);
    const platform::PadState s = host::self_play_presses({});
    CHECK(s.connected && s.thumbs[1] < -20000 && !s.analog[platform::kPadB]);
    CHECK(rt::ld16(mem(), kBody + 0x94, 0) == 100);  // his health is kept full
    // A minute of play in which nothing moves on ends the scene.
    int frames = 1;
    while (frames < 1000 && host::self_play_frame(g_c) == host::SelfPlay::GoesOn) ++frames;
    CHECK(frames > 590 && frames < 610);
    // After a defeat the scene is played anew, with a minute of its own.
    host::self_play_scene("a room");
    for (int k = 0; k < 500; ++k) host::self_play_frame(g_c);
    rt::st16(mem(), kBody + 0x94, 0, 0);
    CHECK(host::self_play_frame(g_c) == host::SelfPlay::GoesOn && rt::ld16(mem(), kBody + 0x94, 0) == 0);  // (beaten is beaten)
    set(0x510F5C, 3);
    CHECK(host::self_play_frame(g_c) == host::SelfPlay::GoesOn);
    set(0x510F5C, 1), rt::st16(mem(), kBody + 0x94, 100, 0);
    for (frames = 0; frames < 1000 && host::self_play_frame(g_c) == host::SelfPlay::GoesOn;) ++frames;
    CHECK(frames > 590 && frames < 610);
    // A challenge: the numbers the menu would have given it, the health that is
    // lost, counted and given back, and its end once the medal stands.
    constexpr uint32_t goals = 0x2D000, medals = 0x4E17DC;
    host::self_play_scene("ghoulies_challenges_dirtylaundry");
    set(0x4E17C8, 3), set(0x4E17CC, 5), set(0x4E17D8, goals);
    rt::st16(mem(), goals, 0x14, 0), set(goals + 4, goals + 0x40), set(goals + 8, goals + 0x54), set(goals + 0x40, 17), put(goals + 0x48, 10);
    CHECK(host::self_play_frame(g_c) == host::SelfPlay::GoesOn);
    CHECK(word(0x506578) == 15 && word(medals) == 12 && word(medals + 0xC) == 30 && get(goals + 0x48) == 10);
    rt::st16(mem(), kBody + 0x94, 70, 0);
    CHECK(host::self_play_frame(g_c) == host::SelfPlay::GoesOn && rt::ld16(mem(), kBody + 0x94, 0) == 100);
    set(0x4E17C8, 4);
    CHECK(host::self_play_frame(g_c) == host::SelfPlay::GoesOn);
    set(0x4E17C8, 5), set(0x4E18F0, 13), set(0x4E18F4, 3);
    CHECK(host::self_play_frame(g_c) == host::SelfPlay::Over);
    // One that lasts until Cooper is beaten: his health is his own.
    host::self_play_scene("ghoulies_challenges_meetthereaper");
    set(0x4E17C8, 3), set(0x4E17CC, 7), set(goals + 0x40, 5), set(goals + 0x48, 4);
    rt::st16(mem(), kBody + 0x94, 70, 0);
    CHECK(host::self_play_frame(g_c) == host::SelfPlay::GoesOn && rt::ld16(mem(), kBody + 0x94, 0) == 70);
}

// ---- Who is played (play_as.cpp)

void play_as() {
    constexpr uint32_t files = 0x124420, who = 0x123A30, map = 0x46F40, head = 0x576D0, voice = 0x57B00, flags = 0x50EA9C, bit = 0x200000;
    const auto rate = std::exchange(g_s.frame_rate, platform::Settings::FrameRate::Sixty);
    const auto starts = [&](const char* script) {  // a scene's files read
        write(0x510E58, script);
        CHECK(host::play_as_begin(g_c, files) && host::play_as_end(g_c, files));
    };
    const auto played = [&](uint32_t said) {
        g_c.eax = said;
        CHECK(host::play_as_begin(g_c, who) && host::play_as_end(g_c, who));
        return g_c.eax;
    };
    const auto marked = [&](uint32_t fn) {  // while the function runs, and nothing of it after
        const uint32_t before = word(flags);
        CHECK(host::play_as_begin(g_c, fn));
        const bool is = word(flags) & bit;
        CHECK((word(flags) & ~bit) == (before & ~bit));
        CHECK(host::play_as_end(g_c, fn) && word(flags) == before);
        return is;
    };
    set(flags, 0x10);
    starts("aid_script_ghoulies_chapter1_scene4_2playcam");
    CHECK(played(0) == 0 && !marked(map) && !marked(head) && !marked(voice));
    g_s.play_as_amber = true;
    CHECK(played(0) == 0 && !marked(head) && !marked(voice));  // (this scene's files are Cooper's)
    CHECK(marked(map));
    starts("aid_script_ghoulies_chapter1_scene4_2playcam");
    CHECK(played(0) == 2 && marked(map) && marked(head) && marked(voice));
    CHECK(played(3) == 3);  // the cook's scene
    g_s.play_as_amber = false;
    CHECK(played(0) == 2 && marked(head) && !marked(map));  // (Amber's still)
    g_s.play_as_amber = true;
    set(flags, 0x10 | bit);  // the game's own last challenge: its mark stays
    CHECK(marked(map) && marked(head) && marked(voice));
    set(flags, 0x10);
    starts("aid_script_ghoulies_challenges_kickemquick");
    CHECK(played(0) == 0 && played(2) == 2 && !marked(head));
    starts("aid_script_ghoulies_gameselect_gameselect");
    CHECK(played(0) == 0 && marked(map));
    g_s.frame_rate = platform::Settings::FrameRate::Original;
    starts("aid_script_ghoulies_chapter1_scene4_2playcam");
    CHECK(played(0) == 0 && !marked(map));
    CHECK(!host::play_as_begin(g_c, 0x1234) && !host::play_as_end(g_c, 0x1234));
    g_s.play_as_amber = false, g_s.frame_rate = rate;
}

int main() {
    host::use_test_build_tables();
    host::clock::use_virtual(60);
    host::clock::advance_to(host::clock::now() + std::chrono::seconds(10));
    g_ram = std::make_unique<uint8_t[]>(kRam);
    g_c.mem = g_ram.get();
    g_c.mem_size = kRam;
    const std::filesystem::path folder = test::temp_place("qilin_play_tests");
    std::filesystem::create_directories(folder);
    host::D3dConfig config;
    config.settings = &g_s;
    config.settings_folder = utf8_path(folder);
    host::register_d3d(config);

    photo_camera();
    scene_clock();
    times_file();
    again();
    story_skipped();
    again_and_the_save();
    waiting_save();
    unlocked_by_medals(folder);
    medals();
    photo();
    walls();
    moments();
    fighting();
    start_twice();
    fast_hold();
    fast_scenes();
    a_that_repeats();
    bonus_books();
    play_as();
    chairs_all_broken();
    clock_in_play(folder);
    goals_file();
    goal_rules();
    rooms_rules();
    goals_in_play(folder);
    run_rules();
    runs_file();
    run_in_play(folder);
    self_play();  // (last: it plays on from there)
    std::error_code ec;
    std::filesystem::remove_all(folder, ec);

    if (failures) std::fprintf(stderr, "%d check(s) failed\n", failures);
    else std::puts("all play tests passed");
    return failures != 0;
}
