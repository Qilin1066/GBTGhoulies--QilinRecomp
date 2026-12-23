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
    // Held by something: its place is a point of its own by the matrix.
    set(first + 0x197, 0), set(first + 0x88, held), set(held + 8, 1);
    put(first + 0x2B8, 0), put(first + 0x2C8, -34), put(first + 0x2D8, -100);
    seen = marks();
    CHECK(seen.size() == 3 && near(seen[0].y, 0.5f + 0.24f));
    set(first + 0x88, 0);
    g_s.show_hud = false;  // the marks are their own setting
    CHECK(marks().size() == 3);
    for (const uint32_t off : {0x4EE1ECu, 0x4DE9ACu, 0x4E1C34u, 0x51248Cu, 0x50E768u}) {  // a message, a page, a cutscene, the opening shot, held
        const uint32_t was = word(off);
        set(off, 0 + (off != 0x4E1C34));
        CHECK(marks().empty());
        set(off, was);
    }
    set(0x50EA9C, 4);
    CHECK(marks().empty());
    set(0x50EA9C, 0), g_s.mark_ghouls = false;
    CHECK(marks().empty());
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
    constexpr uint32_t brain = 0x20000, actor = 0x21000;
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
    CHECK(hit(10) == 3 && hit(1) == 1 && hit(0) == 0);
    CHECK(hit(100, 0x22089) == 100);  // killed outright
    rt::st16(mem(), actor + 0xCDC, 0, 0), set(actor + 0x93C, 1);
    CHECK(hit(8) == 2);
    g_s.damage_taken = 100;
    CHECK(hit(10) == 10);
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
    CHECK(std::string_view(sound_of("Ggrimreaper").name) == "Grim Reaper" && sound_of("Ggrimreaper").foe && !*sound_of("Gfootstepwood").name);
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
    CHECK(!host::comfort_begin(g_c, 0x1234) && !host::comfort_end(g_c, 0x1234));

    if (failures) std::fprintf(stderr, "%d check(s) failed\n", failures);
    else std::puts("all comfort tests passed");
    return failures != 0;
}
