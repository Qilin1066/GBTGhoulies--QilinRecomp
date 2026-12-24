// What a report says (trouble.hpp) and what a long frame is put down to
// (long_frames.hpp), without the rest of the runtime.
#include "trouble.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#include "guest.hpp"
#include "host.hpp"
#include "long_frames.hpp"

namespace {
int failures = 0;
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #x); ++failures; } } while (0)
qilin::rt::Context g_context{};
}  // namespace

// What trouble.cpp asks of the runtime.
namespace qilin::rt {
[[noreturn]] void trap(uint32_t, const char*) { std::abort(); }
}  // namespace qilin::rt
namespace qilin::host {
uint64_t frames_shown() { return 1234; }
const char* last_disc_file() { return "bundles/hall.bnl"; }
rt::Context* current_context() { return &g_context; }
}  // namespace qilin::host

int main() {
    using namespace qilin;
    {
        // The game's calls from its stack: only addresses in a function that follow a call, innermost first.
        std::vector<uint8_t> ram(0x10000);
        const auto put32 = [&](uint32_t a, uint32_t v) { std::memcpy(&ram[a], &v, 4); };
        g_context.mem = ram.data(), g_context.mem_size = uint32_t(ram.size());
        rt::g_ram_size = uint32_t(ram.size());
        host::g_guest_function_at = [](uint32_t a) { return a >= 0x1000 && a < 0x3000 ? a & ~0xFFFu : 0u; };
        ram[0x1100] = 0xE8;                                             // call rel32: returns to 0x1105
        ram[0x1200] = 0xFF, ram[0x1201] = 0xD0;                         // call eax: 0x1202
        ram[0x2300] = 0xFF, ram[0x2301] = 0x94, ram[0x2302] = 0x8D;     // call [ebp + ecx*4 + d32]: 0x2307
        ram[0x2400] = 0xFF, ram[0x2401] = 0x30;                         // push [eax]: no call
        const uint32_t stack[] = {0x1105, 0x1106, 0x5005, 0x2000, 0x1202, 0x2402, 0x2307, 0xFFFFFFF0u};
        for (uint32_t k = 0; k < std::size(stack); ++k) put32(0x8000 + 4 * k, stack[k]);
        g_context.esp = 0x8000, g_context.fs_base = 0x9000;
        put32(0x9004, 0x8000 + 4 * uint32_t(std::size(stack)));  // StackBase
        host::g_last_call = "D3DDevice_Swap";
        host::note_event("writing", "a save");
        const std::string report(host::trouble_report());
        CHECK(report.contains("after 1234 frames, last disc file bundles/hall.bnl, last call to the runtime D3DDevice_Swap\n"));
        CHECK(report.contains("    00001105 in 00001000\n    00001202 in 00001000\n    00002307 in 00002000\n"));
        CHECK(!report.contains("00001106") && !report.contains("00002402") && !report.contains("00005005"));
        CHECK(report.contains(" 1234: writing a save\n"));
        // A stack pointer that leads nowhere, and a buffer too small, are only cut short.
        char small[40];
        CHECK(host::describe_calls(small, sizeof small, g_context, 0xFFFFFFF8u, 0) == 0 && host::describe_calls(small, sizeof small, g_context, 0x8000, 0) == sizeof small);
        // The newest events only, in order, each cut to its line.
        for (int k = 0; k < 100; ++k) host::note_event("event", std::to_string(k));
        host::note_event("long", std::string(500, 'x'));
        const std::string later(host::trouble_report());
        CHECK(!later.contains("writing a save") && !later.contains("event 60\n") && later.contains("event 61\n") && later.contains("event 99\n"));
        CHECK(later.find("event 98\n") < later.find("event 99\n") && later.ends_with("x\n") && !later.contains(std::string(120, 'x')));
    }
    {
        using namespace host::long_frames;
        Usual usual;
        Frame f;
        f.total = 16, f.game = 8, f.display_wait = 6, f.gpu_wait = 1, f.worked = 8;
        for (int k = 0; k < 200; ++k) usual.add(f);
        CHECK(usual.frame().total > 15.9 && usual.frame().total < 16.1);
        const auto with = [&](auto change) {
            Frame g = f;
            change(g);
            return cause(g, usual);
        };
        CHECK(with([](Frame& g) { g.total = 60, g.game = 50, g.files = 40; }) == Cause::Files);
        CHECK(with([](Frame& g) { g.total = 60, g.pipelines = 30; }) == Cause::Pipelines);
        CHECK(with([](Frame& g) { g.total = 60, g.textures = 30; }) == Cause::Textures);
        CHECK(with([](Frame& g) { g.total = 60, g.gpu_wait = 40; }) == Cause::Gpu);
        CHECK(with([](Frame& g) { g.total = 20, g.display_wait = 6, g.gpu_wait = 5; }) == Cause::Gpu);  // the display's wait is the usual one
        CHECK(with([](Frame& g) { g.total = 40, g.display_wait = 30; }) == Cause::Display);
        CHECK(with([](Frame& g) { g.total = 80, g.game = 70, g.worked = 62; }) == Cause::Game);
        CHECK(with([](Frame& g) { g.total = 80, g.game = 70, g.worked = 10; }) == Cause::HeldUp);
        CHECK(with([](Frame& g) { g.total = 80, g.game = 70, g.worked = -1; }) == Cause::Game);  // not known
        CHECK(with([](Frame& g) { g.total = 54, g.game = 54, g.pipelines = 37, g.worked = 0; }) == Cause::Pipelines);  // the thread waited for them
        CHECK(with([](Frame& g) { g.total = 80, g.game = 70, g.pipelines = 20, g.worked = 10; }) == Cause::HeldUp);  // they aren't most of it
        CHECK(with([](Frame& g) { g.total = 44, g.game = 4, g.textures = 2; }) == Cause::Presenting);  // (was put down to the textures)
        CHECK(with([](Frame& g) { g.total = 60, g.game = 40; }) == Cause::Game);
        CHECK(with([](Frame& g) { g.total = 34, g.game = 34, g.pictures = 25; }) == Cause::Pictures);  // (was the game's own work, every 60th frame of a run with --dump-every 60)
        CHECK(with([](Frame& g) { g.total = 80, g.game = 72, g.pictures = 62, g.worked = 10; }) == Cause::Pictures);
        // Which frames are long: a picture missed at 60 a second is, at the console's 30 none is before 50 ms.
        CHECK(is_long(33.4, 16.7) && is_long(39.5, 16.7) && !is_long(24, 16.7) && !is_long(17.5, 16.7));
        CHECK(!is_long(45, 33.4) && is_long(66.7, 33.4) && !is_long(66.7, 50));
        CHECK(is_long(18, 6.9) && !is_long(9, 1) && is_long(11, 4) && !is_long(17, 7));
        CHECK(!is_long(40, 0) && is_long(60, 0));
        // The log's lines: 40 a second, 2000 at first, more as the run goes on.
        Budget budget;
        int taken = 0;
        for (int k = 0; k < 100; ++k) taken += budget.take(5.0);
        CHECK(taken == 40 && budget.take_left_out() == 60 && budget.take_left_out() == 0);
        for (int s = 6; s < 400; ++s)
            for (int k = 0; k < 20; ++k) taken += budget.take(s);
        CHECK(taken == 2000);
        CHECK(budget.take(700));
        Tally tally;
        CHECK(tally.text().empty());
        tally.add(Cause::Files, 80), tally.add(Cause::Files, 60), tally.add(Cause::Gpu, 55);
        CHECK(tally.text() == "3 long frames, mostly over: files 2 (the longest 80 ms), the GPU 1 (the longest 55 ms)");
    }
    return failures ? 1 : 0;
}
