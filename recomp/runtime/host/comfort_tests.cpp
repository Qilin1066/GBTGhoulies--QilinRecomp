// Tests for the [comfort] settings (comfort.cpp, and those in time_ui.cpp and
// time_world.cpp): the lifted functions stood in for by what they read and
// write, on made-up memory. No game files.
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <memory>
#include <string_view>

#include "host.hpp"
#include "settings.hpp"
#include "spoken_text.hpp"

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

constexpr uint32_t kRam = 0x560000;
std::unique_ptr<uint8_t[]> g_ram;
rt::Context g_c{};
platform::Settings g_s;

rt::Mem mem() { return {g_c.mem, g_c.mem_size}; }
uint32_t word(uint32_t a) { return rt::ld32(mem(), a, 0); }
void set(uint32_t a, uint32_t v) { rt::st32(mem(), a, v, 0); }
float get(uint32_t a) { return std::bit_cast<float>(word(a)); }
void put(uint32_t a, float v) { set(a, std::bit_cast<uint32_t>(v)); }
bool near(float a, float b) { return std::fabs(a - b) < 1e-4f; }

// The console's settings, and memory where nothing goes on.
void clear() {
    std::fill_n(g_ram.get(), kRam, uint8_t(0));
    g_s = platform::Settings{};
    g_s.frame_rate = platform::Settings::FrameRate::Original;
    g_c.esp = 0x8000;
    put(0x5096C0, 1.0f / 30);
    put(0x4312C4, 1.0f);
}

void run(uint32_t fn, const std::function<void()>& original) {
    CHECK(host::comfort_begin(g_c, fn));
    original();
    CHECK(host::comfort_end(g_c, fn));
}

void speed() {
    clear();
    rt::st8(mem(), 0x30F144, 1, 0);  // mode 0: in play; mode 1: not
    set(0x5493E0, 1), set(0x4E1C34, ~0u);  // a room, no cutscene
    const auto frame = [] { CHECK(!host::comfort_begin(g_c, 0x33C80)); return get(0x4312C4); };
    CHECK(frame() == 1.0f);
    g_s.game_speed = 50;
    CHECK(frame() == 0.5f);
    set(0x4EE1EC, 2);  // a message
    CHECK(frame() == 1.0f);
    set(0x4EE1EC, 0), set(0x51248C, 1);
    CHECK(frame() == 1.0f);
    set(0x51248C, 0), set(0x50E768, 1);
    CHECK(frame() == 1.0f);
    set(0x50E768, 0);
    CHECK(frame() == 0.5f);
    set(0x510CE8, 1);  // the pause menu: its book opens and closes at its own speed
    CHECK(frame() == 1.0f);
    set(0x510CE8, 0);
    CHECK(frame() == 0.5f);
    set(0x5493E0, 0);  // the screen between two rooms, which has mode 0 too
    CHECK(frame() == 1.0f);
    set(0x5493E0, 1), set(0x4DE9AC, 1);  // the game's error dialog
    CHECK(frame() == 1.0f);
    set(0x4DE9AC, 0);
    rt::st8(mem(), 0x30F146, 1, 0), set(0x51248C, 2), set(0x4E1C34, 0);  // the walk into a room: a cutscene that holds nobody, in a mode of play
    CHECK(frame() == 1.0f);
    set(0x4E1C34, ~0u);
    CHECK(frame() == 0.5f);
    set(0x51248C, 0);
    g_s.game_speed = 100;
    CHECK(frame() == 1.0f);
}

void camera() {
    clear();
    const auto shake = [] { put(g_c.esp + 4, -8.0f); run(0x49650, [] {}); return get(g_c.esp + 4); };
    const auto turn = [] { run(0x13DD00, [] { g_c.xmm[0].u[0] = std::bit_cast<uint32_t>(0.5f); }); return std::bit_cast<float>(g_c.xmm[0].u[0]); };
    CHECK(shake() == -8.0f && turn() == 0.5f);
    g_s.camera_shake = 25, g_s.camera_turn_speed = 200;
    CHECK(shake() == -2.0f && turn() == 1.0f);
}

// Where the camera stands: how far (0x783A0), how high (0x78840) and how far it
// swings round by itself (0x784B0).
void place() {
    constexpr uint32_t out = 0x20000, height = 0x434014;
    clear();
    const auto distance = [](bool found) {
        put(out, 60.0f), set(g_c.esp + 4, out);
        run(0x783A0, [&] { g_c.eax = found; });
        return get(out);
    };
    const auto swing = [] { run(0x784B0, [] { g_c.xmm[0].u[0] = std::bit_cast<uint32_t>(-0.4f); }); return std::bit_cast<float>(g_c.xmm[0].u[0]); };
    float used = 0;
    const auto aim = [&] {
        run(0x78840, [&] { used = get(height); });
        return used;
    };
    put(height, 15.0f);
    CHECK(distance(true) == 60 && swing() == -0.4f && aim() == 15 && get(height) == 15);
    g_s.camera_distance = 125, g_s.camera_height = 200, g_s.camera_follow = 25;
    CHECK(distance(true) == 75 && distance(false) == 60 && near(swing(), -0.1f));
    CHECK(aim() == 30 && get(height) == 15);
    g_s.camera_follow = 0;
    CHECK(swing() == 0);
}

// The mouse turns the camera: its body's place and the copy of it, round Cooper; the actor itself is the game's to move.
void by_mouse() {
    constexpr uint32_t mind = 0x20000, camera = 0x21000, copy = 0x22000, who = 0x23000, body = 0x24000;
    clear();
    rt::st8(mem(), 0x30F144, 1, 0);
    set(0x5493E0, 1), set(0x4E1C34, ~0u);
    for (const auto& [n, v] : {std::pair{1u, mind}, {2u, camera}, {4u, copy}, {7u, who}}) set(g_c.esp + 4 * n, v);
    const auto look = [&] {
        put(who + 8, 10), put(who + 0x10, 20);
        set(camera + 0x95C, body);
        for (const uint32_t at : {camera + 8, body + 0x18, copy}) put(at, 10), put(at + 4, 5), put(at + 8, 80);
        set(mind + 0xAC, 1), set(mind + 0xB0, 0);
        run(0x78840, [] {});
        CHECK(get(camera + 8) == 10 && get(camera + 0x10) == 80);
        return std::pair{get(body + 0x18), get(body + 0x20)};
    };
    const auto moved = [&] { return look() != std::pair{10.0f, 80.0f}; };
    const auto swing = [] { run(0x784B0, [] { g_c.xmm[0].u[0] = std::bit_cast<uint32_t>(-0.4f); }); return std::bit_cast<float>(g_c.xmm[0].u[0]); };
    std::string why;
    CHECK(host::set_input_script("0:mr/1000000", &why));
    g_s.mouse_camera = true;
    CHECK(!moved() && swing() == -0.4f && word(mind + 0xAC) == 1);  // the console's frame rate: its own camera
    g_s.frame_rate = platform::Settings::FrameRate::Display;
    const float turn = 2 / 57.2957795f;
    const auto [x, z] = look();  // two degrees to the right: the camera, behind him, goes to the left
    CHECK(near(x, 10 - 60 * std::sin(turn)) && near(z, 20 + 60 * std::cos(turn)) && get(copy) == x && get(copy + 8) == z && get(copy + 4) == 5);
    CHECK(!word(mind + 0xAC) && word(mind + 0xB0) == 1 && swing() == 0);
    host::comfort_by_keys(false);  // a controller in hand, which has no mouse: round by itself, as far as is set
    CHECK(swing() == -0.4f);
    g_s.camera_follow = 25;
    CHECK(near(swing(), -0.1f));
    g_s.camera_follow = 100, host::comfort_by_keys(true);
    CHECK(swing() == 0);
    set(0x5122D8, 1);
    CHECK(look().first > 10);
    set(0x5122D8, 0), set(0x4EE1EC, 2);
    CHECK(!moved());
    set(0x4EE1EC, 0), set(0x4E1C34, 3);
    CHECK(!moved() && !host::game_menu_up(mem()));
    set(0x4E1C34, ~0u);
    CHECK(moved() && !host::game_menu_up(mem()));
    set(0x4E17C8, 6);  // a challenge's end, whose menu is no message: the mouse's click has to be A
    CHECK(host::game_menu_up(mem()));
    set(0x4E17C8, 1);
    CHECK(!host::game_menu_up(mem()));
    // The game's menus are scenes too, known by their script's name.
    const auto scene = [](std::string_view name) {
        for (uint32_t k = 0; k <= name.size(); ++k) rt::st8(mem(), 0x510E58 + k, k < name.size() ? uint8_t(name[k]) : uint8_t(0), 0);
        return host::game_menu_up(mem());
    };
    set(0x510F5C, 1);
    CHECK(scene("aid_script_ghoulies_gameselect_gameselect") && scene("aid_script_ghoulies_gameselect_unlockableart") && scene("aid_script_ghoulies_finalscore_finalscore"));
    set(0x4E1C34, 3);
    CHECK(!host::game_menu_up(mem()));
    set(0x4E1C34, ~0u);
    CHECK(!scene("aid_script_ghoulies_chapter1_scene3_1playcam") && !scene("aid_script_ghoulies_challenges_dirtylaundry") && !scene("aid_script_ghoulies_chapter1_scene1_1book"));
    set(0x5493E0, 0);
    CHECK(host::game_menu_up(mem()));
    CHECK(host::set_input_script("", &why));
}

// The marks over the ghouls: a camera at the origin that looks along -z, and
// a list of actors.
void ghouls() {
    constexpr uint32_t camera = 0x30000, body = 0x31000, data = 0x32000, first = 0x40000, apart = 0x2000, held = 0x33000;
    clear();
    g_s.mark_ghouls = true;
    set(0x5493E0, 1), set(0x4E1C34, ~0u), set(0x5077A8, camera);
    rt::st8(mem(), 0x30F144, 1, 0);  // mode 0: in play; mode 1, a room's opening shot: not
    set(camera + 0x60, 640), set(camera + 0x64, 480);
    put(camera + 0x40, 0.75f), put(camera + 0x44, 480);
    put(camera + 0x68, 1), put(camera + 0x7C, 1), put(camera + 0x90, 1);
    put(data + 0x34, 5), put(body + 0x884, 2), set(body + 8, data), set(body + 0x94, 20 | 20 << 16);
    set(body + 0x1000 + 0x94, 20 << 16), set(body + 0x1000 + 8, data);  // beaten
    struct Actor {
        uint16_t kind;
        float x, y, z;
        uint32_t flesh = 0x31000;
    };
    // Straight ahead, its head at the height of the camera; to the right and
    // high; the player; behind the camera; beaten; out at the left; the Reaper.
    const Actor all[] = {{1, 0, -10, -100}, {1, 40, 0, -80}, {2, 0, -10, -100}, {1, 0, -10, 100}, {1, 0, -10, -100, 0x32000}, {1, -500, 0, -100}, {5, 0, -30, -100}};
    set(0x511B38, first + 0x934);
    for (uint32_t k = 0; k < std::size(all); ++k) {
        const uint32_t a = first + k * apart;
        rt::st16(mem(), a + 0xCDC, all[k].kind, 0);
        set(a + 0x95C, all[k].flesh);
        set(a + 0x124 + 0xC * (k % 8), 0x511AA8 + 8 * (k % 8));  // in one of the lists of what is drawn
        put(a + 8, all[k].x), put(a + 0xC, all[k].y), put(a + 0x10, all[k].z);
        set(a + 0x938, k + 1 < std::size(all) ? a + apart + 0x934 : 0);
    }
    const auto marks = [] { run(0x132290, [] {}); return host::take_ghoul_marks(); };
    auto seen = marks();
    CHECK(seen.size() == 3);
    if (seen.size() == 3) {
        CHECK(near(seen[0].x, 0.5f) && near(seen[0].y, 0.5f) && !seen[0].reaper);
        CHECK(near(seen[1].x, 0.5f + 40 * 0.75f * 480 / (80 * 640)) && near(seen[1].y, 0.5f - 10.0f / 80));
        CHECK(near(seen[2].y, 0.7f) && seen[2].reaper);
    }
    CHECK(host::take_ghoul_marks().empty());  // given once
    rt::st8(mem(), first + 0x197, 1, 0);  // not drawn
    CHECK(marks().size() == 2);
    rt::st8(mem(), first + 0x197, 0, 0), set(first + 0x124, 0);  // in none of the lists: a giant hand waiting under the ground
    CHECK(marks().size() == 2);
    set(first + 0x124, 0x511AA8);
    CHECK(marks().size() == 3);
    // Held by something: its place is a point of its own by the matrix.
    set(first + 0x197, 0), set(first + 0x88, held), set(held + 8, 1);
    put(first + 0x2B8, 0), put(first + 0x2C8, -34), put(first + 0x2D8, -100);
    seen = marks();
    CHECK(seen.size() == 3 && near(seen[0].y, 0.5f + 0.24f));
    set(first + 0x88, 0);
    g_s.show_hud = false;  // the marks are their own setting
    CHECK(marks().size() == 3);
    for (const uint32_t off : {0x4EE1ECu, 0x4DE9ACu, 0x4E1C34u, 0x51248Cu, 0x50E768u, 0x510CE8u}) {  // a message, the error dialog, a cutscene, the opening shot, held, paused
        const uint32_t was = word(off);
        set(off, 0 + (off != 0x4E1C34));
        CHECK(marks().empty());
        set(off, was);
    }
    set(0x50EA9C, 4);
    CHECK(marks().empty());
    set(0x50EA9C, 0), g_s.mark_ghouls = false;
    CHECK(marks().empty());
    // Their health (ghoul_health): 20 of 20, and once hurt; never the Reaper's.
    using Health = platform::Settings::GhoulHealth;
    g_s.ghoul_health = Health::Hurt;
    CHECK(marks().empty());
    set(body + 0x94, 5 | 20 << 16);
    seen = marks();
    CHECK(seen.size() == 2 && near(seen[0].health, 0.25f) && !seen[0].arrow && !seen[1].reaper);
    g_s.ghoul_health = Health::Always, set(body + 0x94, 30 | 20 << 16);
    seen = marks();
    CHECK(seen.size() == 2 && near(seen[0].health, 1));
    g_s.mark_ghouls = true, g_s.ghoul_health = Health::Hurt;
    seen = marks();
    CHECK(seen.size() == 3 && seen[0].arrow && seen[0].health < 0 && seen[2].reaper && seen[2].health < 0);
    g_s.mark_ghouls = false, g_s.ghoul_health = Health::Off;
}

// The button scenes' jolt (0x84E50): how strong it is in each frame of its
// quarter of a second, and that it takes as long at any strength.
void jolt() {
    constexpr uint32_t scene = 0x20000;
    for (const uint32_t percent : {100u, 50u, 0u}) {
        clear();
        g_s.camera_shake = percent;
        put(scene + 0xAC, 0.25f);
        for (int frame = 1; frame <= 9; ++frame) {
            const float left = 0.25f - float(frame) / 30;
            float strength = 0;
            g_c.eax = scene;
            CHECK(host::time_world_begin(g_c, 0x84E50));
            if (get(scene + 0xAC) > 0) {
                put(scene + 0xAC, get(scene + 0xAC) - get(0x5096C0));
                strength = std::clamp(4 * get(scene + 0xAC), 0.0f, 1.0f);
            }
            CHECK(host::time_world_end(g_c, 0x84E50));
            CHECK(near(strength, std::max(4 * left, 0.0f) * float(percent) / 100));
            CHECK(near(get(scene + 0xAC), frame <= 8 ? left : get(scene + 0xAC)));
        }
        CHECK(!(get(scene + 0xAC) > 0));
    }
}

void health() {
    clear();
    static constexpr uint32_t brain = 0x20000, actor = 0x21000;
    set(brain + 8, actor);
    const auto hit = [](uint32_t damage, uint32_t from = 0x223DA) {
        set(g_c.esp, from);
        g_c.esi = brain, g_c.eax = damage;
        run(0x21120, [] {});
        return g_c.eax;
    };
    g_s.damage_taken = 25;
    CHECK(hit(10) == 10);  // a ghoul's
    rt::st16(mem(), actor + 0xCDC, 2, 0);
    CHECK(hit(12) == 3 && hit(0) == 0);
    // A quarter of small hits as well: each still counts as one, and every fourth takes 1.
    const auto taken = [&](uint32_t damage, int hits, uint16_t health) {
        rt::st16(mem(), brain + 0x94, health, 0);
        for (int k = 0; k < hits; ++k) {
            set(g_c.esp, 0x223DA);
            g_c.esi = brain, g_c.eax = damage;
            run(0x21120, [] { rt::st16(mem(), brain + 0x94, uint16_t(std::max(int(rt::ld16(mem(), brain + 0x94, 0)) - int(g_c.eax), 0)), 0); });
            CHECK(g_c.eax >= 1);
        }
        return health - rt::ld16(mem(), brain + 0x94, 0);
    };
    CHECK(taken(1, 3, 1) == 0 && taken(1, 1, 1) == 1 && taken(1, 40, 50) == 10 && taken(2, 40, 50) == 20 && taken(10, 4, 50) == 10);
    // What a ghoul drains while it holds him, and what a lost button scene takes.
    constexpr uint32_t hold = 0x2C000, said = 0x2C100;
    const auto drained = [&](int calls, uint16_t health, bool takes = true) {
        set(actor + 0x95C, brain), set(hold + 0x20, actor);
        rt::st16(mem(), brain + 0x94, health, 0);
        for (int k = 0; k < calls; ++k) {
            g_c.eax = hold;
            run(0x8BE60, [&] {
                if (takes) rt::st16(mem(), brain + 0x94, uint16_t(rt::ld16(mem(), brain + 0x94, 0) - 1), 0);
                CHECK(!takes || rt::ld16(mem(), brain + 0x94, 0) || health == 1);  // (0 beats him)
            });
        }
        return health - rt::ld16(mem(), brain + 0x94, 0);
    };
    const auto lost = [&](uint32_t damage, uint16_t health) {
        rt::st16(mem(), brain + 0x94, health, 0);
        set(said + 8, damage), set(g_c.esp + 4, said);
        g_c.ebx = brain;
        run(0x23740, [&] { rt::st16(mem(), brain + 0x94, uint16_t(std::max(int(rt::ld16(mem(), brain + 0x94, 0)) - int(word(said + 8)), 0)), 0); });
        CHECK(word(said + 8) == damage);
        return health - rt::ld16(mem(), brain + 0x94, 0);
    };
    CHECK(drained(3, 1) == 0 && drained(1, 1) == 1 && drained(40, 50) == 10 && drained(40, 50, false) == 0);
    CHECK(lost(12, 50) == 3 && lost(1, 1) == 0 && lost(3, 5) == 1 && lost(0, 5) == 0);
    g_s.damage_taken = 0;
    CHECK(taken(30, 5, 1) == 0 && hit(100, 0x22089) == 100 && drained(5, 1) == 0 && lost(10, 5) == 0);
    g_s.damage_taken = 100;
    CHECK(drained(5, 50) == 5 && lost(10, 50) == 10);
    g_s.damage_taken = 25;
    CHECK(hit(100, 0x22089) == 100);  // killed outright
    rt::st16(mem(), actor + 0xCDC, 0, 0), set(actor + 0x93C, 1);
    CHECK(hit(8) == 2);
    g_s.damage_taken = 100;
    CHECK(hit(10) == 10);
    // Less for each defeat in this part (0x506C8C), a quarter at least; not in a challenge (0x4E17C8).
    g_s.defeat_help = 20;
    CHECK(hit(10) == 10);
    set(0x506C8C, 2);
    CHECK(hit(10) == 6 && taken(10, 4, 50) == 24);
    set(0x506C8C, 50);
    CHECK(hit(8) == 2 && host::damage_share(mem(), g_s) == 25);
    g_s.damage_taken = 50;
    CHECK(host::damage_share(mem(), g_s) == 13);
    g_s.damage_taken = 0;
    CHECK(host::damage_share(mem(), g_s) == 0);
    g_s.damage_taken = 100;
    set(0x4E17C8, 3);
    CHECK(hit(10) == 10);
    set(0x4E17C8, 1);
    // The point that beats him counts the defeat within the same call: what is owed stays under one.
    set(0x506C8C, 0), g_s.damage_taken = 90;
    for (int k = 0; k < 4; ++k) {
        rt::st16(mem(), brain + 0x94, 1, 0), set(actor + 0x95C, brain), set(hold + 0x20, actor), g_c.eax = hold;
        run(0x8BE60, [] { rt::st16(mem(), brain + 0x94, uint16_t(rt::ld16(mem(), brain + 0x94, 0) - 1), 0), set(0x506C8C, word(0x506C8C) + 1); });
    }
    g_s.damage_taken = 100, g_s.defeat_help = 0, set(0x506C8C, 0);
    CHECK(taken(10, 1, 50) == 10);
    g_s.damage_dealt = 250;  // the ghouls alone: not the player, a friend or a prisoner
    CHECK(hit(10) == 10);
    set(actor + 0x93C, 0);
    for (const uint32_t kind : {1u, 2u, 4u, 5u, 6u}) {
        rt::st16(mem(), actor + 0xCDC, uint16_t(kind), 0);
        CHECK(hit(10) == (kind == 1 ? 25u : 10u) && hit(100, 0x22089) == 100);
    }
    g_s.damage_dealt = 100;

    run(0x130710, [] {});
    CHECK(get(0x433C14) == 0);
    g_s.show_health = true;
    run(0x130710, [] {});
    CHECK(get(0x433C14) == 2.0f);
    // The heart waiting for the next frame isn't drawn over a message that opens; what a message's next page has is left.
    const auto waiting_after = [](uint32_t from, uint32_t to) {
        set(0x511A10, 4), set(0x4EE1EC, from), set(g_c.esp + 4, to);
        run(0x584D0, [&] { set(0x4EE1EC, to); });
        set(0x4EE1EC, 0);
        return word(0x511A10);
    };
    CHECK(waiting_after(0, 1) == 0 && waiting_after(4, 1) == 4 && waiting_after(1, 2) == 4);
    g_s.show_health = false;
    CHECK(waiting_after(0, 1) == 4);
}

void waiting() {
    clear();
    const auto countdown = [] {
        put(0x506C60, 60);
        for (int i = 0; i < 30; ++i) run(0xF2920, [] { put(0x506C60, get(0x506C60) - get(0x5096C0)); });
        return get(0x506C60);
    };
    CHECK(std::fabs(countdown() - 59) < 0.01f);
    g_s.reaper_time = 400;
    CHECK(std::fabs(countdown() - 59.75f) < 0.01f);

    // A room's time limit (a rule of the room's, told on the stack): it is
    // broken (3) when its seconds are over, and not before.
    const auto limit = [](float seconds) {
        constexpr uint32_t rule = 0x21000;
        put(rule + 0x18, seconds);
        int frames = 0;
        do {
            set(g_c.esp + 4, rule);
            run(0xCFE50, [&] {
                put(rule + 0x18, get(rule + 0x18) - get(0x5096C0));
                g_c.eax = get(rule + 0x18) <= 0 ? 3 : 2;
            });
        } while (++frames < 10000 && g_c.eax != 3);
        return float(frames) * get(0x5096C0);
    };
    CHECK(std::fabs(limit(25) - 100) < 0.2f);
    g_s.reaper_time = 100;
    CHECK(std::fabs(limit(25) - 25) < 0.1f);

    const auto message = [](uint32_t state) {
        set(g_c.esp + 4, state);
        run(0x584D0, [&] {
            if (word(0x4EE1EC) == state) return;
            put(0x4EE1F0, state == 2 ? 3.0f : 0.3f);
            set(0x4EE1EC, state);
        });
        return get(0x4EE1F0);
    };
    g_s.message_time = 200;
    CHECK(message(1) == 0.3f && message(2) == 6.0f && message(2) == 6.0f && message(3) == 0.3f);
    g_s.message_time = 100;
    CHECK(message(2) == 3.0f);

    const auto first_time = [] { run(0xF2BB0, [] { g_c.eax = 1; }); return g_c.eax; };
    CHECK(first_time() == 1);
    g_s.skip_cutscenes = true;
    CHECK(first_time() == 0);
}

void buttons() {
    clear();
    constexpr uint32_t scene = 0x20000;
    set(g_c.esp + 4, scene);
    set(scene + 0x208, 8);
    const auto update = [](bool beat, uint32_t state = 5) {
        set(scene + 0x34, 5);
        put(scene + 0xA8, 0.5f);
        run(0x84960, [&] {
            if (beat) set(scene + 0x208, word(scene + 0x208) - 1), put(scene + 0xA8, 0.8f);
            set(scene + 0x34, state);
        });
        return get(scene + 0xA8);
    };
    CHECK(update(true) == 0.8f);
    g_s.button_time = 200;
    CHECK(update(true) == 1.6f && update(false) == 0.5f && update(true, 8) == 0.8f);

    // The last beat's end: the scene fails unless its flag says it can't,
    // which is on for that call alone.
    g_s.button_time = 100;
    const auto last = [](uint32_t beats) {
        bool cant = false;
        set(scene + 0x34, 5), set(scene + 0x208, beats);
        run(0x84960, [&] { cant = word(0x50EA9C) & 0x8000; });
        return cant;
    };
    set(0x50EA9C, 0x10);
    CHECK(!last(0));
    g_s.button_fail = false;
    CHECK(last(0) && !last(1) && word(0x50EA9C) == 0x10);
    set(0x50EA9C, 0x8010);  // the game's own
    CHECK(last(0) && word(0x50EA9C) == 0x8010);

    const auto pressed = [] { run(0x86A40, [] { g_c.eax = word(0x5122F0); }); return g_c.eax; };
    const auto wrong = [] { run(0x86B30, [] { g_c.eax = 1; }); return g_c.eax; };
    CHECK(pressed() == 0 && wrong() == 1);
    g_s.button_penalty = false;
    CHECK(pressed() == 0 && wrong() == 0);
    g_s.button_penalty = g_s.button_auto = true;
    CHECK(pressed() == 1 && wrong() == 0 && word(0x5122F0) == 0);
}

// What is drawn over the picture, and a scare's red flash.
void screen() {
    clear();
    const auto hidden = [] {
        bool off = false;
        run(0x132290, [&] { off = word(0x50EA9C) & 4; });
        return off;
    };
    set(0x50EA9C, 0x20);
    CHECK(!hidden());
    g_s.show_hud = false;
    CHECK(hidden() && word(0x50EA9C) == 0x20);
    set(0x433BE8, 1);  // the health roulette goes
    CHECK(!hidden());
    set(0x433BE8, 0), set(0x50EA9C, 0x24);  // hidden by a script: stays so
    CHECK(hidden() && word(0x50EA9C) == 0x24);

    constexpr uint32_t name = 0x20000;
    const auto starts = [](std::string_view effect) {
        for (uint32_t i = 0; i <= effect.size(); ++i) rt::st8(mem(), name + i, i < effect.size() ? uint8_t(effect[i]) : uint8_t(0), 0);
        g_c.eax = name;
        run(0x3DF40, [] {});
        return g_c.eax == name;
    };
    constexpr std::string_view flash = "aid_objparams_ghoulies_fx_solidredflash";
    CHECK(starts(flash));
    g_s.scare_flash = false;
    CHECK(!starts(flash) && starts("aid_objparams_ghoulies_fx_solidredflash2") && starts("aid_objparams_ghoulies_fx_solid"));
    g_c.eax = 0;
    run(0x3DF40, [] {});
    CHECK(g_c.eax == 0);
}

// 0x109810's first level with the stick held at one place, by hold_to_shake.
void held() {
    constexpr uint32_t state = 0x20000, stick = 0x21000;
    const auto level = [](float x, auto rate) {
        g_s.frame_rate = rate;
        set(state + 8, 0);
        put(stick, x);
        put(0x5096C0, 1.0f / 60);
        for (int i = 0; i < 20; ++i) {
            set(0x4DEA58, word(0x4DEA58) + 1);
            g_c.esi = state, g_c.eax = stick;
            CHECK(host::time_ui_begin(g_c, 0x109810));
            const float moved = std::fabs(get(state) - x);
            put(state, x);
            put(state + 8, moved > 0.3f ? std::min(get(state + 8) + 0.5f, 1.0f) : std::max(get(state + 8) - 0.1f, 0.0f));
            CHECK(host::time_ui_end(g_c, 0x109810));
        }
        return get(state + 8);
    };
    clear();
    for (const auto rate : {platform::Settings::FrameRate::Original, platform::Settings::FrameRate::Unlimited}) {
        g_s.hold_to_shake = false;
        CHECK(level(1, rate) < 1);
        g_s.hold_to_shake = true;
        CHECK(level(1, rate) == 1 && level(0.3f, rate) < 1);
    }
}

void lights() {
    clear();
    const auto light = [](float flash) {
        CHECK(host::time_ui_begin(g_c, 0x1185E0));
        if (word(0x50E944)) {
            set(0x50E94C, word(0x50E94C) - 1);
            if (int32_t(word(0x50E94C)) <= 0) put(0x50E948, 0.7f), set(0x50E94C, 2);
            flash = get(0x50E948);
        }
        for (uint32_t a = 0x509B3C; a < 0x509B48; a += 4) put(a, flash);
        CHECK(host::time_ui_end(g_c, 0x1185E0));
        return get(0x509B44);
    };
    CHECK(light(0.8f) == 0.8f);
    g_s.steady_lights = true;
    CHECK(near(light(0.8f), 0.2f));
    set(0x50E944, 1);
    for (int i = 0; i < 10; ++i) CHECK(light(0) == 0.85f);
    constexpr uint32_t lamp = 0x30000;
    set(0x509B7C, lamp);
    rt::st8(mem(), lamp + 0x66, 0xC2, 0);
    CHECK(host::time_ui_begin(g_c, 0xFDDA0));
    CHECK(rt::ld8(mem(), lamp + 0x66, 0) == 0x02);
    CHECK(host::time_ui_end(g_c, 0xFDDA0));
    CHECK(rt::ld8(mem(), lamp + 0x66, 0) == 0xC2);
}
}  // namespace

void words() {
    using namespace host;
    const auto value = [](std::string_view tag) { return std::string(tag == "score" ? "120" : tag == "who" ? "Someone:" : ""); };
    CHECK(spoken_message(u"{centre}{who}{sfx X_Y}One  line{linek}and \u00E9 {score} points{end}", value) == "Someone: One line and \xC3\xA9 120 points");
    CHECK(spoken_message(u"No tags\r\nhere ", nullptr) == "No tags here" && spoken_message(u"cut {off", nullptr) == "cut" && spoken_message(u"{end}", value).empty());
    CHECK(spoken_time(65) == "1:05" && spoken_time(600) == "10:00");
    // A bank's name, wherever it stands in memory (the game's are seldom at a
    // multiple of four), none for what isn't a bank or runs out of memory.
    {
        std::vector<uint8_t> ram(0x10100);
        for (const uint32_t at : {0x10000u, 0x10001u, 0x1000Bu, 0x100C8u}) {
            std::fill(ram.begin(), ram.end(), uint8_t(0));
            std::copy_n("SDBK", 4, ram.begin() + at);
            CHECK(sound_bank_name(ram.data(), ram.size(), at).empty());
            std::copy_n("Gzombie", 7, ram.begin() + at + 0x28);
            CHECK(sound_bank_name(ram.data(), ram.size(), at) == "Gzombie" && sound_of(sound_bank_name(ram.data(), ram.size(), at), 0).foe);
            CHECK(sound_bank_name(ram.data(), ram.size(), at + 1).empty() && sound_bank_name(ram.data(), at + 0x30, at).empty());
        }
        CHECK(sound_bank_name(ram.data(), ram.size(), 0).empty());
    }
    const auto is = [](std::string_view bank, uint32_t cue, std::string_view name, bool foe) {
        const SoundOf of = sound_of(bank, cue);
        return of.name == name && of.foe == foe && of.marked;
    };
    CHECK(is("Ggrimreaper", 3, "Grim Reaper", true) && is("Gprops", 7, "Door", false) && is("Gprops", 0, "", false) && is("Gscares", 0, "Telephone", false) && is("Gscares", 5, "Scare", true));
    // Steps are of who takes them, whatever the floor (stone has one cue more); a fall likewise.
    CHECK(is("Gfootstepspider", 14, "Zombie", true) && is("Gfootstepwood", 8, "Imp", true) && is("Gfootstepwood", 16, "Clyde and Jessie", true) && is("Gfootstepstone", 17, "Clyde and Jessie", true));
    CHECK(is("Gbodyimpactwoo", 5, "Spider", true) && is("Gbodyimpactston", 4, "Spider", true) && is("Gfloorimpactsto", 0, "", false));
    // The player's own, the weather, the music and what drips all the while: no mark.
    CHECK(!sound_of("Gfootstepspider", 0).marked && !sound_of("Gfootstepstone", 16).marked && !sound_of("Gfootstepwood", 999).marked && !sound_of("Gboy", 1).marked);
    CHECK(!sound_of("Genvironment", 4).marked && !sound_of("Gprops", 60).marked && !sound_of("Gstreamsditties", 14).marked);
    {
        const SoundOf imp = sound_of("Gimp", 0), door = sound_of("Gprops", 7);
        SoundsShown shown;
        // A third of a second's sound stays a second and a half, turning with the camera, and fades.
        CHECK(shown.next({{1, 90, 0.8f, imp}}, 0, true, 1000).size() == 1);
        auto s = shown.next({}, 30, true, 1400);
        CHECK(s.size() == 1 && near(s[0].azimuth, 60) && s[0].strength < 0.8f && s[0].strength > 0.2f);
        CHECK(shown.next({}, 60, true, 1500).empty() && shown.next({}, 0, true, 2400).size() == 1 && shown.next({}, 0, true, 2500).empty());
        // Ended in view (or where the listener is), it isn't shown for the camera's turning away.
        CHECK(shown.next({{1, 0, 1, door}}, 0, true, 3000).empty() && shown.next({}, 135, true, 3100).empty());
        // Too faint to begin with, not to go on; in view; the player's own.
        CHECK(shown.next({{1, 90, 0.05f, imp}, {2, 20, 1, imp}, {3, 90, 1, sound_of("Gboy", 0)}}, 0, true, 5000).empty());
        CHECK(shown.next({{1, 90, 0.5f, imp}}, 0, true, 5100).size() == 1 && shown.next({{1, 90, 0.01f, imp}}, 0, true, 9000).size() == 1);
        // On a page of the book nothing outlasts its sound.
        CHECK(shown.next({}, 0, false, 9010).empty());
        // One side's imps are one mark, the loudest's; a door comes after foes; no more than kMost.
        s = shown.next({{1, 90, 0.5f, imp}, {2, 100, 0.9f, imp}, {3, -90, 0.4f, imp}, {4, 95, 1, door}}, 0, true, 20000);
        CHECK(s.size() == 3 && s[0].source == 2 && s[1].source == 3 && s[2].source == 4);
        CHECK(shown.next({{1, 170, 0.5f, imp}, {2, -175, 0.9f, imp}}, 0, false, 30000).size() == 1);
        std::vector<SoundHeard> many;
        for (uint32_t k = 0; k < 7; ++k) many.push_back({k + 1, 50.0f + 37.0f * float(k), 0.5f, k % 2 ? imp : door});
        CHECK(shown.next(many, 0, false, 40000).size() == SoundsShown::kMost);
        // A sound that grows faint: its mark in 0.4 s as good as at 60 frames a second at 15, 125 and 250, and at 60 as it was.
        const auto after = [&](uint64_t apart, uint32_t frames) {
            SoundsShown marks;
            float strength = 0;
            for (uint32_t k = 0; k <= frames; ++k) strength = marks.next({{1, 90, k ? 0.05f : 1.0f, imp}}, 0, true, 50000 + k * apart).at(0).strength;
            return strength;
        };
        CHECK(near(after(16, 25), std::pow(0.97f, 25.0f)) && std::fabs(after(67, 6) - std::pow(0.97f, 24.0f)) < 0.01f);
        CHECK(std::fabs(after(8, 50) - std::pow(0.97f, 24.0f)) < 0.01f && std::fabs(after(4, 100) - std::pow(0.97f, 24.0f)) < 0.01f);
    }
    SoundPulses p;
    CHECK(!p.next(0.0f, 90, 10000).left && !p.next(1.0f, 20, 10000).right);  // nothing, or in view
    const auto left = p.next(1.0f, -90, 10000);
    CHECK(left.left && !left.right && !p.next(1.0f, -80, 10500).left);
    const auto behind = p.next(0.5f, 170, 10500);
    CHECK(behind.left && behind.right == behind.left && behind.left < left.left);
    CHECK(p.next(1.0f, 90, 11600).right && !p.next(1.0f, 90, 12000).right && p.next(1.0f, 90, 12600).right);
}

// The game's page read from its place: the settings off, or an address that
// can't be, and nothing is read (what is spoken isn't tried here: no sound).
void pages() {
    clear();
    set(0x4EE208, 0x10), set(0x4EE20C, 0x4F0000);
    g_s.read_messages = true;
    set(g_c.esp + 4, 1);
    run(0x584D0, [] { set(0x4EE1EC, 1); });
    set(0x4EE208, 0x4E61D0), set(0x4EE20C, 0x4E61D0);
    set(0x4EE1EC, 0);
    run(0x584D0, [] { set(0x4EE1EC, 1); });
    CHECK(word(0x4EE1EC) == 1);
    // Kept in words whatever is read aloud: the last ones, each once.
    g_s.read_messages = false;
    const auto page = [](std::u16string_view text) {
        for (uint32_t k = 0; k < text.size(); ++k) rt::st16(mem(), 0x4E61D0 + 2 * k, text[k], 0);
        set(0x4EE20C, 0x4E61D0 + 2 * uint32_t(text.size())), set(0x4EE1EC, 0);
        run(0x584D0, [] { set(0x4EE1EC, 1); });
    };
    CHECK(host::last_messages().empty());
    page(u"{centre}One  line");
    page(u"Another");
    page(u"One line");
    CHECK(host::last_messages() == std::vector<std::string>({"One line", "Another"}));
    CHECK(host::message_shown(mem()) == "One line");
    set(0x4EE1EC, 0);
    CHECK(host::message_shown(mem()).empty());
    // Its page is there with its frame, by its own camera or over a room wiped away; not over a room that shows.
    CHECK(!host::message_page_up(mem()));
    set(0x4EE22C, 0x700000), set(0x4E16A0, 0x4EE230);
    CHECK(!host::message_page_up(mem()));
    for (const uint32_t state : {1u, 2u, 3u, 4u}) {
        set(0x4EE1EC, state);
        CHECK(host::message_page_up(mem()));
    }
    set(0x4E16A0, 0x600000);
    CHECK(!host::message_page_up(mem()));
    set(0x4EE1E0, 2), rt::st8(mem(), 0x4E71D0 + 2 * 0x1002, 1, 0);
    CHECK(host::message_page_up(mem()));
    set(0x4EE22C, 0);
    CHECK(!host::message_page_up(mem()));
    rt::st8(mem(), 0x4E71D0 + 2 * 0x1002, 0, 0), set(0x4EE1E0, 0), set(0x4E16A0, 0), set(0x4EE1EC, 0);
    for (char16_t k = u'a'; k < u'a' + 20; ++k) page(std::u16string(1, k));
    CHECK(host::last_messages().size() == 12 && host::last_messages()[0] == "t");
}

// A message's fades with quick_transitions: a third of the frames, the last
// of each left to the game; shown, it stays as long as before.
void fades() {
    const auto frames = [](uint32_t state, float seconds) {
        set(0x4EE1EC, state), put(0x4EE1F0, seconds);
        int n = 0;
        for (; get(0x4EE1F0) > 0; ++n) {
            CHECK(!host::comfort_begin(g_c, 0x33C80));
            CHECK(get(0x4EE1F0) > 0);
            put(0x4EE1F0, std::max(get(0x4EE1F0) - get(0x5096C0), 0.0f));
        }
        return n;
    };
    clear();
    put(0x5096C0, 1.0f / 64);
    CHECK(frames(1, 0.5f) == 32 && frames(3, 0.5f) == 32);
    g_s.quick_transitions = true;
    CHECK(frames(1, 0.5f) == 11 && frames(3, 0.5f) == 11 && frames(2, 0.5f) == 32);
    set(0x4EE1EC, 1), put(0x4EE1F0, 0.3f), put(0x4312DC, 0.1f);  // the game stands still
    CHECK(!host::comfort_begin(g_c, 0x33C80) && get(0x4EE1F0) == 0.3f);
}

// The second after a room's icons are in their places, with quick_transitions:
// a third of the frames; as long as the game counts nothing, nothing is taken.
void icons() {
    const auto frame = [](bool counts) {
        CHECK(!host::comfort_begin(g_c, 0x33C80));
        if (counts) put(0x506534, std::max(get(0x506534) - get(0x5096C0), 0.0f));
    };
    const auto frames = [&] {
        put(0x506534, 1.0f);
        for (int k = 0; k < 5; ++k) frame(false);  // the icons still fly
        CHECK(get(0x506534) == 1.0f);
        int n = 0;
        for (; get(0x506534) > 0 && n < 100; ++n) frame(true);
        return n;
    };
    clear();
    put(0x5096C0, 1.0f / 64);
    CHECK(frames() == 64);
    g_s.quick_transitions = true;
    CHECK(frames() == 22 && frames() == 22);
    put(0x506534, 0.5f);  // another room's start, or a count that stands still
    for (int k = 0; k < 3; ++k) frame(false);
    CHECK(get(0x506534) > 0.4f);
    const float stood = get(0x506534);
    frame(false);
    CHECK(get(0x506534) == stood);
}

int main() {
    host::use_test_build_tables();
    g_ram = std::make_unique<uint8_t[]>(kRam);
    g_c.mem = g_ram.get();
    g_c.mem_size = kRam;
    host::D3dConfig config;
    config.settings = &g_s;
    host::register_d3d(config);

    speed();
    camera();
    place();
    by_mouse();
    ghouls();
    jolt();
    health();
    waiting();
    buttons();
    screen();
    held();
    lights();
    words();
    pages();
    fades();
    icons();
    CHECK(!host::comfort_begin(g_c, 0x1234) && !host::comfort_end(g_c, 0x1234));

    if (failures) std::fprintf(stderr, "%d check(s) failed\n", failures);
    else std::puts("all comfort tests passed");
    return failures != 0;
}
