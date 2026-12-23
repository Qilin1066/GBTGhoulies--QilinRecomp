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
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "../../tests/temp_folder.hpp"
#include "bonus_books.hpp"
#include "clock.hpp"
#include "file_store.hpp"
#include "host.hpp"
#include "input.hpp"
#include "medal_reach.hpp"
#include "path.hpp"
#include "photo_camera.hpp"
#include "room_cells.hpp"
#include "room_path.hpp"
#include "scene_clock.hpp"
#include "settings.hpp"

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
    CHECK(done && done->scene == "chapter1_scene6" && done->ms == 2000);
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
    // One that the story's list doesn't have.
    CHECK(!play("ghoulies_chapter9_scene1_1playcam", 5, true) && !t.whole());
}

void times_file() {
    const SceneTimes times = {{"chapter1_scene2", 5000}, {"chapter1_scene10", 83456}, {"chapter2a_scene1", 1}};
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
    auto now = finish(20);
    CHECK(now.said && now.values[0] == "0:02.0" && host::best_scene_times().size() == 1);
    now = finish(30);
    CHECK(now.said && now.values[1] == "0:02.0" && now.best == "0:02.0" && host::best_scene_times()[0].second == 2000);
    now = finish(10);
    CHECK(now.values[0] == "0:01.0" && now.values[1] == "0:02.0");
    std::string text;
    CHECK(platform::read_file(folder / "scene_times.txt", text) && read_scene_times(text) == (SceneTimes{{"chapter1_scene6", 1000}}));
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
    again_and_the_save();
    waiting_save();
    unlocked_by_medals(folder);
    medals();
    photo();
    walls();
    moments();
    fighting();
    start_twice();
    bonus_books();
    chairs_all_broken();
    clock_in_play(folder);
    self_play();  // (last: it plays on from there)
    std::error_code ec;
    std::filesystem::remove_all(folder, ec);

    if (failures) std::fprintf(stderr, "%d check(s) failed\n", failures);
    else std::puts("all play tests passed");
    return failures != 0;
}
