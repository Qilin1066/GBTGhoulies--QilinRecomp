// Tests for the fixes in time_world.cpp, on made-up guest memory; no game
// files needed.
#include <bit>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <set>

#include "clock.hpp"
#include "host.hpp"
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

constexpr uint32_t kBeatCamera = 0x84E50, kTimeStep = 0x5096C0, kRandom = 0x54DD7C, kScene = 0x10000, kLeft = kScene + 0xAC;

struct Game {
    std::unique_ptr<uint8_t[]> ram = std::make_unique<uint8_t[]>(0x560000);
    rt::Context c{};
    rt::Mem m{ram.get(), 0x560000};
    float step;

    explicit Game(float s) : step(s) {
        c.mem = ram.get();
        c.mem_size = 0x560000;
        put(kTimeStep, step);
        rt::st32(m, kRandom, 1, 0);
        CHECK(host::time_world_begin(c, kBeatCamera) && host::time_world_end(c, kBeatCamera));  // no jolt: forgets the last game's
    }
    void put(uint32_t a, float v) { rt::st32(m, a, std::bit_cast<uint32_t>(v), 0); }
    float get(uint32_t a) { return std::bit_cast<float>(rt::ld32(m, a, 0)); }

    // A frame of 0x84E50 as the game has it, as far as the jolt goes: the
    // state its random number was drawn from, or 0 without a jolt.
    uint32_t frame() {
        c.eax = kScene;
        CHECK(host::time_world_begin(c, kBeatCamera));
        CHECK(c.eax == kScene);
        uint32_t from = 0;
        if (get(kLeft) > 0) {
            put(kLeft, get(kLeft) - step);
            from = rt::ld32(m, kRandom, 0);
            rt::st32(m, kRandom, from * 0x19660D + 0x3C6EF35F, 0);
        }
        CHECK(host::time_world_end(c, kBeatCamera));
        return from;
    }
    // The random numbers a whole beat draws.
    size_t beat() {
        std::set<uint32_t> drawn;
        put(kLeft, 0.25f);
        while (const uint32_t from = frame()) drawn.insert(from);
        return drawn.size();
    }
};
}  // namespace

int main() {
    host::use_test_build_tables();
    {
        rt::Context c{};
        CHECK(!host::time_world_begin(c, 0x1211E0) && !host::time_world_end(c, 0x1211E0));
    }
    // The console draws one at each of a beat's 8 frames; so does any rate.
    CHECK(Game(1.0f / 30.0f).beat() == 8);
    CHECK(Game(1.0f / 60.0f).beat() == 8);
    CHECK(Game(1.0f / 144.0f).beat() == 8);
    {
        // Every other frame at 60, and the game's own state isn't moved by the others.
        Game g(1.0f / 60.0f);
        g.put(kLeft, 0.25f);
        const uint32_t first = g.frame(), own = rt::ld32(g.m, kRandom, 0);
        CHECK(first == 1 && own != 1);
        CHECK(g.frame() == first && rt::ld32(g.m, kRandom, 0) == own);
        CHECK(g.frame() == own);
        // A new beat draws at once.
        const uint32_t next = rt::ld32(g.m, kRandom, 0);
        g.put(kLeft, 0.25f);
        CHECK(g.frame() == next);
    }
    {
        // At the original frame rate the game does as it did.
        platform::Settings settings;
        settings.frame_rate = platform::Settings::FrameRate::Original;
        auto& config = const_cast<host::D3dConfig&>(host::d3d_config());  // the runtime's own, which register_d3d would set
        config.settings = &settings;
        Game g(1.0f / 60.0f);
        g.put(kLeft, 0.25f);
        const uint32_t first = g.frame();
        CHECK(g.frame() != first);
        config.settings = nullptr;
    }
    {
        // --virtual-time is the console's timing; --virtual-rate the player's, corrections and all.
        host::clock::use_virtual();
        CHECK(host::clock::is_virtual_console());
        CHECK(Game(1.0f / 60.0f).beat() >= 15);  // one a frame
        host::clock::use_virtual(60);
        CHECK(host::clock::is_virtual() && !host::clock::is_virtual_console());
        CHECK(Game(1.0f / 60.0f).beat() == 8);
    }
    if (failures) std::fprintf(stderr, "%d check(s) failed\n", failures);
    else std::puts("all time_world tests passed");
    return failures != 0;
}
