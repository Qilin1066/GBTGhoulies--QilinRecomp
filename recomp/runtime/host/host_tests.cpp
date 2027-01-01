#include <SDL3/SDL.h>

#include "audio_out.hpp"
#include "sched.hpp"
#include "saves.hpp"
#include "start_up.hpp"
#include "clock.hpp"
#include "disc_image.hpp"
#include <atomic>
#include <chrono>
#include <cmath>
#include <vector>
#include "path.hpp"
#include <thread>
#include "time.hpp"
#include <limits>
// Tests for the runtime's host side; no game files needed.
#include <algorithm>
#include <map>
#include <new>
#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <memory>
#include <cstdio>
#include <string>
#include <utility>

#if !defined(_WIN32)
#include <csignal>
#include <sys/wait.h>
#include <unistd.h>
#else
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include "crypto.hpp"
#include "strf.hpp"
#include "build_line.hpp"
#include "button_pictures.hpp"
#include "short_memory.hpp"
#include "try_again.hpp"
#include "host.hpp"
#include "hud_placement.hpp"
#include "scene_motion.hpp"
#include "sound_log.hpp"
#include "surface_memory.hpp"
#include "test_crash.hpp"
#include "input.hpp"
#include "sharp_textures.hpp"
#include "texture_packs.hpp"
#include "ui/frame_times.hpp"
#include <functional>
#include <random>

using namespace qilin;

namespace qilin::host {
bool warm_disc_wanted(const std::filesystem::path& relative);  // kernel_io.cpp
}

namespace {
int failures = 0;
#define CHECK(cond)                                                                      \
    do {                                                                                 \
        host::test::at_check(__LINE__, #cond);                                           \
        if (!(cond)) {                                                                   \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                  \
        }                                                                                \
    } while (0)

// A guest with 1 MB of RAM for the I/O manager's tests: a bump allocator for
// strings and structures, and stdcall calls into the kernel replacements.
struct Guest {
    std::unique_ptr<uint8_t[]> ram = std::make_unique<uint8_t[]>(0x100000);
    rt::Context c{};
    uint32_t next = 0x1000;
    Guest() {
        std::memset(ram.get(), 0, 0x100000);
        c.mem = ram.get();
        c.mem_size = 0x100000;
    }
    uint32_t alloc(uint32_t n) {
        const uint32_t at = next;
        next = (next + n + 15) & ~15u;
        return at;
    }
    uint32_t u32(uint32_t a) const {
        uint32_t v;
        std::memcpy(&v, ram.get() + a, 4);
        return v;
    }
    void put32(uint32_t a, uint32_t v) { std::memcpy(ram.get() + a, &v, 4); }
    uint32_t bytes(const void* p, uint32_t n) {
        const uint32_t at = alloc(n);
        std::memcpy(ram.get() + at, p, n);
        return at;
    }
    uint32_t object_string(const std::string& s) {  // Length, MaximumLength, Buffer
        const uint32_t buf = bytes(s.c_str(), uint32_t(s.size() + 1)), str = alloc(8);
        const uint16_t len = uint16_t(s.size()), max = uint16_t(s.size() + 1);
        std::memcpy(ram.get() + str, &len, 2);
        std::memcpy(ram.get() + str + 2, &max, 2);
        put32(str + 4, buf);
        return str;
    }
    uint32_t attributes(const std::string& name, uint32_t root = 0) {  // OBJECT_ATTRIBUTES
        const uint32_t oa = alloc(12);
        put32(oa, root);
        put32(oa + 4, object_string(name));
        put32(oa + 8, 0x40);  // OBJ_CASE_INSENSITIVE
        return oa;
    }
    uint32_t call_xdk(const char* fn, std::initializer_list<uint32_t> args) {
        const auto* symbol = host::xdk_symbol(fn);
        CHECK(symbol != nullptr);
        if (!symbol) return UINT32_MAX;
        c.esp = 0xF0000 - 4 * uint32_t(args.size() + 1);
        put32(c.esp, 0x5555);
        uint32_t k = 4;
        for (uint32_t a : args) put32(c.esp + (k += 4) - 4, a);
        rt::call_unlifted(c, symbol->address);
        CHECK(c.ret_to == 0x5555 && c.esp == 0xF0000);
        return c.eax;
    }
    uint32_t call(const char* fn, std::initializer_list<uint32_t> args) {
        const host::KernelExport* e = host::kernel_export(std::string_view(fn));
        c.esp = 0xF0000 - 4 * uint32_t(args.size() + 1);
        put32(c.esp, 0x5555);
        uint32_t k = 4;
        for (uint32_t a : args) put32(c.esp + (k += 4) - 4, a);
        rt::call_unlifted(c, host::kernel_addr(e->ordinal));
        CHECK(c.ret_to == 0x5555 && c.esp == 0xF0000);  // stdcall: every argument popped
        return c.eax;
    }
};

// A folder of this run's own under the system's temporary one, for the
// tests' scratch files: two runs at once (several build folders, ctest -j)
// shared fixed names there and removed each other's files mid-test.
// Removed, with what the tests left in it, as main ends.
const std::filesystem::path& scratch() {
    static const std::filesystem::path folder = [] {
        std::random_device random;
        auto f = std::filesystem::temp_directory_path() / strf("qilin_host_tests-%08x%08x", unsigned(random()), unsigned(random()));
        std::filesystem::create_directories(f);
        return f;
    }();
    return folder;
}

uint32_t g_seen = 0;
std::vector<uint32_t> g_io_completion;  // the scheduler test's user APC routine calls
void fake_create_file(rt::Context& c) {  // stdcall, two arguments: returns their sum
    g_seen = host::arg(c, 0) + host::arg(c, 1);
    host::ret(c, g_seen, 8);
}

// The scheduler by the host's clock (the tests below run it on virtual time): a process of its own.
int real_time_tests() {
    host::use_test_build_tables();
    host::register_kernel();
    Guest g;
    const host::MemoryMap map{uint32_t(g.c.mem_size)};
    host::set_memory_map(map);
    host::vm().init(g.ram.get(), 0x10000, 0x80000);
    host::init_main_thread(g.c, map.kpcr(), map.kthread(), map.stack_top(), 0x10000, 0);
    host::sched::init_main(g.c, map.kthread(), [](rt::Context&, uint32_t, std::initializer_list<uint32_t>) {});
    // The clock's thread rests while no guest thread has the processor, not a
    // look each millisecond; KeTickCount is right as soon as one has it again,
    // and goes on.
    {
        const uint32_t ticks = g.alloc(4);
        host::sched::set_data_export(156, ticks);  // KeTickCount
        const auto now = [] { return std::chrono::steady_clock::now(); };
        host::sched::sleep_until(now() + std::chrono::milliseconds(30));
        uint64_t looked = 0;
        for (int tries = 0; tries < 3 && !(looked >= 1 && looked <= 30); ++tries) {  // (a busy computer can spoil one; a clock that looks each millisecond fails them all)
            const uint32_t first = g.u32(ticks);
            const auto from = now();
            const uint64_t looks = host::sched::clock_looks();
            host::sched::sleep_until(from + std::chrono::milliseconds(400));
            looked = host::sched::clock_looks() - looks;
            CHECK(g.u32(ticks) - first >= 399);
        }
        if (!(looked >= 1 && looked <= 30)) std::printf("the clock's thread looked %llu times in 400 ms\n", static_cast<unsigned long long>(looked));
        CHECK(looked >= 1 && looked <= 30);  // (400 before)
        const uint32_t held = g.u32(ticks);
        for (int k = 0; k < 1000 && g.u32(ticks) - held < 20; ++k) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        CHECK(g.u32(ticks) - held >= 20);  // this thread has the processor: the ticks go on by themselves
    }
#if defined(_WIN32)
    // A graphics driver sends the window a message from the render thread and
    // waits for its answer, the game's thread keeps the processor waiting for
    // that thread, and the window's thread waits for the processor: it answers
    // from there.
    {
        static HWND window = nullptr;
        static std::atomic<int> answered{-1};
        window = CreateWindowExW(0, L"STATIC", L"window", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
        CHECK(window != nullptr);
        host::sched::init_main_call_for_tests([](rt::Context&, uint32_t, std::initializer_list<uint32_t>) {
            std::thread([] {
                int length = 0;
                for (int k = 0; k < 3; ++k) {
                    DWORD_PTR said = 0;
                    if (SendMessageTimeoutW(window, WM_GETTEXTLENGTH, 0, 0, SMTO_NORMAL, 3000, &said)) length += int(said);
                }
                answered = length;
            }).join();
        });
        CHECK(g.call("PsCreateSystemThreadEx", {g.alloc(4), 0, 0, 0, 0, 0x12340000, 0, 0, 0, 0}) == 0);
        const auto from = std::chrono::steady_clock::now();
        while (answered < 0 && std::chrono::steady_clock::now() - from < std::chrono::seconds(20))
            host::sched::sleep_until(std::chrono::steady_clock::now() + std::chrono::milliseconds(10));
        const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - from).count();
        if (answered != 18 || took >= 2000) std::printf("the window's messages: %d answered in %lld ms\n", answered / 6, static_cast<long long>(took));
        CHECK(answered == 18 && took < 2000);
        DestroyWindow(window);
    }
#endif
    if (!failures) std::printf("real-time scheduler tests passed\n");
    std::fflush(stdout);
    std::_Exit(failures != 0);  // (the clock's thread is still running)
}
}  // namespace

int main(int argc, char** argv) {
    host::test::tell_crashes();
    if (argc > 1 && std::string_view(argv[1]) == "--real-time") return real_time_tests();
    if (argc > 1 && std::string_view(argv[1]) == "--failed-check") {  // (this program again: see below)
        host::use_test_build_tables();
        host::register_kernel();
        Guest g;
        host::note_guest_message("a check failed");
        g.call("DbgBreakPoint", {});
        std::_Exit(0);
    }
    if (argc > 1 && std::string_view(argv[1]) == "--fall") {  // (and again)
#if defined(_WIN32)
        SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);  // meant to fall: no box of Windows', and no wait for its report
#endif
        const volatile uintptr_t nowhere = 16;
        CHECK(nowhere == 16);
        *reinterpret_cast<volatile int*>(nowhere) = 1;
        std::_Exit(0);
    }
#if !defined(QILIN_TEST_ASAN)  // (which reports falls itself)
    // A fall of this program names the check it had come to (test_crash.hpp).
    {
#if defined(_WIN32)
        std::FILE* const f = _popen((std::string("\"\"") + argv[0] + "\" --fall 2>&1\"").c_str(), "r");
#else
        std::FILE* const f = popen((std::string("'") + argv[0] + "' --fall 2>&1").c_str(), "r");
#endif
        std::string said;
        char part[256];
        while (f && std::fgets(part, sizeof part, f)) said += part;
#if defined(_WIN32)
        CHECK(f && _pclose(f) != 0);
        CHECK(said.find("exception C0000005 on the tests' own thread") != std::string::npos);
#else
        CHECK(f && pclose(f) != 0);
#endif
        CHECK(said.find("the test fell at or after its checks in lines ") != std::string::npos && said.find(": nowhere == 16") != std::string::npos);
    }
#endif
    // The game's own failed check (DbgBreakPoint) stops the run with its caller and its last message.
    {
#if defined(_WIN32)
        std::FILE* const f = _popen((std::string("\"\"") + argv[0] + "\" --failed-check 2>&1\"").c_str(), "r");
#else
        std::FILE* const f = popen((std::string("\"") + argv[0] + "\" --failed-check 2>&1").c_str(), "r");
#endif
        CHECK(f != nullptr);
        std::string text;
        char buf[256];
        while (f && std::fgets(buf, sizeof buf, f)) text += buf;
#if defined(_WIN32)
        if (f) _pclose(f);
#else
        if (f) pclose(f);
#endif
        CHECK(text.find("called from 00005555); its last message: a check failed") != std::string::npos);
    }
    // No lifted build here: the replacements find made-up addresses for what they look up.
    host::set_build_tables({}, {}, true);
    CHECK(host::layout_address(0x5096C0) == 0x509370);
    CHECK(host::device_offset(0x790) == 0x794 && host::device_offset(0xED0) == 0xEE0);
    host::use_test_build_tables();
    CHECK(host::layout_address(0x5096C0) == 0x5096C0 && host::device_offset(0x790) == 0x790);
    {   // What the renderer left out for want of memory: tried one at a time, ever later, told once.
        host::TryAgain a;
        const auto yes = [](uint32_t) { return true; };
        const auto no = [](uint32_t) { return false; };
        a.left_out(4 | 8, 0);
        CHECK(a.to_tell(4 | 8) == (4 | 8) && a.pictures_wait() && !a.due(9, 100, yes));
        CHECK(!a.due(10, 101, no) && !a.pictures_wait() && a.due(12, 102, yes) == 4);  // (no room by the driver: not even tried)
        a.left_out(4, 12.1);
        CHECK(!a.to_tell(4) && !a.pictures_wait() && !a.due(31, 200, yes) && a.due(33, 201, yes) == 8);  // twice as long, and the next one's turn
        CHECK(!a.due(33.1, 205, yes) && !a.due(33.2, 213, yes) && a.take_back() == 8 && a.due(34.3, 214, yes) == 4);
        CHECK(!a.due(35, 226, yes) && a.take_back() == 4 && !a.out() && !a.pictures_wait());
        a.left_out(4, 36);  // back for a moment only: later again, and not told
        CHECK(!a.to_tell(4) && !a.due(75, 300, yes) && a.due(77, 301, yes) == 4);
        for (int k = 0; k < 9; ++k) a.left_out(4, 77);
        CHECK(!a.due(376, 400, yes) && a.due(378, 401, yes) == 4);  // five minutes at the most
        a.left_out(4, 378), a.unwanted(4);
        CHECK(!a.out() && !a.due(9999, 500, yes) && a.to_tell(4) == 4);
    }
    {   // An allocation refused: first the reserve, and what is only made ahead fails at once.
        const std::new_handler before = std::get_new_handler();
        host::watch_memory();
        CHECK(!host::take_short());
        const std::new_handler refused = std::get_new_handler();
        const auto throws = [&] {
            try {
                refused();
                return false;
            } catch (const std::bad_alloc&) {
                return true;
            }
        };
        {
            const host::MayFail ahead;
            CHECK(throws() && !host::take_short());
        }
        CHECK(!throws() && host::take_short() && !host::take_short());
        std::set_new_handler(before);
    }
    {   // --list-saves with a save whose file is dated before 1970: on Windows the listing ended the program.
        const std::filesystem::path data = scratch() / "old-save", save = data / "partition1" / "UDATA" / "4d530053" / "000000000001";
        std::filesystem::create_directories(save);
        std::ofstream(save / "progress.xsv", std::ios::binary) << "x";
        std::error_code ec;
        std::filesystem::last_write_time(save / "progress.xsv", std::filesystem::file_time_type::clock::now() - std::chrono::hours(24 * 365 * 70), ec);
        CHECK(!ec);
        CHECK(host::run_saves_command({host::SavesCommand::What::List, {}}, data) == 0);
    }
    {   // --import-saves: a console's saves, signed with its own key, are refused, and what is there stays; beside one of the runtime's they go in.
        using What = host::SavesCommand::What;
        const std::filesystem::path data = scratch() / "import-to", from = scratch() / "import-from";
        const auto put = [](const std::filesystem::path& root, const char* save, uint8_t key, char fill) {
            const std::filesystem::path folder = root / "partition1" / "UDATA" / "4d530053" / save;
            std::filesystem::create_directories(folder);
            std::string bytes(1004, fill);
            std::array<uint8_t, 16> k{};
            k[0] = key;
            const auto sign = host::hmac_sha1(k.data(), k.size(), reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size());
            bytes.append(sign.begin(), sign.end());
            std::ofstream(folder / "progress.xsv", std::ios::binary) << bytes;
        };
        const auto holds = [&](const char* save) {
            std::ifstream in(data / "partition1" / "UDATA" / "4d530053" / save / "progress.xsv", std::ios::binary);
            return char(in.get());
        };
        put(data, "000000000001", 0, 'a');
        put(from, "000000000001", 7, 'b');
        CHECK(host::run_saves_command({What::Import, utf8_path(from)}, data) == 1 && holds("000000000001") == 'a');
        put(from, "000000000002", 0, 'c');
        CHECK(host::run_saves_command({What::Import, utf8_path(from)}, data) == 0 && holds("000000000001") == 'b' && holds("000000000002") == 'c');
    }
    // A texture's level let go leaves the texture's memory (a dying imp's
    // shadow stays on the GPU); a texture, a depth surface with memory of its
    // own and a vertex buffer free theirs.
    CHECK(!host::destroy_frees_data(0x01050000));
    CHECK(host::destroy_frees_data(0x01040000) && host::destroy_frees_data(0x81050000) && host::destroy_frees_data(0x01000000));
    {
        constexpr uint32_t camera = 0x1000, active = 0x2000, cap = 0x3000;
        host::set_build_tables({}, {{"active camera", active}, {"projection depth cap", cap}});
        auto ram = std::make_unique<uint8_t[]>(0x4000);
        rt::Context c{};
        c.mem = ram.get();
        c.mem_size = 0x4000;
        const rt::Mem m{c.mem, c.mem_size};
        rt::st32(m, active, camera, 0);
        rt::st32(m, cap, std::bit_cast<uint32_t>(5000.0f), 0);
        rt::st32(m, camera + 0x2C, std::bit_cast<uint32_t>(15.0f), 0);
        rt::st32(m, camera + 0x30, std::bit_cast<uint32_t>(8000.0f), 0);
        host::camera_distance_begin(c, 16);
        CHECK(std::bit_cast<float>(rt::ld32(m, camera + 0x30, 0)) == 80000.0f);
        CHECK(std::bit_cast<float>(rt::camera_far_limit(m, cap, 0)) == 80000.0f);
        CHECK(std::bit_cast<float>(rt::ld32(m, cap, 0)) == 5000.0f);
        host::camera_distance_end(c);
        CHECK(std::bit_cast<float>(rt::ld32(m, camera + 0x30, 0)) == 5000.0f);
        CHECK(std::bit_cast<float>(rt::ld32(m, cap, 0)) == 5000.0f);
    }
    host::use_test_build_tables();
    // The projected shadows' fixes (game_fixes.cpp), as the lifted functions call them.
    {
        auto ram = std::make_unique<uint8_t[]>(0x560000);
        rt::Context c{};
        c.mem = ram.get();
        c.mem_size = 0x560000;
        const rt::Mem m{c.mem, c.mem_size};
        const auto put = [&](uint32_t a, float v) { rt::st32(m, a, std::bit_cast<uint32_t>(v), 0); };
        const auto get = [&](uint32_t a) { return std::bit_cast<float>(rt::ld32(m, a, 0)); };
        constexpr uint32_t casters = 0x509C20, count = 0x50D71C, limit = 0x50D720, alpha = 0x50D763, random = 0x54DD7C;
        const auto actor = [](uint32_t i) { return 0x10000u + 0x1000u * i; };
        put(0x5096C0, 1.0f / 60.0f);
        rt::st32(m, 0x509B74, 1, 0);  // the lights eased
        rt::st8(m, alpha, 80, 0);
        rt::st32(m, limit, 2, 0);     // a level's own limit
        c.esp = 0x8000;
        // A frame's casters, at these distances: 0x1211E0's calls around each.
        const auto frame = [&](std::initializer_list<float> distances) {
            rt::st32(m, count, 0, 0);
            uint32_t i = 0;
            for (const float d : distances) {
                const uint32_t a = actor(i);
                rt::st32(m, a + 0x30C, 1, 0);
                c.eax = a;
                CHECK(host::shadow_fix_begin(c, 0x1211E0));
                rt::st8(m, a + 0x330, 1, 0);
                CHECK(host::shadow_fix_begin(c, 0x121160));
                c.xmm[0].u[0] = std::bit_cast<uint32_t>(d * d);
                CHECK(host::shadow_fix_end(c, 0x121160));
                rt::st32(m, casters + 0x25C * i, a, 0);
                put(casters + 0x25C * i + 0x1D4, d * d);
                rt::st32(m, count, ++i, 0);
                CHECK(host::shadow_fix_end(c, 0x1211E0));
            }
            CHECK(host::shadow_fix_begin(c, 0xFE480) && host::shadow_fix_end(c, 0xFE480));
            CHECK(rt::ld32(m, limit, 0) == 2);
        };
        // The alpha the caster at a place in the list is drawn with, and the game's after it.
        const auto drawn = [&](uint32_t i) {
            rt::st32(m, c.esp + 4, i, 0);
            CHECK(host::shadow_fix_begin(c, 0xFE5A0) && host::shadow_fix_end(c, 0xFE5A0));
            const uint8_t with = rt::ld8(m, alpha, 0);
            c.eax = 1, c.ecx = 0;
            CHECK(host::shadow_fix_begin(c, 0x64820) && host::shadow_fix_end(c, 0x64820));
            CHECK(rt::ld8(m, alpha, 0) == 80);
            return with;
        };
        // The two nearest, in their order; the third goes without.
        frame({100.0f, 60.0f, 90.0f});
        CHECK(rt::ld32(m, count, 0) == 2 && rt::ld32(m, casters, 0) == actor(1) && rt::ld32(m, casters + 0x25C, 0) == actor(2));
        CHECK(drawn(0) == 80 && drawn(1) == 80);
        // One barely nearer doesn't take a shadow; the list drawn again is the same.
        frame({88.0f, 60.0f, 90.0f});
        CHECK(rt::ld32(m, count, 0) == 2 && rt::ld32(m, casters + 0x25C, 0) == actor(2));
        CHECK(host::shadow_fix_begin(c, 0xFE480) && host::shadow_fix_end(c, 0xFE480));
        CHECK(rt::ld32(m, count, 0) == 2 && rt::ld32(m, casters + 0x25C, 0) == actor(2));
        // One a good deal nearer does: its shadow fades in, the other's out.
        frame({70.0f, 60.0f, 90.0f});
        CHECK(rt::ld32(m, count, 0) == 3 && rt::ld32(m, casters + 0x25C, 0) == actor(0));
        CHECK(drawn(0) == 80 && drawn(1) > 0 && drawn(1) < 20 && drawn(2) > 60 && drawn(2) < 80);
        for (int i = 0; i < 20; ++i) frame({70.0f, 60.0f, 90.0f});
        CHECK(rt::ld32(m, count, 0) == 2 && drawn(1) == 80);
        // Near the distance shadows end at, one is faint.
        frame({70.0f, 315.0f});
        CHECK(drawn(0) == 80 && drawn(1) == 40);
        // Furniture is tested for a shadow where it is, not where it stood when
        // its room loaded, and only for the time of the test.
        {
            constexpr uint32_t room = 0x40000, thing = 0x50000;
            rt::st32(m, 0x50E374, room, 0), rt::st32(m, 0x50E384, 1, 0), rt::st32(m, room + 0x950, thing, 0);
            for (const uint32_t matrix : {thing + 0x130, thing + 0xB0})
                for (uint32_t k = 0; k < 4; ++k) put(matrix + 20 * k, 1.0f);
            for (uint32_t k = 0; k < 3; ++k) put(thing + 0x130 + 48 + 4 * k, -10.0f), put(thing + 0x1B0 + 4 * k, 12.0f);  // loaded at 10
            put(thing + 0xB0 + 48, 200.0f);  // moved to 200, 0, 0
            for (const uint8_t movable : {uint8_t(1), uint8_t(0)}) {
                rt::st8(m, c.esp + 0x14, movable, 0);
                c.eax = 1, c.ecx = 0;
                CHECK(host::shadow_fix_begin(c, 0x64820));
                CHECK(get(thing + 0x1B0) == (movable ? 202.0f : 12.0f) && get(thing + 0x1B4) == (movable ? 2.0f : 12.0f));
                CHECK(host::shadow_fix_end(c, 0x64820));
                CHECK(get(thing + 0x1B0) == 12.0f && get(thing + 0x1B4) == 12.0f);
            }
            rt::st32(m, 0x50E374, 0, 0);
        }
        // At 60 frames a second a flame throws the light off at every other draw.
        const auto thrown = [&](uint32_t game) {
            rt::st32(m, random, game, 0);
            c.eax = actor(9);
            rt::st32(m, c.eax + 0x30C, 1, 0);
            host::shadow_fix_begin(c, 0x1211E0);
            const uint32_t used = rt::ld32(m, random, 0);
            rt::st8(m, actor(9) + 0x330, 1, 0);
            host::shadow_fix_end(c, 0x1211E0);
            CHECK(rt::ld32(m, random, 0) == game);
            return used;
        };
        CHECK(thrown(1) == 1 && thrown(2) == 1 && thrown(3) == 3 && thrown(4) == 3);
        // An update's tenth of the way is made this step's share of it.
        put(actor(9) + 0x324, 10.0f);
        put(actor(9) + 0x318, 1.0f);
        thrown(5);
        CHECK(std::fabs(get(actor(9) + 0x318) - 10.0f * (1.0f - std::sqrt(0.9f))) < 1e-4f);
        // One moved across the room gets its light at once (the game's flag of a first draw).
        put(actor(9) + 8, 500.0f);
        c.eax = actor(9);
        host::shadow_fix_begin(c, 0x1211E0);
        CHECK(rt::ld8(m, actor(9) + 0x330, 0) == 0);
        host::shadow_fix_end(c, 0x1211E0);

        // What a capture says of the casters; a count past the list's end isn't followed.
        for (uint32_t i = 0; i < 2; ++i) {
            const uint32_t entry = casters + 0x25C * i;
            for (uint32_t k = 0; k < 3; ++k) put(entry + 0x08 + 4 * k, float(100 * i + k));
            put(entry + 0x1D4, float((i + 3) * (i + 3)));
            rt::st32(m, entry + 0x1D8, i, 0), rt::st8(m, 0x50D724 + i, uint8_t(i), 0);
        }
        rt::st32(m, count, 2, 0);
        const std::string said = host::shadow_report(c);
        CHECK(said.starts_with("2 drawn, limit 2, 2 added"));
        CHECK(said.contains("caster 0 order=0 at=(0.00 1.00 2.00)") && said.contains("distance=3.0 movable=0"));
        CHECK(said.contains("caster 1 order=1 at=(100.00 101.00 102.00)") && said.contains("distance=4.0 movable=1"));
        rt::st32(m, count, 0xFFFFFFFFu, 0);
        CHECK(host::shadow_report(c).contains("caster 24 ") && !host::shadow_report(c).contains("caster 25 "));
    }
    // The build's line (build_line.hpp), the log's first: the game, the
    // project's version, the system and processor; made by the first call.
    {
        host::announce_build("Test Game");
        const std::string line = std::string("Test Game QilinRecomp ") + QILIN_VERSION + " (" + qilin::kBuildSystem + " " +
                                 qilin::kBuildProcessor + ")";
        CHECK(qilin::g_build_line == line && qilin::g_build_line_size == line.size());
        CHECK(!line.contains("unknown"));
        host::announce_build("Another Game");
        CHECK(qilin::g_build_line == line);
    }
    // NT timeout conversion: absolute system times and extreme relative waits.
    {
        namespace t = host::time;
        CHECK(t::interval_ticks(-7, 100) == 7);
        CHECK(t::interval_ticks(INT64_MIN, 100) == (uint64_t{1} << 63));
        CHECK(t::interval_ticks(99, 100) == 0);
        CHECK(t::interval_ticks(107, 100) == 7);
        CHECK(t::add(UINT64_MAX - 1, 10) == UINT64_MAX);
        const auto now = t::Clock::time_point{} + std::chrono::seconds(1);
        CHECK(t::deadline(now, 0) == now);
        CHECK(t::deadline(now, 10) == now + std::chrono::nanoseconds(1000));
        CHECK(t::deadline(now, uint64_t{1} << 63) == t::Clock::time_point::max());
        CHECK(t::deadline(t::Clock::time_point::max() - std::chrono::nanoseconds(50), 1) == t::Clock::time_point::max());
        CHECK(t::next_period(100, 100, 1550) == 1600);
        CHECK(t::next_period(100, 100, 100) == 200);
        CHECK(t::next_period(100, 100, 50) == 100);
        CHECK(t::next_period(UINT64_MAX - 10, 100, UINT64_MAX - 5) == UINT64_MAX);
    }

    // Exercise the timer API with real guest structures, without starting a
    // scheduler clock thread. Absolute system due times become elapsed times.
    {
        Guest guest;
        const auto timer = guest.alloc(0x28);
        const auto before = host::sched::interrupt_time();
        const auto due = uint64_t(host::clock::system_time()) + 10000000;
        CHECK(host::sched::set_timer(guest.c, timer, int64_t(due), 0, 0) == 0);
        const uint64_t stored = uint64_t(guest.u32(timer + 0x10)) | (uint64_t(guest.u32(timer + 0x14)) << 32);
        CHECK(stored >= before && stored <= host::sched::interrupt_time() + 10000000);
        CHECK(guest.ram[timer + 3] == 1);
        CHECK(host::sched::cancel_timer(guest.c, timer));
        CHECK(guest.ram[timer + 3] == 0 && !host::sched::cancel_timer(guest.c, timer));
        CHECK(host::sched::set_timer(guest.c, timer, INT64_MIN, 0, 0) == 0);
        CHECK(host::sched::cancel_timer(guest.c, timer));
    }

    // The kernel export table: names, argument sizes, data exports, fastcall.
    const host::KernelExport* e = host::kernel_export(190);
    CHECK(e && std::string(e->name) == "NtCreateFile" && e->arg_bytes == 36 && !e->data);
    e = host::kernel_export(156);
    CHECK(e && std::string(e->name) == "KeTickCount" && e->data);
    e = host::kernel_export(160);
    CHECK(e && std::string(e->name) == "KfRaiseIrql" && e->fastcall);
    CHECK(host::kernel_export(0) == nullptr && host::kernel_export(4000) == nullptr);
    CHECK(host::describe(host::kernel_addr(190)) == "kernel NtCreateFile (ordinal 190)");
    // qilin_run --press: scripted controller presses.
    {
        std::string why;
        CHECK(host::set_input_script("2300:start/10,2700:a+up,10:rt/1,20:lu+rl/30", &why));
        CHECK(!host::set_input_script("2300:jump", &why) && why.find("jump") != std::string::npos);
        CHECK(!host::set_input_script("start", &why));
        CHECK(!host::set_input_script("5:a/0", &why));
        CHECK(!host::set_input_script("5:", &why));
        CHECK(!host::set_input_script("5:a,", &why) && !why.empty());
        CHECK(!host::set_input_script("5:a+/2", &why) && !why.empty());
        CHECK(!host::set_input_script("5:unknown", nullptr));
        CHECK(host::set_input_script("5:a+up/2", &why) && why.empty());
        // Held for the frames named, on port 1 only, over what the controller does.
        const unsigned f = unsigned(host::frames_shown());
        CHECK(host::set_input_script(strf("%u:a+up/2,%u:lu/3", f, f + 1), &why) && host::scripted_ports() == 1);
        platform::PadState pad;
        pad.analog[platform::kPadB] = 200;
        platform::PadState s = host::with_script(0, pad);  // the script's first frame
        CHECK(s.connected && s.analog[platform::kPadA] == 255 && s.analog[platform::kPadB] == 200 && (s.buttons & platform::kPadUp) && s.thumbs[1] == 0);
        CHECK(!host::with_script(1, pad).connected && host::with_script(1, pad).analog[platform::kPadA] == 0);
        host::frame_shown();
        host::frame_shown();
        s = host::with_script(0, pad);  // its third
        CHECK(s.analog[platform::kPadA] == 0 && !(s.buttons & platform::kPadUp) && s.thumbs[1] == 32767);
        CHECK(host::set_input_script("", &why) && host::scripted_ports() == 0);  // none: no scripted controller
        // "scene:": in frames of a scene visited (--visit), so nothing is pressed while none runs.
        CHECK(host::set_input_script("scene:0:a/4000000000", &why) && host::scripted_ports() == 1);
        s = host::with_script(0, pad);
        CHECK(s.connected && s.analog[platform::kPadA] == 0 && host::scene_tour_frame_number() == UINT64_MAX);
        CHECK(!host::set_input_script("scene:start", &why));
        CHECK(host::set_input_script("", &why));
        // --devices: what a real controller, keys and a mouse would do, over platform::Input.
        for (const char* bad : {"", "a", "5:", "5:a,", "5:a+/2", "5:a/0", "5:a.50", "5:lu.0", "5:lu.101", "5:5.a", "5:key.Nokey", "5:mouse.top", "5:move.3", "5:wheel.left", "2@5:a", "scene:0@5:a", "ms:"})
            CHECK(!host::set_device_script(bad, &why) && !why.empty() && !host::device_script_on());
        CHECK(host::set_device_script("scene:30:lu.50+2.lt.40/60,2@90:key.Left Shift+mouse.left,95:move.-30.5+wheel.up,99:2.gone/9,120:asked+other", &why) && host::device_script_on());
        CHECK(!host::set_device_script("jump", &why) && !host::device_script_on());
        // --visit's list, from the scripts of an extracted disc.
        const std::filesystem::path disc = scratch() / "visit-disc";
        std::filesystem::create_directories(disc / "bundles" / "aid_script");
        CHECK(!host::set_scene_tour("all", disc, &why) && why.find("extracted") != std::string::npos);
        for (const char* n : {"ghoulies_chapter1_scene1.bnl", "ghoulies_chapter1_scene10.bnl", "test_dialogs.bnl"})
            std::ofstream(disc / "bundles" / "aid_script" / n) << "x";
        CHECK(!host::set_scene_tour("", disc, &why) && !why.empty());
        CHECK(!host::set_scene_tour("chapter9", disc, &why) && why.find("chapter9") != std::string::npos);
        for (const char* bad : {"chapter1/", "chapter1/0", "chapter1/-5", "chapter1/9x", "chapter1,,test"})
            CHECK(!host::set_scene_tour(bad, disc, &why));
        CHECK(host::scripted_ports() == 0);  // (a list refused leaves no controller)
        CHECK(host::set_scene_tour("chapter1_scene10/60,test,all", disc, &why) && host::scripted_ports() == 1);
        CHECK(host::set_input_script("", &why) && host::scripted_ports() == 0);
        std::error_code gone;
        std::filesystem::remove_all(disc, gone);
    }
    host::set_regions({{0x11000, 0x14A840, "game"}});
    CHECK(host::describe(0x12345) == "game code at 00012345");

    // A registered replacement runs through rt::call_unlifted with stdcall
    // conventions: arguments from the stack, ret pops them and the return address.
    auto ram = std::make_unique<uint8_t[]>(0x10000);
    rt::Context c{};
    c.mem = ram.get();
    c.mem_size = 0x10000;
    c.esp = 0x8000 - 12;
    const uint32_t frame[3] = {0x1234u, 40u, 2u};  // return address, then the arguments
    std::memcpy(ram.get() + c.esp, frame, sizeof frame);
    host::register_hle(host::kernel_addr(190), "NtCreateFile", fake_create_file);
    CHECK(host::hle_count() == 1);
    rt::call_unlifted(c, host::kernel_addr(190));
    CHECK(g_seen == 42 && c.eax == 42 && c.ret_to == 0x1234u && c.esp == 0x8000);
    // The same from a stub, which keeps what it found: the second call too,
    // and one after the replacement was registered again (its node is the same).
    {
        rt::UnliftedSite site{host::kernel_addr(190)};
        for (int k = 0; k < 3; ++k) {
            if (k == 2) host::register_hle(host::kernel_addr(190), "NtCreateFile", [](rt::Context& x) { x.eax = 7; });
            c.eax = 0;
            c.esp = 0x8000 - 12;
            rt::call_unlifted(c, site);
            CHECK(k == 2 ? c.eax == 7 : c.eax == 42 && c.ret_to == 0x1234u && c.esp == 0x8000);
            CHECK(site.known.load() != nullptr);
        }
        host::register_hle(host::kernel_addr(190), "NtCreateFile", fake_create_file);
        c.esp = 0x8000;
    }

    // Bink caches the probe and applies its disable flag at the lifted build's addresses.
    {
        constexpr uint32_t probe = 0x2000, cache = 0x4000, enabled = 0x5000;
        host::set_build_tables({}, {{"Bink MMX probe", probe}, {"Bink MMX cache", cache}, {"Bink MMX switch", enabled},
                                    {"QueryPerformanceCounter", 0x2100}, {"OutputDebugStringA", 0x2200}});
        host::register_xapi();
        const rt::Mem m{c.mem, c.mem_size};
        rt::st32(m, cache, 0xFFFFFFFFu, 0);
        for (const uint32_t flags : {0u, 0x40000u}) {
            c.esp = 0x8000;
            rt::st32(m, c.esp, 0x1234, 0);
            rt::st32(m, c.esp + 4, flags, 0);
            rt::call_unlifted(c, probe);
            CHECK(c.eax == 1 && c.ret_to == 0x1234u && c.esp == 0x8004);
            CHECK(rt::ld32(m, cache, 0) == 1 && rt::ld32(m, enabled, 0) == (flags == 0 ? 1u : 0u));
        }
        host::use_test_build_tables();
    }

    // Virtual memory: 64 KB reservations, committed pages zeroed, queries.
    host::VirtualMemory v;
    auto vram = std::make_unique<uint8_t[]>(0x100000);
    std::memset(vram.get(), 0xAB, 0x100000);
    v.init(vram.get(), 0x10000, 0x100000);
    const uint32_t r1 = v.reserve(0, 0x3000, 4, false), r2 = v.reserve(0, 0x1000, 4, false), r3 = v.reserve(0, 0x1000, 4, true);
    CHECK(r1 == 0x10000 && r2 == 0x20000 && r3 == 0xFF000 - 0xF000);  // granularity 64 KB; top down from the end
    CHECK(v.reserve(0x20000, 0x1000, 4, false) == 0);                 // taken
    CHECK(v.commit(r1 + 0x1800, 0x10, 4) && vram[r1 + 0x1000] == 0 && vram[r1] == 0xAB);  // only the touched page, zeroed
    auto q = v.query(r1 + 0x1004);
    CHECK(q && q->base == r1 + 0x1000 && q->size == 0x1000 && q->state == host::VirtualMemory::kMemCommit && q->allocation_base == r1);
    q = v.query(r1);
    CHECK(q && q->state == host::VirtualMemory::kMemReserve && q->size == 0x1000);
    q = v.query(0x30000);
    CHECK(q && q->state == host::VirtualMemory::kMemFree && q->size == r3 - 0x30000);
    CHECK(!v.commit(r1 + 0x2000, 0x2000, 4));  // runs past the reservation
    CHECK(v.committed_bytes() == 0x1000 && v.reserved_bytes() == 0x5000);
    vram[r1 + 0x1000] = 7;
    CHECK(v.decommit(r1 + 0x1000, 0x1000) && v.commit(r1 + 0x1000, 1, 4) && vram[r1 + 0x1000] == 0);  // recommitted: zero again
    CHECK(v.release(r1) && !v.release(r1) && v.reserve(0, 0x1000, 4, false) == 0x10000);

    // Which place a reservation gets, among others of many sizes: the highest
    // (or lowest) candidate free of them all, by looking at every one.
    {
        host::VirtualMemory places;
        places.init(vram.get(), 0x10000, 0x100000);
        std::map<uint32_t, uint32_t> taken;
        uint32_t random = 1;
        const auto next = [&] { return (random = random * 1103515245 + 12345) >> 16; };
        for (int k = 0; k < 4000; ++k) {
            if (taken.size() > 3 && next() % 2) {
                auto it = std::next(taken.begin(), next() % taken.size());
                CHECK(places.release(it->first));
                taken.erase(it);
                continue;
            }
            const uint32_t size = (next() % 12 + 1) << 12, align = 0x1000u << (next() % 5), low = (next() % 64) << 12, high = next() % 2 ? 0xFFFFF : 0x80000 + (next() % 160 << 12) - 1;
            const bool down = next() % 2;
            const uint32_t from = std::max(0x10000u, low), to = std::min(0x100000u, high + 1);
            std::vector<uint32_t> candidates;
            if (down) {
                candidates.push_back((to - size) & ~(align - 1));
                for (auto it = taken.rbegin(); it != taken.rend(); ++it)
                    if (it->first >= size) candidates.push_back((it->first - size) & ~(align - 1));
            } else {
                candidates.push_back((from + align - 1) & ~(align - 1));
                for (const auto& [at, n] : taken) candidates.push_back((at + n + align - 1) & ~(align - 1));
            }
            uint32_t expected = 0;
            for (const uint32_t at : candidates) {
                bool free = at >= from && at + size <= to;
                for (const auto& [b, n] : taken) free = free && (at + size <= b || b + n <= at);
                if (free) { expected = at; break; }
            }
            CHECK(places.reserve(0, size, 4, down, align, low, high) == expected);
            if (expected) taken[expected] = size;
        }
        uint64_t sum = 0;
        for (const auto& [at, n] : taken) sum += n;
        CHECK(places.reserved_bytes() == sum);
    }

    // Reserve the full original range, not just size bytes after rounding
    // a fixed base down. Validate before changing reservation/page state.
    {
        host::VirtualMemory ranges;
        ranges.init(vram.get(), 0x10000, 0x100000);
        const auto at = ranges.reserve(0x51001, 0x1000, 4, false);
        CHECK(at == 0x50000 && ranges.region_size(at) == 0x3000);
        CHECK(ranges.commit(0x51001, 0x1000, 4));
        CHECK(ranges.query(0x52000)->state == host::VirtualMemory::kMemCommit);
        vram[0x52000] = 0x77;
        CHECK(ranges.commit(0x52000, 1, 4) && vram[0x52000] == 0x77);
        CHECK(!ranges.commit(0x52001, 0, 4));
        const auto committed = ranges.committed_bytes();
        CHECK(!ranges.decommit(0x51000, 0) && ranges.committed_bytes() == committed);
        CHECK(!ranges.commit(0xfffffff0, 0x100, 4));
        CHECK(!ranges.decommit(at, 0xffffffff));
        CHECK(ranges.committed_bytes() == committed);
        CHECK(ranges.decommit(at, 0) && ranges.committed_bytes() == 0);
        CHECK(ranges.commit(0x52000, 1, 4) && vram[0x52000] == 0);
        CHECK(!ranges.reserve(0xfffff000, 0x2000, 4, false));
        CHECK(!ranges.reserve(0x50001, 0, 4, false));
        CHECK(!ranges.reserve(0, 0x1000, 4, false, 3));
        CHECK(!ranges.reserve(0, 0x1000, 4, false, 0x1000, 0x90000, 0x80000));
        host::VirtualMemory dense;
        dense.init(vram.get(), 0x10000, 0x100000);
        CHECK(dense.reserve(0, 0x1000, 4, false, 0x1000) == 0x10000);
        CHECK(dense.reserve(0, 0x1000, 4, false, 0x1000) == 0x11000);
    }

#if !defined(_WIN32)
    // A line said to nobody (the reader of the output gone) doesn't end the game.
    {
        const pid_t child = fork();
        CHECK(child >= 0);
        if (child == 0) {
            int ends[2];
            std::signal(SIGPIPE, SIG_DFL);
            host::report_crashes();
            if (pipe(ends) != 0 || close(ends[0]) != 0) std::_Exit(10);
            std::_Exit(write(ends[1], "x", 1) < 0 ? 42 : 11);
        }
        if (child > 0) {
            int status = 0;
            CHECK(waitpid(child, &status, 0) == child);
            CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 42);
        }
    }
    // Run before the parent's first mapping: retain a pre-existing handler
    // across two maps. A self-chained handler recurses instead of reaching it.
    for (const int sig : {SIGSEGV, SIGBUS}) {
        const pid_t child = fork();
        CHECK(child >= 0);
        if (child == 0) {
            alarm(5);  // a broken signal chain must not hang the suite
            struct sigaction previous{};
            previous.sa_flags = SA_SIGINFO;
            previous.sa_sigaction = [](int, siginfo_t*, void*) { std::_Exit(42); };
            sigemptyset(&previous.sa_mask);
            if (sigaction(sig, &previous, nullptr) != 0) std::_Exit(10);
            std::string error;
            if (!host::map_guest_ram(0x100000, &error) || !host::map_guest_ram(0x100000, &error)) std::_Exit(11);
            raise(sig);  // outside the guest reservation: forwarded exactly once
            std::_Exit(12);
        }
        if (child > 0) {
            int status = 0;
            CHECK(waitpid(child, &status, 0) == child);
            CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 42);
        }
    }
#endif

    // Guest RAM: the same pages at 0, 0x80000000 and 0xF0000000, zero to start.
    {
        std::string error;
        uint8_t* g = host::map_guest_ram(0x100000, &error);
        CHECK(g != nullptr);
        if (g) {
            CHECK(g[0x1234] == 0 && g[rt::kRamCachedAlias + 0xFFFFF] == 0);
            g[0x1234] = 0x5A;
            CHECK(g[rt::kRamCachedAlias + 0x1234] == 0x5A && g[rt::kRamWriteCombinedAlias + 0x1234] == 0x5A);
            g[rt::kRamWriteCombinedAlias + 0xFFFF0] = 0xA5;
            CHECK(g[0xFFFF0] == 0xA5);
            // The virtual memory above RAM, on the host's pages: committed
            // pages read zero, and again after a decommit (whose pages the
            // host side keeps, to give out again), a release, and a
            // commit across pages kept and pages never used.
            host::VirtualMemory hv;
            hv.init(g, 0x100000, 0x400000, true);
            const uint32_t a = hv.reserve(0, 0x40000, 4, false);
            CHECK(a == 0x100000 && hv.commit(a, 0x8000, 4));
            bool zero = true;
            for (uint32_t k = 0; k < 0x8000; ++k) zero = zero && g[a + k] == 0;
            CHECK(zero);
            std::memset(g + a, 0xEE, 0x8000);
            CHECK(hv.decommit(a + 0x2000, 0x4000) && g[a + 0x1FFF] == 0xEE && g[a + 0x6000] == 0xEE);
            CHECK(hv.commit(a + 0x1000, 0x20000, 4));  // some still committed, some kept, most new
            zero = g[a + 0x1000] == 0xEE && g[a + 0x7FFF] == 0xEE;
            for (uint32_t k = 0x2000; k < 0x6000; ++k) zero = zero && g[a + k] == 0;
            for (uint32_t k = 0x8000; k < 0x21000; ++k) zero = zero && g[a + k] == 0;
            CHECK(zero);
            std::memset(g + a, 0xDD, 0x21000);
            CHECK(hv.release(a));
            const uint32_t b = hv.reserve(0, 0x40000, 4, false);
            CHECK(b == a && hv.commit(b, 0x40000, 4));
            zero = true;
            for (uint32_t k = 0; k < 0x40000; ++k) zero = zero && g[b + k] == 0;
            CHECK(zero);
            CHECK(hv.release(b));
            // RAM's first 64 KB again at 4 GB: a register + displacement
            // that passes 4 GB reaches what the x86's wrapped sum does.
            uint8_t* const wrap = g + (uint64_t(1) << 32);
            wrap[0x10] = 0x3C;
            CHECK(g[0x10] == 0x3C);
            g[0xFFFF] = 0xC3;
            CHECK(wrap[0xFFFF] == 0xC3);
            const rt::Mem m{g, 0x100000};
            rt::st32(m, 0xFFFFFFF0u, 0x7FF0u, 0x11223344u, 0);  // eax = -16, [eax + 0x7FF0] = 0x7FE0
            uint32_t word = 0;
            std::memcpy(&word, g + 0x7FE0, 4);
            CHECK(word == 0x11223344u);
            std::memcpy(g + 0x20, "\x55\x66\x77\x88", 4);
            CHECK(rt::ld32(m, 0xFFFFFFFCu, 0x24u, 0) == 0x88776655u);
        } else {
            std::fprintf(stderr, "map_guest_ram: %s\n", error.c_str());
        }
        rt::g_ram_aliases = false;
    }

    // Exercise native allocation/decommit out-parameters and failure rollback.
    {
        Guest guest;
        host::register_kernel();
        host::vm().init(guest.ram.get(), 0x10000, 0x80000);
        host::virtual_memory().init(guest.ram.get(), 0x80000, 0x100000);
        const auto base = guest.alloc(4), size = guest.alloc(4);
        guest.put32(base, 0x91001); guest.put32(size, 0x1000);
        CHECK(guest.call("NtAllocateVirtualMemory", {base, 0, size, 0x3000, 4}) == 0);
        CHECK(guest.u32(base) == 0x90000 && guest.u32(size) == 0x3000);
        CHECK(host::virtual_memory().query(0x92000)->state == host::VirtualMemory::kMemCommit);
        guest.put32(base, 0x91001); guest.put32(size, 1);
        CHECK(guest.call("NtFreeVirtualMemory", {base, size, 0x4000}) == 0);
        CHECK(guest.u32(base) == 0x91000 && guest.u32(size) == 0x1000);
        guest.put32(base, 0x91000); guest.put32(size, 0);
        CHECK(guest.call("NtFreeVirtualMemory", {base, size, 0x4000}) == 0xC00000A0);
        CHECK(guest.u32(base) == 0x91000 && guest.u32(size) == 0);
        guest.put32(base, 0x90000); guest.put32(size, 0);
        CHECK(guest.call("NtFreeVirtualMemory", {base, size, 0x4000}) == 0);
        CHECK(guest.u32(base) == 0x90000 && guest.u32(size) == 0x3000);
        guest.put32(size, 0);
        CHECK(guest.call("NtFreeVirtualMemory", {base, size, 0x8000}) == 0);
        guest.put32(base, 0xfffff000); guest.put32(size, 0x2000);
        CHECK(guest.call("NtAllocateVirtualMemory", {base, 0, size, 0x1000, 4}) == 0xC000000D);
        CHECK(guest.u32(base) == 0xfffff000 && guest.u32(size) == 0x2000);
        // More committed virtual pages than physical RAM: no orphan reservation.
        guest.put32(base, 0); guest.put32(size, 0x80000);
        CHECK(guest.call("NtAllocateVirtualMemory", {base, 0, size, 0x3000, 4}) == 0xC0000017);
        CHECK(host::virtual_memory().reserved_bytes() == 0);
        CHECK(guest.u32(base) == 0 && guest.u32(size) == 0x80000);
        host::vm().init(nullptr, 0, 0);
        host::virtual_memory().init(nullptr, 0, 0);
    }

    // The I/O manager over a disc's image: names in any case, reads across the
    // stream's buffer and to a file's end, a folder's listing, what isn't there.
    // Once more with the image very deep in folders, past Windows' 260 characters,
    // named as the launcher names such a place there (\\?\C:\...).
    for (const bool deep : {false, true}) {
        namespace fs = std::filesystem;
        fs::path top = scratch() / "qilin_host_tests_image";
#if defined(_WIN32)
        if (deep) top = fs::path(L"\\\\?\\" + fs::absolute(top).make_preferred().native());
#endif
        const fs::path root = deep ? top / std::string(120, 'a') / std::string(120, 'b') : top;
        std::error_code ec;
        fs::remove_all(top, ec);
        fs::create_directories(root);
        CHECK(!deep || qilin::normal_path(root / "game.iso") == root / "game.iso");
        constexpr uint32_t kSector = 2048, kLong = 20000;
        std::vector<uint8_t> image(60 * kSector, 0);
        const auto put32 = [&](size_t at, uint32_t value) { std::memcpy(&image[at], &value, 4); };
        const auto entry = [&](uint32_t table, uint32_t at, uint16_t right, const char* name, uint32_t sector, uint32_t size, uint8_t attributes) {
            const size_t p = size_t(table) * kSector + at;
            image[p + 2] = uint8_t(right / 4);
            put32(p + 4, sector), put32(p + 8, size);
            image[p + 12] = attributes, image[p + 13] = uint8_t(std::strlen(name));
            std::memcpy(&image[p + 14], name, std::strlen(name));
        };
        std::memcpy(&image[32 * kSector], "MICROSOFT*XBOX*MEDIA", 20);
        std::memcpy(&image[33 * kSector - 20], "MICROSOFT*XBOX*MEDIA", 20);
        put32(32 * kSector + 20, 33), put32(32 * kSector + 24, kSector);
        entry(33, 0, 32, "Bundles", 34, kSector, 0x10);
        entry(33, 32, 0, "default.xbe", 36, 5, 0x20);
        entry(34, 0, 32, "Common.dat", 40, kLong, 0x20);
        entry(34, 32, 0, "notes.txt", 37, 3, 0x20);
        for (uint32_t k = 0; k < kLong; ++k) image[40 * kSector + k] = uint8_t(k * 7 + k / 256);
        std::ofstream(root / "game.iso", std::ios::binary).write(reinterpret_cast<const char*>(image.data()), std::streamsize(image.size()));

        std::string why;
        CHECK(!host::disc_image::mount(root / "none.iso", root / "none.iso", &why) && !why.empty());
        CHECK(host::disc_image::mount(root / "game.iso", root / "game.iso", &why));
        host::register_kernel_io({root / "game.iso", root / "hdd"});
        Guest g;
        const uint32_t handle = g.alloc(4), iosb = g.alloc(8), buf = g.alloc(0x5000), off = g.alloc(8);
        CHECK(g.call("NtOpenFile", {handle, 0x80100000, g.attributes("\\Device\\CdRom0\\BUNDLES\\common.DAT"), iosb, 1, 0x60}) == 0);
        const uint32_t h = g.u32(handle);
        const auto read = [&](uint32_t at, uint32_t bytes) {
            g.put32(off, at), g.put32(off + 4, 0);
            const uint32_t status = g.call("NtReadFile", {h, 0, 0, 0, iosb, buf, bytes, off});
            const uint32_t expected = std::min(bytes, kLong - std::min(at, kLong));
            return status == 0 && g.u32(iosb + 4) == expected && std::memcmp(g.ram.get() + buf, &image[40 * kSector + at], expected) == 0;
        };
        CHECK(read(0, 4) && read(4, 100) && read(8190, 4) && read(100, 9000) && read(3, kLong - 3) && read(kLong - 10, 100));
        g.put32(off, kLong);
        CHECK(g.call("NtReadFile", {h, 0, 0, 0, iosb, buf, 1, off}) == 0xC0000011);
        CHECK(g.call("NtQueryInformationFile", {h, iosb, buf, 24, 5}) == 0 && g.u32(buf + 8) == kLong);
        CHECK(g.call("NtClose", {h}) == 0);
        CHECK(g.call("NtOpenFile", {handle, 0x80100000, g.attributes("\\Device\\CdRom0\\Bundles\\gone.dat"), iosb, 1, 0x60}) == 0xC0000034);
        CHECK(g.call("NtOpenFile", {handle, 0x80100000, g.attributes("\\Device\\CdRom0\\gone\\a.dat"), iosb, 1, 0x60}) == 0xC000003A);
        CHECK(g.call("NtOpenFile", {handle, 0x40100000, g.attributes("\\Device\\CdRom0\\default.xbe"), iosb, 1, 0x60}) == 0xC00000A2);
        CHECK(g.call("NtOpenFile", {handle, 0x80100001, g.attributes("\\Device\\CdRom0\\bundles"), iosb, 3, 0x21}) == 0);
        const uint32_t folder = g.u32(handle), mask = g.object_string("*");
        for (const char* name : {"Common.dat", "notes.txt"}) {
            CHECK(g.call("NtQueryDirectoryFile", {folder, 0, 0, 0, iosb, buf, 128, 1, mask, 0}) == 0);
            CHECK(g.u32(buf + 60) == std::strlen(name) && std::memcmp(g.ram.get() + buf + 64, name, std::strlen(name)) == 0);
        }
        CHECK(g.call("NtQueryDirectoryFile", {folder, 0, 0, 0, iosb, buf, 128, 1, mask, 0}) == 0x80000006);
        CHECK(g.call("NtClose", {folder}) == 0);
        host::disc_image::unmount();
        fs::remove_all(top, ec);
    }

    // In a data folder so long that the save history's files pass Windows' 260
    // characters, a save is made, kept and made again.
    {
        namespace fs = std::filesystem;
        const fs::path root = (fs::temp_directory_path() / "qilin_host_tests_long").concat("-" + std::to_string(std::random_device{}()));
        const fs::path hdd = qilin::long_folder(root / std::string(90, 'a') / std::string(90, 'b'));
        std::error_code ec;
        fs::create_directories(hdd, ec);
        CHECK(!ec);
        host::register_kernel_io({root, hdd});
        Guest g;
        const uint32_t handle = g.alloc(4), iosb = g.alloc(8);
        const uint32_t name = g.attributes("\\Device\\Harddisk0\\Partition1\\long.dat");
        for (const std::string_view words : {"first", "second", "third"}) {
            CHECK(g.call("NtCreateFile", {handle, 0xC0100000, name, iosb, 0, 0x80, 0, 5, 0x60}) == 0);
            const uint32_t out = g.u32(handle);
            CHECK(g.call("NtWriteFile", {out, 0, 0, 0, iosb, g.bytes(words.data(), uint32_t(words.size())), uint32_t(words.size()), 0}) == 0);
            CHECK(g.call("NtClose", {out}) == 0);
            host::finish_file_work();
        }
        const auto bytes_of = [](const fs::path& p) {
            std::ifstream in(p, std::ios::binary);
            return std::string(std::istreambuf_iterator<char>(in), {});
        };
        const fs::path history = hdd / "save-history" / "partition1" / "long.dat";
        CHECK(bytes_of(hdd / "partition1" / "long.dat") == "third" && bytes_of(history / "1.bin") == "second" && bytes_of(history / "2.bin") == "first");
        host::register_kernel_io({root, root / "elsewhere"});
        fs::remove_all(hdd.parent_path(), ec);
        fs::remove_all(root, ec);
    }

    // A run that ends in the middle of a save (its handles dropped, as a crash
    // drops them): the next start puts the save back from the note kept while
    // it was changed, and no note outlives a save that is on the disk.
    {
        namespace fs = std::filesystem;
        const fs::path root = (fs::temp_directory_path() / "qilin_host_tests_cut").concat("-" + std::to_string(std::random_device{}()));
        const fs::path hdd = qilin::long_folder(root / std::string(90, 'a') / std::string(90, 'b'));
        const fs::path rest = fs::path("UDATA") / "4d530053" / "one" / "progress.xsv";
        const fs::path save = hdd / "partition1" / rest, history = hdd / "save-history" / "partition1" / rest, note = history / ".changing";
        std::error_code ec;
        fs::create_directories(save.parent_path(), ec);
        CHECK(!ec);
        host::register_kernel_io({root, hdd});
        Guest g;
        const uint32_t handle = g.alloc(4), iosb = g.alloc(8);
        const uint32_t name = g.attributes("\\Device\\Harddisk0\\Partition1\\UDATA\\4d530053\\one\\progress.xsv");
        const auto bytes_of = [](const fs::path& p) {
            std::ifstream in(p, std::ios::binary);
            return std::string(std::istreambuf_iterator<char>(in), {});
        };
        const auto write = [&](std::string_view bytes, uint32_t access = 0xC0100000) {  // opened over the old save, and not closed
            CHECK(g.call("NtCreateFile", {handle, access, name, iosb, 0, 0x80, 0, 5, 0x60}) == 0);
            const uint32_t out = g.u32(handle);
            if (!bytes.empty()) CHECK(g.call("NtWriteFile", {out, 0, 0, 0, iosb, g.bytes(bytes.data(), uint32_t(bytes.size())), uint32_t(bytes.size()), 0}) == 0);
            host::finish_file_work();
            return out;
        };
        const auto closed = [&](uint32_t out) {
            const bool told = g.call("NtClose", {out}) == 0;
            host::finish_file_work();
            return told && !fs::exists(note);
        };
        const auto next_start = [&] {
            host::register_kernel_io({root, hdd});
            return qilin::platform::saves::mend_cut_off(hdd).size();
        };
        CHECK(closed(write("the first save")));
        const uint32_t second = write("the second save");
        CHECK(fs::exists(note));
        CHECK(closed(second) && bytes_of(save) == "the second save");
        for (const std::string_view part : {"the th", ""}) {
            write(part);
            CHECK(next_start() == 1 && bytes_of(save) == "the second save" && !fs::exists(note));
        }
        // Written whole but not closed; then a shorter one, closed: both stay.
        write("the fourth save, whole");
        CHECK(next_start() == 0 && bytes_of(save) == "the fourth save, whole" && !fs::exists(note));
        CHECK(closed(write("short")) && next_start() == 0 && bytes_of(save) == "short");
        // A piece the start couldn't put back, and the game saving over it: the note of the
        // whole one before stays while it does, and goes once the new one is on the disk.
        for (const bool noted_written : {false, true}) {
            for (const std::string_view piece : {"the who", ""}) {
                const auto left = [&] {
                    std::ofstream(save, std::ios::binary | std::ios::trunc) << piece;
                    CHECK(qilin::platform::saves::note_change(history, "the whole one before", noted_written));
                    host::register_kernel_io({root, hdd});  // (no mending)
                };
                left();
                write("new");
                CHECK(fs::exists(note) && next_start() == 1 && bytes_of(save) == "the whole one before" && !fs::exists(note));
                left();
                CHECK(closed(write("a new one")) && next_start() == 0 && bytes_of(save) == "a new one");
            }
        }
        // Open through two handles: the note from before stays until the last of them is closed.
        CHECK(closed(write("a longer save")));
        const uint32_t one = write("one"), offset = g.alloc(8);
        CHECK(g.call("NtOpenFile", {handle, 0xC0100000, name, iosb, 0, 0x60}) == 0);
        const uint32_t two = g.u32(handle);
        CHECK(g.call("NtWriteFile", {two, 0, 0, 0, iosb, g.bytes("two!", 4), 4, offset}) == 0);
        CHECK(!closed(one) && fs::exists(note) && closed(two) && bytes_of(save) == "two!" && next_start() == 0);
        // Deleted while it was changed, and made anew: no note of the one before.
        const uint32_t doomed = write("shorter", 0xC0110000), yes = g.alloc(4);
        g.ram[yes] = 1;
        CHECK(g.call("NtSetInformationFile", {doomed, iosb, yes, 1, 13}) == 0);
        CHECK(closed(doomed) && !fs::exists(save));
        write("n");
        CHECK(next_start() == 0 && bytes_of(save) == "n");
        host::register_kernel_io({root, root / "elsewhere"});
        fs::remove_all(hdd.parent_path(), ec);
        fs::remove_all(root, ec);
    }

    // The I/O manager, over a disc and a hard disk in a scratch directory.
    {
        namespace fs = std::filesystem;
        const fs::path root = scratch() / "qilin_host_tests_io";
        std::error_code ec;
        fs::remove_all(root, ec);
        fs::create_directories(root / "disc" / "Bundles");
        std::ofstream(root / "disc" / "Bundles" / "Common.dat", std::ios::binary) << "hello disc";
        std::ofstream(root / "disc" / "Bundles" / "notes.txt", std::ios::binary) << "x";
        host::register_kernel_io({root / "disc", root / "hdd"});
        Guest g;
        constexpr uint32_t kDos = 0xFFFFFFFD;  // ObDosDevicesDirectory()
        const uint32_t handle = g.alloc(4), iosb = g.alloc(8), buf = g.alloc(0x1000), off = g.alloc(8);

        CHECK(g.call("IoCreateSymbolicLink", {g.object_string("\\??\\D:"), g.object_string("\\Device\\CdRom0")}) == 0);
        CHECK(g.call("IoCreateSymbolicLink", {g.object_string("\\??\\D:"), g.object_string("\\Device\\CdRom0")}) == 0xC0000035);
        // Opened by its full name, or as "D:" under ObDosDevicesDirectory().
        CHECK(g.call("NtOpenSymbolicLinkObject", {handle, g.attributes("\\??\\D:", 0)}) == 0 && g.u32(handle));
        CHECK(g.call("NtOpenSymbolicLinkObject", {handle, g.attributes("D:", kDos)}) == 0 && g.u32(handle));
        CHECK(g.call("NtOpenSymbolicLinkObject", {handle, g.attributes("Q:", kDos)}) == 0xC0000034);
        // A link's target as XAPI reads it back (NtOpenSymbolicLinkObject,
        // NtQuerySymbolicLinkObject): without the trailing backslash it was
        // made with; a buffer too short says how long it is; a deleted link is gone.
        {
            CHECK(g.call("IoCreateSymbolicLink", {g.object_string("\\??\\T:"), g.object_string("\\Device\\Harddisk0\\Partition1\\")}) == 0);
            const uint32_t target = g.alloc(8), text = g.alloc(64), length = g.alloc(4);
            CHECK(g.call("NtOpenSymbolicLinkObject", {handle, g.attributes("\\??\\t:")}) == 0);
            const uint32_t link = g.u32(handle);
            g.put32(target, 64u << 16);  // Length 0, MaximumLength 64
            g.put32(target + 4, text);
            CHECK(g.call("NtQuerySymbolicLinkObject", {link, target, length}) == 0);
            CHECK(g.u32(length) == 28 && (g.u32(target) & 0xFFFF) == 28);
            CHECK(std::memcmp(g.ram.get() + text, "\\Device\\Harddisk0\\Partition1", 28) == 0);
            g.put32(target, 8u << 16);
            CHECK(g.call("NtQuerySymbolicLinkObject", {link, target, length}) == 0xC0000023 && g.u32(length) == 28);
            CHECK(g.call("NtQuerySymbolicLinkObject", {0xFFFCu, target, length}) == 0xC0000008);
            CHECK(g.call("NtClose", {link}) == 0);
            CHECK(g.call("IoDeleteSymbolicLink", {g.object_string("\\??\\T:")}) == 0);
            CHECK(g.call("IoDeleteSymbolicLink", {g.object_string("\\??\\T:")}) == 0xC0000034);
            CHECK(g.call("NtOpenSymbolicLinkObject", {handle, g.attributes("\\??\\T:")}) == 0xC0000034);
        }

        // A disc file through the drive letter, matched case-insensitively;
        // reads at an offset and then from the file position, to the end.
        CHECK(g.call("NtOpenFile", {handle, 0x80100000, g.attributes("D:\\BUNDLES\\common.DAT", kDos), iosb, 1, 0x60}) == 0);
        const uint32_t h = g.u32(handle);
        CHECK(h != 0 && g.u32(iosb) == 0 && g.u32(iosb + 4) == 1);  // FILE_OPENED
        CHECK(std::string_view(host::last_disc_file()).starts_with("bundles/"));  // for a crash's report: under the disc, no more
        {   // The same name again, found from the first time (disc_names); gone since, it's missing, not opened.
            const fs::path extra = root / "disc" / "Bundles" / "extra.bin";
            std::ofstream(extra) << "x";
            CHECK(g.call("NtOpenFile", {handle, 0x80100000, g.attributes("D:\\Bundles\\EXTRA.bin", kDos), iosb, 1, 0x60}) == 0);
            CHECK(g.call("NtClose", {g.u32(handle)}) == 0);
            fs::remove(extra);
            CHECK(g.call("NtOpenFile", {handle, 0x80100000, g.attributes("D:\\Bundles\\EXTRA.bin", kDos), iosb, 1, 0x60}) == 0xC0000034);
        }
        CHECK(g.call("NtQueryInformationFile", {h, iosb, buf, 4, 7}) == 0 && g.u32(buf) == 0);
        CHECK(g.call("NtQueryInformationFile", {h, iosb, buf, 4, 8}) == 0 && g.u32(buf) == 0x120089);
        CHECK(g.call("NtQueryInformationFile", {h, iosb, buf, 4, 16}) == 0 && g.u32(buf) == 0x20);
        CHECK(g.call("NtQueryInformationFile", {h, iosb, buf, 4, 17}) == 0 && g.u32(buf) == 0);
        CHECK(g.call("NtQueryInformationFile", {h, iosb, buf, 3, 16}) == 0xC0000004 && g.u32(iosb + 4) == 0);
        g.put32(off, 0);
        g.put32(off + 4, 0);
        CHECK(g.call("NtReadFile", {h, 0, 0, 0, iosb, buf, 5, off}) == 0 && g.u32(iosb + 4) == 5);
        CHECK(std::memcmp(g.ram.get() + buf, "hello", 5) == 0);
        CHECK(g.call("NtReadFile", {h, 0, 0, 0, iosb, buf, 100, 0}) == 0 && g.u32(iosb + 4) == 5);
        CHECK(std::memcmp(g.ram.get() + buf, " disc", 5) == 0);
        CHECK(g.call("NtReadFile", {h, 0, 0, 0, iosb, buf, 100, 0}) == 0xC0000011);  // STATUS_END_OF_FILE
        CHECK(g.call("NtQueryInformationFile", {h, iosb, buf, 24, 5}) == 0);           // FileStandardInformation
        CHECK(g.u32(buf + 8) == 10 && g.ram[buf + 21] == 0);                              // EndOfFile; not a directory
        // FileInternalInformation (GetFileInformationByHandle's file index):
        // the same for the file opened again by a name of another case, not
        // the same as another file's.
        CHECK(g.call("NtQueryInformationFile", {h, iosb, buf, 8, 6}) == 0 && g.u32(iosb + 4) == 8);
        CHECK(g.call("NtQueryInformationFile", {h, iosb, buf, 4, 6}) == 0xC0000004);  // STATUS_INFO_LENGTH_MISMATCH
        const uint64_t file_index = uint64_t(g.u32(buf + 4)) << 32 | g.u32(buf);
        CHECK(g.call("NtOpenFile", {handle, 0x80100000, g.attributes("D:\\bundles\\COMMON.dat", kDos), iosb, 1, 0x60}) == 0);
        const uint32_t again = g.u32(handle);
        CHECK(g.call("NtQueryInformationFile", {again, iosb, buf, 8, 6}) == 0 && (uint64_t(g.u32(buf + 4)) << 32 | g.u32(buf)) == file_index);
        CHECK(g.call("NtClose", {again}) == 0);
        CHECK(g.call("NtOpenFile", {handle, 0x80100000, g.attributes("D:\\bundles\\notes.txt", kDos), iosb, 1, 0x60}) == 0);
        const uint32_t other = g.u32(handle);
        CHECK(g.call("NtQueryInformationFile", {other, iosb, buf, 8, 6}) == 0 && (uint64_t(g.u32(buf + 4)) << 32 | g.u32(buf)) != file_index);
        CHECK(g.call("NtClose", {other}) == 0);
        CHECK(g.call("NtClose", {h}) == 0 && g.call("NtClose", {h}) == 0xC0000008);

        // A streamed payload spans the end of a disc file's read-ahead window.
        std::string archive(0x8000 + 73, '\0');
        for (size_t i = 0; i < archive.size(); ++i) archive[i] = char((i * 37 + i / 256) & 0x7F);
        std::ofstream(root / "disc" / "Bundles" / "archive.big", std::ios::binary).write(archive.data(), std::streamsize(archive.size()));
        CHECK(g.call("NtOpenFile", {handle, 0x80100000, g.attributes("D:\\bundles\\archive.big", kDos), iosb, 1, 0x60}) == 0);
        const uint32_t voice = g.u32(handle);
        CHECK(g.call("NtReadFile", {voice, 0, 0, 0, iosb, buf, 4, 0}) == 0 && g.u32(iosb + 4) == 4);
        g.put32(off, 0x7FE0);
        CHECK(g.call("NtReadFile", {voice, 0, 0, 0, iosb, buf, 80, off}) == 0 && g.u32(iosb + 4) == 80);
        CHECK(std::memcmp(g.ram.get() + buf, archive.data() + 0x7FE0, 80) == 0);
        CHECK(g.call("NtReadFile", {voice, 0, 0, 0, iosb, buf, 100, 0}) == 0 && g.u32(iosb + 4) == 25);
        CHECK(std::memcmp(g.ram.get() + buf, archive.data() + 0x8030, 25) == 0);
        CHECK(g.call("NtClose", {voice}) == 0);

        // A file cut short under the game (its drive gone, a sector that can't be read) isn't taken as
        // its end: the read waits for the rest to be back, and gives all of it.
        {
            // (It waits a second, and once for each file. On a busy computer the rest may be back later than
            // that: then another file is tried, three in all. A read that doesn't wait fails with each.)
            bool all = false;
            for (int tries = 0; tries < 3 && !all; ++tries) {
                const std::string name = strf("cut%d.big", tries);
                const fs::path whole = root / "disc" / "Bundles" / name;
                const auto write = [&] { return bool(std::ofstream(whole, std::ios::binary | std::ios::trunc).write(archive.data(), std::streamsize(archive.size())).flush()); };
                CHECK(write());
                CHECK(g.call("NtOpenFile", {handle, 0x80100000, g.attributes("D:\\bundles\\" + name, kDos), iosb, 1, 0x60}) == 0);
                const uint32_t cut = g.u32(handle);
                CHECK(g.call("NtQueryInformationFile", {cut, iosb, buf, 24, 5}) == 0 && g.u32(buf + 8) == archive.size());
                fs::resize_file(whole, 100);
                const auto from = std::chrono::steady_clock::now();
                long long back_after = -1;  // ms; -1: the system never let it be written
                std::thread back([&] {
                    std::this_thread::sleep_for(std::chrono::milliseconds(250));
                    for (int k = 0; k < 100 && back_after < 0; ++k) {
                        if (write()) back_after = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - from).count();
                        else std::this_thread::sleep_for(std::chrono::milliseconds(20));
                    }
                });
                g.put32(off, 0x4000);
                const uint32_t status = g.call("NtReadFile", {cut, 0, 0, 0, iosb, buf, 200, off}), got = g.u32(iosb + 4);
                back.join();
                all = status == 0 && got == 200 && std::memcmp(g.ram.get() + buf, archive.data() + 0x4000, 200) == 0;
                CHECK(all || status != 0);  // (never a part, or other bytes, for the whole)
                if (!all) std::printf("the file cut short: status %08X, the rest back after %lld ms\n", status, back_after);
                CHECK(g.call("NtClose", {cut}) == 0);
            }
            CHECK(all);
        }

        // The disc's demos are another program of its own, which can't be started here: the game
        // is told their list isn't there, and doesn't offer them. The folder's other files are.
        fs::create_directories(root / "disc" / "CdxMedia");
        for (const char* name : {"cdx.inx", "cdx_1.inx"}) std::ofstream(root / "disc" / "CdxMedia" / name, std::ios::binary) << "list";
        CHECK(g.call("NtQueryFullAttributesFile", {g.attributes("D:\\cdxmedia\\cdx.inx", kDos), buf}) == 0xC0000034);
        CHECK(g.call("NtQueryFullAttributesFile", {g.attributes("D:\\cdxmedia\\cdx_1.inx", kDos), buf}) == 0);

        // The disc is read-only; names can't climb out of a device.
        CHECK(g.call("NtOpenFile", {handle, 0x40100000, g.attributes("D:\\bundles\\common.dat", kDos), iosb, 0, 0x60}) == 0xC00000A2);
        CHECK(g.call("NtOpenFile", {handle, 0x80100000, g.attributes("D:\\..\\x", kDos), iosb, 1, 0x60}) == 0xC000003A);
        CHECK(g.call("NtOpenFile", {handle, 0x80100000, g.attributes("D:\\missing", kDos), iosb, 1, 0x60}) == 0xC0000034);
        // Nor through a host separator, a drive name, a NUL, a run of dots or
        // a ".." deeper in (STATUS_OBJECT_NAME_INVALID; not found for ".."):
        // "bundles/../../x" would leave the disc.
        fs::create_directories(root / "outside");
        std::ofstream(root / "outside" / "x", std::ios::binary) << "out";
        CHECK(g.call("NtOpenFile", {handle, 0x80100000, g.attributes("D:\\bundles/../../outside/x", kDos), iosb, 1, 0x60}) == 0xC0000033);
        CHECK(g.u32(iosb) == 0xC0000033);
        CHECK(g.call("NtOpenFile", {handle, 0x80100000, g.attributes("D:\\bundles\\C:x", kDos), iosb, 1, 0x60}) == 0xC0000033);
        CHECK(g.call("NtOpenFile", {handle, 0x80100000, g.attributes("D:\\bundles\\...", kDos), iosb, 1, 0x60}) == 0xC0000033);
        CHECK(g.call("NtOpenFile", {handle, 0x80100000, g.attributes("D:\\bundles\\..\\..\\outside\\x", kDos), iosb, 1, 0x60}) == 0xC000003A);
        CHECK(g.call("NtQueryFullAttributesFile", {g.attributes("D:\\bundles/../../outside/x", kDos), buf}) == 0xC0000033);
        CHECK(g.call("NtCreateFile", {handle, 0xC0100000, g.attributes("\\Device\\Harddisk0\\Partition1\\a/../../../outside/y"), iosb, 0, 0x80, 0, 5, 0x60}) == 0xC0000033);
        CHECK(g.call("NtCreateFile", {handle, 0xC0100000, g.attributes("\\Device\\Harddisk0\\Partition1\\..\\..\\outside\\y"), iosb, 0, 0x80, 0, 5, 0x60}) == 0xC000003A);
        CHECK(g.call("NtCreateFile", {handle, 0xC0100000, g.attributes("\\Device\\Harddisk0\\Partition1\\D:y"), iosb, 0, 0x80, 0, 5, 0x60}) == 0xC0000033);
        CHECK(!fs::exists(root / "outside" / "y"));
        {
            const char with_nul[] = "D:\\bundles\\common.dat\0.txt";
            CHECK(g.call("NtOpenFile", {handle, 0x80100000, g.attributes(std::string(with_nul, sizeof with_nul - 1), kDos), iosb, 1, 0x60}) == 0xC0000033);
        }
#if defined(_WIN32)
        // A device name opens the device, not a file, on Windows.
        CHECK(g.call("NtCreateFile", {handle, 0xC0100000, g.attributes("\\Device\\Harddisk0\\Partition1\\nul.txt"), iosb, 0, 0x80, 0, 5, 0x60}) == 0xC0000033);
        CHECK(g.call("NtOpenFile", {handle, 0x80100000, g.attributes("D:\\bundles\\COM1", kDos), iosb, 1, 0x60}) == 0xC0000033);
#endif

        // RtlNtStatusToDosError has an answer for every failure the kernel
        // returns (a status outside its table stops the runtime).
        for (const auto& [status, error] : std::initializer_list<std::pair<uint32_t, uint32_t>>{
                 {0xC0000033, 123}, {0xC0000004, 24}, {0xC0000005, 998}, {0xC0000010, 1}, {0xC0000024, 6},
                 {0xC0000046, 288}, {0xC0000047, 298}, {0xC000004A, 156}, {0xC00000A2, 19}})
            CHECK(g.call("RtlNtStatusToDosError", {status}) == error);

        // A directory, enumerated through a mask, one entry per call.
        CHECK(g.call("NtOpenFile", {handle, 0x80100001, g.attributes("\\Device\\CdRom0\\bundles"), iosb, 3, 0x21}) == 0);
        const uint32_t dir = g.u32(handle), mask = g.object_string("*.DAT");
        CHECK(g.call("NtQueryDirectoryFile", {dir, 0, 0, 0, iosb, buf, 0x200, 1, mask, 0}) == 0);
        CHECK(g.u32(buf + 40) == 10 && g.u32(buf + 60) == 10 && std::memcmp(g.ram.get() + buf + 64, "Common.dat", 10) == 0);
        CHECK(g.call("NtQueryDirectoryFile", {dir, 0, 0, 0, iosb, buf, 0x200, 1, 0, 0}) == 0x80000006);  // STATUS_NO_MORE_FILES
        // A buffer short of the name: what fitted, and its length; one short
        // of the fixed part: refused before anything is read.
        CHECK(g.call("NtQueryDirectoryFile", {dir, 0, 0, 0, iosb, buf, 64 + 4, 1, mask, 1}) == 0x80000005);
        CHECK(g.u32(buf + 60) == 4 && g.u32(iosb + 4) == 68);
        CHECK(g.call("NtQueryDirectoryFile", {dir, 0, 0, 0, iosb, buf, 63, 1, mask, 1}) == 0xC0000004);
        CHECK(g.call("NtQueryDirectoryFile", {dir, 0, 0, 0, iosb, buf, 0x200, 1, 0, 0}) == 0x80000006);
        // A mask that matches nothing, in a directory that isn't empty, is no
        // such file (XAPI's FindFirstFile: ERROR_FILE_NOT_FOUND), on the
        // restarted scan and on the calls after it.
        const uint32_t none = g.object_string("*.xyz");
        CHECK(g.call("NtQueryDirectoryFile", {dir, 0, 0, 0, iosb, buf, 0x200, 1, none, 1}) == 0xC000000F);  // STATUS_NO_SUCH_FILE
        CHECK(g.u32(iosb) == 0xC000000F);
        CHECK(g.call("NtQueryDirectoryFile", {dir, 0, 0, 0, iosb, buf, 0x200, 1, 0, 0}) == 0xC000000F);
        // Restarting with the first mask finds its entry again, then no more.
        CHECK(g.call("NtQueryDirectoryFile", {dir, 0, 0, 0, iosb, buf, 0x200, 1, mask, 1}) == 0);
        CHECK(std::memcmp(g.ram.get() + buf + 64, "Common.dat", 10) == 0);
        CHECK(g.call("NtQueryDirectoryFile", {dir, 0, 0, 0, iosb, buf, 0x200, 1, 0, 0}) == 0x80000006);
        // Restarting without a mask keeps the one before.
        CHECK(g.call("NtQueryDirectoryFile", {dir, 0, 0, 0, iosb, buf, 0x200, 1, 0, 1}) == 0);
        CHECK(std::memcmp(g.ram.get() + buf + 64, "Common.dat", 10) == 0);
        CHECK(g.call("NtClose", {dir}) == 0);
        // A fresh handle's first query, with a mask that matches nothing: no such file too.
        CHECK(g.call("NtOpenFile", {handle, 0x80100001, g.attributes("\\Device\\CdRom0\\bundles"), iosb, 3, 0x21}) == 0);
        const uint32_t fresh = g.u32(handle);
        CHECK(g.call("NtQueryDirectoryFile", {fresh, 0, 0, 0, iosb, buf, 0x200, 1, none, 0}) == 0xC000000F);
        CHECK(g.call("NtClose", {fresh}) == 0);

        // The hard disk: create, write, close, and the file is on the host.
        CHECK(g.call("NtCreateFile", {handle, 0xC0100000, g.attributes("\\Device\\Harddisk0\\Partition1\\save.dat"), iosb, 0, 0x80, 0, 5, 0x60}) == 0);
        CHECK(g.u32(iosb + 4) == 2);  // FILE_CREATED
        const uint32_t w = g.u32(handle), text = g.bytes("abc", 3);
        CHECK(g.call("NtWriteFile", {w, 0, 0, 0, iosb, text, 3, 0}) == 0 && g.u32(iosb + 4) == 3);
        // FILE_WRITE_TO_END_OF_FILE, then the maintained file position.
        g.put32(off, 0xFFFFFFFFu);
        g.put32(off + 4, 0xFFFFFFFFu);
        CHECK(g.call("NtWriteFile", {w, 0, 0, 0, iosb, text, 3, off}) == 0 && g.u32(iosb + 4) == 3);
        CHECK(g.call("NtWriteFile", {w, 0, 0, 0, iosb, text, 3, 0}) == 0 && g.u32(iosb + 4) == 3);
        CHECK(g.call("NtFlushBuffersFile", {w, iosb}) == 0 && g.u32(iosb) == 0);
        CHECK(g.call("NtFlushBuffersFile", {0xFFFFFFFFu, iosb}) == 0xC0000008u && g.u32(iosb) == 0xC0000008u);
        CHECK(g.call("NtClose", {w}) == 0);
        std::string saved;
        std::getline(std::ifstream(root / "hdd" / "partition1" / "save.dat", std::ios::binary), saved);
        CHECK(saved == "abcabcabc");
        CHECK(g.call("NtQueryFullAttributesFile", {g.attributes("\\Device\\Harddisk0\\Partition1\\SAVE.DAT"), buf}) == 0);
        CHECK(g.u32(buf + 40) == 9 && g.u32(buf + 48) == 0x80);  // EndOfFile; FILE_ATTRIBUTE_NORMAL
        CHECK(g.u32(buf + 32) == 0x1000 && g.u32(buf + 4) > 0x01D00000 && g.u32(buf + 20) == g.u32(buf + 4));  // the times: of these years
        fs::create_directories(root / "hdd" / "partition1" / "saves");
        CHECK(g.call("NtQueryFullAttributesFile", {g.attributes("\\Device\\Harddisk0\\Partition1\\saves"), buf}) == 0);
        CHECK(g.u32(buf + 40) == 0 && g.u32(buf + 48) == 0x10 && g.u32(buf + 4) > 0x01D00000);
        // A folder on the way that isn't there is the path not found (XAPI's
        // GetFileAttributes: ERROR_PATH_NOT_FOUND), as NtCreateFile answers;
        // a file on the way isn't a folder; only a missing last name is the name.
        for (const char* name : {"\\Device\\Harddisk0\\Partition1\\nofolder\\save.dat", "D:\\nofolder\\common.dat"}) {
            const uint32_t oa = g.attributes(name, name[0] == 'D' ? kDos : 0);
            CHECK(g.call("NtQueryFullAttributesFile", {oa, buf}) == 0xC000003A);
            CHECK(g.call("NtOpenFile", {handle, 0x80100000, oa, iosb, 1, 0x60}) == 0xC000003A);
        }
        CHECK(g.call("NtQueryFullAttributesFile", {g.attributes("\\Device\\Harddisk0\\Partition1\\nosave.dat"), buf}) == 0xC0000034);
        CHECK(g.call("NtQueryFullAttributesFile", {g.attributes("\\Device\\Harddisk0\\Partition1\\save.dat\\x"), buf}) == 0xC0000103);

        // The save history: five copies from before each change, one per
        // handle however many writes it makes, the newest 1.bin.
        const uint32_t save_name = g.attributes("\\Device\\Harddisk0\\Partition1\\save.dat");
        const fs::path history = root / "hdd" / "save-history" / "partition1" / "save.dat";
        host::finish_file_work();
        CHECK(fs::is_directory(history) && fs::is_empty(history));  // made as the save was, not at its first change
        for (uint32_t version = 1; version <= 6; ++version) {
            CHECK(g.call("NtCreateFile", {handle, 0xC0100000, save_name, iosb, 0, 0x80, 0, 5, 0x60}) == 0);
            const uint32_t out = g.u32(handle);
            g.ram[text] = uint8_t('0' + version);
            CHECK(g.call("NtWriteFile", {out, 0, 0, 0, iosb, text, 1, 0}) == 0);
            CHECK(host::save_being_written());  // (a quit waits for the close)
            CHECK(g.call("NtWriteFile", {out, 0, 0, 0, iosb, text, 1, 0}) == 0);
            CHECK(g.call("NtFlushBuffersFile", {out, iosb}) == 0);
            CHECK(g.call("NtClose", {out}) == 0);
            CHECK(!host::save_being_written());
        }
        host::finish_file_work();  // the history's copies (and the closes) on a thread of their own
        std::string kept;
        std::getline(std::ifstream(history / "1.bin", std::ios::binary), kept);
        CHECK(kept == "55");
        std::getline(std::ifstream(history / "5.bin", std::ios::binary), kept);
        CHECK(kept == "11");  // "abcabcabc", before 1, dropped off the end
        CHECK(!fs::exists(history / "6.bin"));
        // A run stopped while publishing (5.bin staged out, the new copy
        // written): the next publication puts the oldest back and the
        // unfinished copy in as the newest, and leaves no staging folder.
        {
            const fs::path stage = history / ".history-1-0";
            fs::create_directories(stage);
            fs::rename(history / "5.bin", stage / "oldest.bin");
            std::ofstream(stage / "incoming.bin", std::ios::binary) << "6x";
            CHECK(g.call("NtCreateFile", {handle, 0xC0100000, save_name, iosb, 0, 0x80, 0, 5, 0x60}) == 0);
            const uint32_t out = g.u32(handle);
            g.ram[text] = uint8_t('7');
            CHECK(g.call("NtWriteFile", {out, 0, 0, 0, iosb, text, 1, 0}) == 0);
            CHECK(g.call("NtWriteFile", {out, 0, 0, 0, iosb, text, 1, 0}) == 0);
            CHECK(g.call("NtClose", {out}) == 0);
            host::finish_file_work();
            const auto slot = [&](int n) {
                std::string bytes;
                std::getline(std::ifstream(history / (std::to_string(n) + ".bin"), std::ios::binary), bytes);
                return bytes;
            };
            CHECK(slot(1) == "66" && slot(2) == "6x" && slot(3) == "55" && slot(4) == "44" && slot(5) == "33");
            CHECK(!fs::exists(stage));
            // The save written back unchanged, twice: one copy of it is
            // kept, not one a time, and the older ones stay.
            for (int time = 0; time < 3; ++time) {
                CHECK(g.call("NtCreateFile", {handle, 0xC0100000, save_name, iosb, 0, 0x80, 0, 5, 0x60}) == 0);
                const uint32_t same = g.u32(handle);
                CHECK(g.call("NtWriteFile", {same, 0, 0, 0, iosb, text, 1, 0}) == 0);
                CHECK(g.call("NtWriteFile", {same, 0, 0, 0, iosb, text, 1, 0}) == 0);
                CHECK(g.call("NtClose", {same}) == 0);
            }
            host::settle_file_work();  // (as a fault's handler waits)
            CHECK(slot(1) == "77" && slot(2) == "66" && slot(3) == "6x" && slot(4) == "55" && slot(5) == "44");
        }
        // A cache partition keeps no history.
        CHECK(g.call("NtCreateFile", {handle, 0xC0100000, g.attributes("\\Device\\Harddisk0\\Partition3\\c.bin"), iosb, 0, 0x80, 0, 5, 0x60}) == 0);
        CHECK(g.call("NtClose", {g.u32(handle)}) == 0);
        CHECK(g.call("NtCreateFile", {handle, 0xC0100000, g.attributes("\\Device\\Harddisk0\\Partition3\\c.bin"), iosb, 0, 0x80, 0, 5, 0x60}) == 0);
        CHECK(g.call("NtClose", {g.u32(handle)}) == 0);
        CHECK(!fs::exists(root / "hdd" / "save-history" / "partition3"));
        // A history that can't be written refuses the change: the save stays.
        fs::remove_all(root / "hdd" / "save-history");
        std::ofstream(root / "hdd" / "save-history", std::ios::binary) << "blocked";
        CHECK(g.call("NtCreateFile", {handle, 0xC0100000, save_name, iosb, 0, 0x80, 0, 5, 0x60}) == 0xC0000022);
        CHECK(fs::file_size(root / "hdd" / "partition1" / "save.dat") == 2);
        CHECK(g.call("NtOpenFile", {handle, 0xC0100000, save_name, iosb, 0, 0x60}) == 0);
        const uint32_t guarded = g.u32(handle);
        CHECK(g.call("NtWriteFile", {guarded, 0, 0, 0, iosb, text, 3, 0}) == 0xC0000022 && g.u32(iosb + 4) == 0);
        const uint32_t size_in = g.alloc(8);
        g.put32(size_in, 0);
        g.put32(size_in + 4, 0);
        CHECK(g.call("NtSetInformationFile", {guarded, iosb, size_in, 8, 20}) == 0xC0000022);  // truncating it: refused too
        CHECK(g.call("NtClose", {guarded}) == 0);
        CHECK(fs::file_size(root / "hdd" / "partition1" / "save.dat") == 2);
        fs::remove(root / "hdd" / "save-history");
        // A copy the closer's thread can't publish: that change has gone
        // ahead (stderr says so), and until a copy is published again each
        // later change makes its copy first on the game thread, or is refused.
        fs::create_directories(history / "1.bin" / "blocked");
        CHECK(g.call("NtOpenFile", {handle, 0xC0100000, save_name, iosb, 0, 0x60}) == 0);
        const uint32_t unkept = g.u32(handle);
        CHECK(g.call("NtWriteFile", {unkept, 0, 0, 0, iosb, text, 1, 0}) == 0);
        CHECK(g.call("NtClose", {unkept}) == 0);
        host::finish_file_work();
        CHECK(fs::is_directory(history / "1.bin" / "blocked"));  // the history there was, untouched
        // An unfinished copy of an earlier run that can't be published either stays for the next time.
        const fs::path unfinished = history / ".history-1-0";
        fs::create_directories(unfinished);
        std::ofstream(unfinished / "incoming.bin", std::ios::binary) << "earlier";
        CHECK(g.call("NtOpenFile", {handle, 0xC0100000, save_name, iosb, 0, 0x60}) == 0);
        const uint32_t refused = g.u32(handle);
        CHECK(g.call("NtWriteFile", {refused, 0, 0, 0, iosb, text, 1, 0}) == 0xC0000022 && g.u32(iosb + 4) == 0);
        CHECK(g.call("NtClose", {refused}) == 0);
        CHECK(fs::is_regular_file(unfinished / "incoming.bin"));
        fs::remove_all(history / "1.bin");
        CHECK(g.call("NtOpenFile", {handle, 0xC0100000, save_name, iosb, 0, 0x60}) == 0);
        const uint32_t kept_first = g.u32(handle);
        CHECK(g.call("NtWriteFile", {kept_first, 0, 0, 0, iosb, text, 1, 0}) == 0);
        CHECK(fs::is_regular_file(history / "1.bin") && fs::file_size(history / "1.bin") == 2);  // before the write returned
        CHECK(fs::is_regular_file(history / "2.bin") && fs::file_size(history / "2.bin") == 7 && !fs::exists(unfinished));
        CHECK(g.call("NtClose", {kept_first}) == 0);
        host::finish_file_work();
        CHECK(fs::file_size(root / "hdd" / "partition1" / "save.dat") == 2);

        CHECK(g.call("NtOpenFile", {handle, 0xC0100000, save_name, iosb, 0, 0x60}) == 0);
        const uint32_t rw = g.u32(handle);
        // Negative offsets and short structures are refused, the position kept.
        g.put32(off, 0);
        g.put32(off + 4, 0x80000000u);
        CHECK(g.call("NtReadFile", {rw, 0, 0, 0, iosb, buf, 1, off}) == 0xC000000D && g.u32(iosb + 4) == 0);
        CHECK(g.call("NtWriteFile", {rw, 0, 0, 0, iosb, text, 1, off}) == 0xC000000D);
        CHECK(g.call("NtSetInformationFile", {rw, iosb, off, 8, 14}) == 0xC000000D);
        CHECK(g.call("NtSetInformationFile", {rw, iosb, off, 1, 20}) == 0xC0000004);
        CHECK(g.call("NtSetInformationFile", {rw, iosb, off, 0, 13}) == 0xC0000004);
        // Deleting needs DELETE access, by disposition or on close (the kernel's checks).
        g.put32(buf, 1);
        CHECK(g.call("NtSetInformationFile", {rw, iosb, buf, 1, 13}) == 0xC0000022);
        CHECK(g.call("NtCreateFile", {handle, 0xC0100000, save_name, iosb, 0, 0x80, 0, 3, 0x1060}) == 0xC0000022);
        CHECK(g.call("NtQueryInformationFile", {rw, iosb, buf, 8, 14}) == 0 && g.u32(buf) == 0 && g.u32(buf + 4) == 0);
        // A handle that isn't one: its IO_STATUS_BLOCK says so too.
        CHECK(g.call("NtReadFile", {0xFFFCu, 0, 0, 0, iosb, buf, 1, 0}) == 0xC0000008 && g.u32(iosb) == 0xC0000008);
        // FILE_WRITE_TO_END_OF_FILE is the NT sentinel, not a negative seek.
        g.put32(off, 0xFFFFFFFFu);
        g.put32(off + 4, 0xFFFFFFFFu);
        CHECK(g.call("NtWriteFile", {rw, 0, 0, 0, iosb, text, 1, off}) == 0);
        CHECK(fs::file_size(root / "hdd" / "partition1" / "save.dat") == 3);
        g.put32(off, 0);
        g.put32(off + 4, 0);
        CHECK(g.call("NtReadFile", {rw, 0, 0, 0, iosb, buf, 8, off}) == 0 && g.u32(iosb + 4) == 3);
        CHECK(g.call("NtFlushBuffersFile", {rw, iosb}) == 0);  // a read's EOF on a read/write handle is no failure
        CHECK(g.call("NtClose", {rw}) == 0);
        // A read-only handle on a writable partition sees another's growth.
        CHECK(g.call("NtOpenFile", {handle, 0x80100000, save_name, iosb, 0, 0x60}) == 0);
        const uint32_t reader = g.u32(handle);
        CHECK(g.call("NtReadFile", {reader, 0, 0, 0, iosb, buf, 8, 0}) == 0 && g.u32(iosb + 4) == 3);
        {
            std::ofstream grow(root / "hdd" / "partition1" / "save.dat", std::ios::binary | std::ios::app);
            grow << "more";
        }
        CHECK(g.call("NtReadFile", {reader, 0, 0, 0, iosb, buf, 8, 0}) == 0 && g.u32(iosb + 4) == 4);
        CHECK(g.call("NtReadFile", {reader, 0, 0, 0, iosb, buf, 8, 0}) == 0xC0000011);
        CHECK(g.call("NtClose", {reader}) == 0);
        // Deleting a save keeps it in the history first.
        CHECK(g.call("NtOpenFile", {handle, 0xC0110000, save_name, iosb, 0, 0x60}) == 0);
        const uint32_t doomed = g.u32(handle), yes = g.alloc(4);
        g.ram[yes] = 1;
        CHECK(g.call("NtSetInformationFile", {doomed, iosb, yes, 1, 13}) == 0);
        CHECK(g.call("NtClose", {doomed}) == 0);
        CHECK(!fs::exists(root / "hdd" / "partition1" / "save.dat"));
        host::finish_file_work();
        CHECK(fs::file_size(history / "1.bin") == 7);
#if !defined(_WIN32)
        // A real write failure is never success, and stays one through the
        // flush, another write and the close.
        if (fs::exists("/dev/full")) {
            fs::create_directories(root / "hdd" / "partition3");
            fs::create_symlink("/dev/full", root / "hdd" / "partition3" / "full", ec);
            CHECK(g.call("NtOpenFile", {handle, 0xC0100000, g.attributes("\\Device\\Harddisk0\\Partition3\\full"), iosb, 0, 0x60}) == 0);
            const uint32_t full = g.u32(handle);
            CHECK(g.call("NtWriteFile", {full, 0, 0, 0, iosb, text, 1, 0}) == 0xC0000022 && g.u32(iosb + 4) == 0);
            CHECK(g.call("NtFlushBuffersFile", {full, iosb}) == 0xC0000022);
            CHECK(g.call("NtWriteFile", {full, 0, 0, 0, iosb, text, 1, 0}) == 0xC0000022);
            CHECK(g.call("NtClose", {full}) == 0xC0000022);
        }
#endif
        // Past the end of a file: a write there fills the gap with zeros, a
        // read there is the end of the file and leaves the position where it
        // was, and the size set on the file (FileEndOfFileInformation) grows
        // it with zeros or cuts it short.
        {
            CHECK(g.call("NtCreateFile", {handle, 0xC0100000, g.attributes("\\Device\\Harddisk0\\Partition3\\gap.bin"), iosb, 0, 0x80, 0, 5, 0x60}) == 0);
            const uint32_t gap = g.u32(handle), at = g.alloc(8), eof = g.alloc(8);
            CHECK(g.call("NtWriteFile", {gap, 0, 0, 0, iosb, g.bytes("abc", 3), 3, 0}) == 0);
            g.put32(at, 8);
            g.put32(at + 4, 0);
            CHECK(g.call("NtWriteFile", {gap, 0, 0, 0, iosb, g.bytes("Z", 1), 1, at}) == 0 && g.u32(iosb + 4) == 1);
            std::memset(g.ram.get() + buf, 0xEE, 16);
            g.put32(at, 0);
            CHECK(g.call("NtReadFile", {gap, 0, 0, 0, iosb, buf, 16, at}) == 0 && g.u32(iosb + 4) == 9);
            CHECK(std::memcmp(g.ram.get() + buf, "abc\0\0\0\0\0Z", 9) == 0);
            g.put32(at, 20);
            CHECK(g.call("NtReadFile", {gap, 0, 0, 0, iosb, buf, 4, at}) == 0xC0000011 && g.u32(iosb + 4) == 0);
            CHECK(g.call("NtQueryInformationFile", {gap, iosb, buf, 8, 14}) == 0 && g.u32(buf) == 9);  // position unmoved
            g.put32(eof, 16);
            g.put32(eof + 4, 0);
            CHECK(g.call("NtSetInformationFile", {gap, iosb, eof, 8, 20}) == 0);
            CHECK(g.call("NtQueryInformationFile", {gap, iosb, buf, 24, 5}) == 0 && g.u32(buf + 8) == 16);
            g.put32(eof, 2);
            CHECK(g.call("NtSetInformationFile", {gap, iosb, eof, 8, 20}) == 0);
            g.put32(at, 0);
            CHECK(g.call("NtReadFile", {gap, 0, 0, 0, iosb, buf, 16, at}) == 0 && g.u32(iosb + 4) == 2);
            CHECK(g.call("NtClose", {gap}) == 0);
            host::finish_file_work();
            CHECK(fs::file_size(root / "hdd" / "partition3" / "gap.bin") == 2);
        }
        g.put32(off, 0);
        g.put32(off + 4, 0);  // later raw-device tests use ordinary offsets

        // Formatting a cache partition: the FATX header empties it and sets
        // its cluster size, which the volume then reports.
        fs::create_directories(root / "hdd" / "partition3" / "old");
        CHECK(g.call("NtOpenFile", {handle, 0xC0100000, g.attributes("\\Device\\Harddisk0\\Partition3"), iosb, 0, 0x18}) == 0);
        const uint32_t raw = g.u32(handle), geo = g.alloc(32);
        CHECK(g.call("NtDeviceIoControlFile", {raw, 0, 0, 0, iosb, 0x74004, 0, 0, geo, 32}) == 0);
        CHECK(g.u32(geo) == 0x80000 && g.u32(geo + 8) == 0x2EE00000 && g.u32(geo + 20) == 3);
        std::memset(g.ram.get() + buf, 0, 0x1000);
        std::memcpy(g.ram.get() + buf, "FATX", 4);
        g.put32(buf + 8, 128);  // SectorsPerCluster: 64 KB clusters
        CHECK(g.call("NtWriteFile", {raw, 0, 0, 0, iosb, buf, 0x1000, off}) == 0);
        CHECK(g.call("NtFsControlFile", {raw, 0, 0, 0, iosb, 0x90020, 0, 0, 0, 0}) == 0 && g.call("NtClose", {raw}) == 0);
        CHECK(!fs::exists(root / "hdd" / "partition3" / "old"));
        CHECK(g.call("NtOpenFile", {handle, 0x80100001, g.attributes("\\Device\\Harddisk0\\Partition3\\"), iosb, 3, 0x21}) == 0);
        CHECK(g.call("NtQueryVolumeInformationFile", {g.u32(handle), iosb, buf, 24, 3}) == 0);
        CHECK(g.u32(buf) == 0x2EE00000 / 0x10000 && g.u32(buf + 16) == 128 && g.u32(buf + 20) == 512);

        // The configuration area: sectors read back what was written, and zero before.
        CHECK(g.call("NtOpenFile", {handle, 0xC0100000, g.attributes("\\Device\\Harddisk0\\partition0"), iosb, 3, 0x10}) == 0);
        const uint32_t cfg = g.u32(handle);
        g.put32(off, 0x800);
        CHECK(g.call("NtReadFile", {cfg, 0, 0, 0, iosb, buf, 0x200, off}) == 0 && g.u32(buf) == 0);
        g.put32(buf, 0x97315286);
        CHECK(g.call("NtWriteFile", {cfg, 0, 0, 0, iosb, buf, 0x200, off}) == 0);
        g.put32(buf, 0);
        CHECK(g.call("NtReadFile", {cfg, 0, 0, 0, iosb, buf, 0x200, off}) == 0 && g.u32(buf) == 0x97315286);
        CHECK(g.call("NtClose", {cfg}) == 0);
        host::finish_file_work();  // nothing still open on the closer's thread
        fs::remove_all(root, ec);

        // A slip in an option's name finds the option; another word doesn't.
        {
            constexpr const char* known[] = {"--fullscreen", "--frames", "--mute", "--gpu"};
            CHECK(host::nearest_option("--fulscreen", known) == "--fullscreen" && host::nearest_option("--frame", known) == "--frames");
            CHECK(host::nearest_option("--something", known).empty());
        }

        // The disc warm-up reads the game's folders, not the bonus launcher's
        // or what the player keeps beside them.
        CHECK(host::warm_disc_wanted(fs::path("bundles") / "Common.dat"));
        CHECK(host::warm_disc_wanted(fs::path("XWaveBank") / "a" / "b.xwb"));
        CHECK(host::warm_disc_wanted(fs::path("movie") / "005a6df1"));
        CHECK(!host::warm_disc_wanted(fs::path("Videos") / "NBA.xmv"));
        CHECK(!host::warm_disc_wanted(fs::path("Other PNGs") / "TopSpin.png"));
        CHECK(!host::warm_disc_wanted(fs::path("cdxmedia") / "cdx.xwb"));
        CHECK(!host::warm_disc_wanted(fs::path("cdx.xbe")));
        // A folder named outside any one code page: not an exception (on Windows, path::string()'s).
        CHECK(!host::warm_disc_wanted(fs::path(u8"保存-é-Ж") / "a.bin"));
        CHECK(!host::warm_disc_wanted(fs::path("bundles")));
        CHECK(!host::warm_disc_wanted(fs::path()));
    }

    // SHA-1 and HMAC-SHA1 (the kernel's XcSHA*, XcHMAC): FIPS 180 and RFC 2202 vectors.
    {
        auto hex = [](const std::array<uint8_t, 20>& d) {
            std::string s;
            for (uint8_t b : d) s += strf("%02x", b);
            return s;
        };
        host::Sha1 s;
        s.update(reinterpret_cast<const uint8_t*>("abc"), 3);
        CHECK(hex(s.final()) == "a9993e364706816aba3e25717850c26c9cd0d89d");
        host::Sha1 m;  // a million 'a's, in uneven pieces across block boundaries
        const std::string chunk(997, 'a');
        size_t left = 1000000;
        while (left) {
            const size_t n = std::min(left, chunk.size());
            m.update(reinterpret_cast<const uint8_t*>(chunk.data()), n);
            left -= n;
        }
        CHECK(hex(m.final()) == "34aa973cd4c4daa4f61eeb2bdbad27316534016f");
        const uint8_t key[20] = {0x0b, 0x0b, 0x0b, 0x0b, 0x0b, 0x0b, 0x0b, 0x0b, 0x0b, 0x0b,
                                 0x0b, 0x0b, 0x0b, 0x0b, 0x0b, 0x0b, 0x0b, 0x0b, 0x0b, 0x0b};
        CHECK(hex(host::hmac_sha1(key, 20, reinterpret_cast<const uint8_t*>("Hi "), 3, reinterpret_cast<const uint8_t*>("There"), 5)) ==
              "b617318655057264e28bc0b6fb378c8ef146be00");
        const std::string big(80, '\xaa');  // a key longer than a block is hashed first
        CHECK(hex(host::hmac_sha1(reinterpret_cast<const uint8_t*>(big.data()), 80,
                                  reinterpret_cast<const uint8_t*>("Test Using Larger Than Block-Size Key - Hash Key First"), 54)) ==
              "aa4ae5e15272d00e95705637ce8a3b55ed402112");
    }

    // The MMX helpers WMADEC's lifted code uses: arithmetic shifts (past the
    // width, the sign everywhere), saturating packs, pmaddwd.
    {
        namespace mmx = rt::mmx;
        CHECK(mmx::sar<int16_t>(0x8000'7FFF'FFFE'0004ull, 1) == 0xC000'3FFF'FFFF'0002ull);
        CHECK(mmx::sar<int16_t>(0x8000'7FFF'0001'F000ull, 15) == 0xFFFF'0000'0000'FFFFull);
        CHECK(mmx::sar<int16_t>(0x8000'7FFF'0001'F000ull, 40) == 0xFFFF'0000'0000'FFFFull);
        CHECK(mmx::sar<int32_t>(0x8000'0000'0000'0010ull, 4) == 0xF800'0000'0000'0001ull);
        CHECK(mmx::packssdw(0xFFFF'8000'0001'0000ull, 0x0000'0005'FFFF'FFFFull) == 0x0005'FFFF'8000'7FFFull);
        CHECK(mmx::packuswb(0x0100'FFFF'007F'0080ull, 0) == 0x00000000'FF00'7F80ull);
        CHECK(mmx::pmaddwd(0x0002'0003'FFFF'0004ull, 0x0005'0006'0007'0008ull) == (uint64_t(2 * 5 + 3 * 6) << 32 | uint32_t(-7 + 32)));
        CHECK(mmx::add<uint32_t>(0xFFFF'FFFF'0000'0001ull, 0x0000'0001'0000'0001ull) == 0x0000'0000'0000'0002ull);
        // Each operation's host vector instruction against its definition:
        // the edges of every lane (the saturations, the signs) and 200,000
        // random pairs, with every shift count there is.
        {
            uint64_t x = 0x9E3779B97F4A7C15ull;
            auto next = [&] { return x ^= x << 13, x ^= x >> 7, x ^= x << 17; };
            static const uint16_t edges[] = {0, 1, 2, 0x7F, 0x80, 0xFF, 0x100, 0x7FFE, 0x7FFF, 0x8000, 0x8001, 0xFF7F, 0xFF80, 0xFFFE, 0xFFFF};
            auto same = [&](uint64_t a, uint64_t b) {
                namespace s = mmx::scalar;
                bool ok = mmx::paddw(a, b) == s::paddw(a, b) && mmx::paddsw(a, b) == s::paddsw(a, b) && mmx::psubusw(a, b) == s::psubusw(a, b) &&
                          mmx::psubsw(a, b) == s::psubsw(a, b) && mmx::pmullw(a, b) == s::pmullw(a, b) && mmx::pmulhw(a, b) == s::pmulhw(a, b) &&
                          mmx::pmaddwd(a, b) == s::pmaddwd(a, b) && mmx::packssdw(a, b) == s::packssdw(a, b) &&
                          mmx::packsswb(a, b) == s::packsswb(a, b) && mmx::packuswb(a, b) == s::packuswb(a, b);
                ok = ok && mmx::add<uint8_t>(a, b) == s::add<uint8_t>(a, b) && mmx::add<uint16_t>(a, b) == s::add<uint16_t>(a, b) &&
                     mmx::add<uint32_t>(a, b) == s::add<uint32_t>(a, b) && mmx::add<uint64_t>(a, b) == s::add<uint64_t>(a, b) &&
                     mmx::sub<uint8_t>(a, b) == s::sub<uint8_t>(a, b) && mmx::sub<uint16_t>(a, b) == s::sub<uint16_t>(a, b) &&
                     mmx::sub<uint32_t>(a, b) == s::sub<uint32_t>(a, b) && mmx::sub<uint64_t>(a, b) == s::sub<uint64_t>(a, b);
                for (const bool high : {false, true})
                    ok = ok && mmx::unpack<uint8_t>(a, b, high) == s::unpack<uint8_t>(a, b, high) &&
                         mmx::unpack<uint16_t>(a, b, high) == s::unpack<uint16_t>(a, b, high) &&
                         mmx::unpack<uint32_t>(a, b, high) == s::unpack<uint32_t>(a, b, high);
                return ok;
            };
            auto shifts = [&](uint64_t a, uint64_t n) {
                namespace s = mmx::scalar;
                return mmx::shl<uint16_t>(a, n) == s::shl<uint16_t>(a, n) && mmx::shl<uint32_t>(a, n) == s::shl<uint32_t>(a, n) &&
                       mmx::shl<uint64_t>(a, n) == s::shl<uint64_t>(a, n) && mmx::shr<uint16_t>(a, n) == s::shr<uint16_t>(a, n) &&
                       mmx::shr<uint32_t>(a, n) == s::shr<uint32_t>(a, n) && mmx::shr<uint64_t>(a, n) == s::shr<uint64_t>(a, n) &&
                       mmx::sar<int16_t>(a, n) == s::sar<int16_t>(a, n) && mmx::sar<int32_t>(a, n) == s::sar<int32_t>(a, n);
            };
            bool pairs = true, counts = true;
            for (const uint16_t e1 : edges)
                for (const uint16_t e2 : edges) {
                    const uint64_t a = uint64_t(e1) * 0x0001'0001'0001'0001ull, b = uint64_t(e2) | uint64_t(e2) << 16 | uint64_t(e1) << 32 | uint64_t(e2) << 48;
                    pairs = pairs && same(a, b) && same(b, a);
                }
            for (int k = 0; k < 200000; ++k) {
                const uint64_t a = next(), b = next();
                pairs = pairs && same(a, b);
                counts = counts && shifts(a, uint64_t(k) % 70) && shifts(b, k % 1000 == 0 ? next() : uint64_t(k) % 33);
            }
            CHECK(pairs);
            CHECK(counts);
        }
    }

    // The sound log's lines: a stream out of data for a while, its name found
    // late, and what is still playing when the file is closed.
    {
        const auto path = scratch() / "ghoulies-log.tsv";
        {
            host::SoundLog log(utf8_path(path));
            CHECK(log.ok());
            host::SoundLog::State s;
            log.start(48000, {0x100, "stream", "", -1, 2, 44100, 0x5000, 64, "0:0"}, s);
            log.name(0x100, "Gbank:1/2", 4);
            s.loudest = 0.5f, s.last = 0.1f;
            log.block(0x100, 24000, s);
            s.waiting = true, s.volume = -600;
            log.block(0x100, 4800, s), log.block(0x100, 4800, s);
            s.waiting = false;
            log.block(0x100, 4800, s);
            s.paused = true;
            log.block(0x100, 4800, s);
            log.end(91200, 0x100, "stopped");
            log.end(91200, 0x100, "stopped");  // (it isn't playing any more)
            log.start(96000, {0x200, "buffer", "Gbank:3/4", 2, 1, 22050, 0x6000, 32, "0:0"}, {});
            log.close(144000);
        }
        std::ifstream in(path);
        std::string head, first, second, more;
        std::getline(in, head), std::getline(in, first), std::getline(in, second);
        CHECK(first.starts_with("sound\t1.0000\t1.9000\t00000100\tstream\tGbank:1/2\t4\t2\t44100\t") && first.find("\t-600..0\t") != std::string::npos);
        CHECK(first.ends_with("\t-6.0\t0.6000\t0.2000\t1\t0.1000\tstopped\t-20.0\t1.5000-1.7000,1.8000-"));
        CHECK(second.starts_with("sound\t2.0000\t3.0000\t00000200\t") && second.find("\tstill playing\t") != std::string::npos);
        CHECK(!std::getline(in, more));
        in.close();
        std::filesystem::remove(path);
    }

    // A real DirectSound mixer starts on another thread and must be joined
    // before its guest RAM goes away. Shutdown finalises the capture, twice safely.
    {
        const auto wav_path = scratch() / std::filesystem::path(u8"ghoulies-mixer-é.wav");
        Guest guest;
        host::vm().init(guest.ram.get(), 0x10000, 0x80000);
        const auto log_path = scratch() / "ghoulies-sounds.tsv", heard_path = scratch() / "ghoulies-heard.wav";
        {
            // The run ends while the sound plays: its last frame is brought down
            // to silence behind the queue. (Told by a second settle, which then
            // adds nothing; the device takes next to nothing meanwhile.)
            SDL_SetHint(SDL_HINT_AUDIO_DRIVER, "dummy");
            SDL_SetHint(SDL_HINT_AUDIO_DUMMY_TIMESCALE, "20");
            platform::AudioOut speakers;
            CHECK(speakers.start(48000, 2));
            host::register_dsound({}, &speakers);
            const std::vector<float> loud(480 * 2, 0.5f);
            speakers.push(loud.data(), 480);
            host::shutdown_dsound();
            const int queued = speakers.queued_frames();
            speakers.settle();
            CHECK(queued >= 0 && speakers.queued_frames() <= queued);
            SDL_ResetHint(SDL_HINT_AUDIO_DUMMY_TIMESCALE);
            SDL_ResetHint(SDL_HINT_AUDIO_DRIVER);
        }
        host::register_dsound(utf8_path(wav_path), nullptr);
        host::follow_sounds(utf8_path(log_path), utf8_path(heard_path), 6);
        const auto* create = host::xdk_symbol("DirectSoundCreate");
        CHECK(create != nullptr);
        if (create) {
            const uint32_t device_out = guest.alloc(4);
            CHECK(guest.call_xdk("DirectSoundCreate", {0, device_out, 0}) == 0);
            const uint32_t device = guest.u32(device_out);
            const uint32_t desc = guest.alloc(24), format = guest.alloc(18), result = guest.alloc(4);
            const uint32_t ptr1 = guest.alloc(4), len1 = guest.alloc(4), ptr2 = guest.alloc(4), len2 = guest.alloc(4);
            guest.put32(format, 1 | (1u << 16));  // PCM, mono
            guest.put32(format + 4, 22050); guest.put32(format + 8, 22050);
            guest.put32(format + 12, 1 | (8u << 16));  // 8-bit, one byte per frame
            guest.put32(desc, 24); guest.put32(desc + 12, format);
            for (const uint32_t bytes : {1u, 2u, 3u, 5u, 6u, 7u, 4099u}) {
                guest.put32(desc + 8, bytes);
                uint32_t owned = 0;
                const auto reserved = host::vm().reserved_bytes();
                uint64_t after_first = 0;
                for (int reuse = 0; reuse < 2; ++reuse) {
                    CHECK(guest.call_xdk("IDirectSound_CreateSoundBuffer", {device, desc, result, 0}) == 0);
                    const uint32_t handle = guest.u32(result);
                    CHECK(guest.call_xdk("IDirectSoundBuffer_Lock", {handle, 0, 0, ptr1, len1, ptr2, len2, 2}) == 0);
                    const uint32_t data = guest.u32(ptr1);
                    CHECK(guest.u32(len1) == bytes && guest.u32(ptr2) == 0 && guest.u32(len2) == 0);
                    CHECK(data >= 0x10000 && uint64_t(data) + bytes <= 0x80000);
                    if (!reuse) { owned = data; after_first = host::vm().reserved_bytes(); }
                    else { CHECK(data == owned); CHECK(host::vm().reserved_bytes() == after_first); }
                    CHECK(after_first >= reserved);
                    CHECK(std::all_of(guest.ram.get() + data, guest.ram.get() + data + bytes, [](uint8_t b) { return b == 0; }));
                    // Wrapping a lock must describe the tail then the head.
                    const uint32_t count = std::min(bytes, 3u);
                    CHECK(guest.call_xdk("IDirectSoundBuffer_Lock", {handle, bytes - 1, count, ptr1, len1, ptr2, len2, 0}) == 0);
                    CHECK(guest.u32(ptr1) == data + bytes - 1 && guest.u32(len1) == 1);
                    CHECK(guest.u32(ptr2) == (count > 1 ? data : 0) && guest.u32(len2) == count - 1);
                    std::memset(guest.ram.get() + data, 0xA5, bytes);
                    CHECK(guest.call_xdk("IDirectSoundBuffer_Release", {handle}) == 0);
                }
            }
            {
                // A playing buffer's notifications aren't changed: the
                // original's DSERR_INVALIDCALL, not a stop. A pitch past the
                // mixer's range reads back at its end, not wrapped.
                guest.put32(desc + 8, 4096);
                CHECK(guest.call_xdk("IDirectSound_CreateSoundBuffer", {device, desc, result, 0}) == 0);
                const uint32_t handle = guest.u32(result), props = guest.alloc(0x5C);
                CHECK(guest.call_xdk("IDirectSoundBuffer_Play", {handle, 0, 0, 1}) == 0);
                CHECK(guest.call_xdk("IDirectSoundBuffer_SetNotificationPositions", {handle, 0, 0}) == 0x88780032);
                CHECK(guest.call_xdk("IDirectSoundBuffer_Stop", {handle}) == 0);
                CHECK(guest.call_xdk("IDirectSoundBuffer_SetNotificationPositions", {handle, 0, 0}) == 0);
                CHECK(guest.call_xdk("IDirectSoundBuffer_SetPitch", {handle, 40000}) == 0);
                CHECK(guest.call_xdk("IDirectSoundBuffer_GetVoiceProperties", {handle, props}) == 0);
                CHECK(guest.u32(props + 0x44) == 32767);
                CHECK(guest.call_xdk("IDirectSoundBuffer_Release", {handle}) == 0);
            }
            {
                // A steady level through a source: its bins changed while it
                // plays, then stopped. No speaker takes either in one step
                // (looked for in the capture below).
                guest.put32(desc + 8, 4096);
                CHECK(guest.call_xdk("IDirectSound_CreateSoundBuffer", {device, desc, result, 0}) == 0);
                const uint32_t sound = guest.u32(result);
                CHECK(guest.call_xdk("IDirectSoundBuffer_Lock", {sound, 0, 0, ptr1, len1, ptr2, len2, 2}) == 0);
                std::memset(guest.ram.get() + guest.u32(ptr1), 0xC0, 4096);
                guest.put32(desc + 4, 0x2000), guest.put32(desc + 8, 0);
                CHECK(guest.call_xdk("IDirectSound_CreateSoundBuffer", {device, desc, result, 0}) == 0);
                const uint32_t source = guest.u32(result), bins = guest.alloc(8), pairs = guest.alloc(16);
                guest.put32(bins, 1), guest.put32(bins + 4, pairs), guest.put32(pairs, 0), guest.put32(pairs + 4, 0);
                CHECK(guest.call_xdk("IDirectSoundBuffer_SetMixBins", {source, bins}) == 0);
                guest.put32(bins, 0);
                CHECK(guest.call_xdk("IDirectSoundBuffer_SetMixBins", {sound, bins}) == 0);
                CHECK(guest.call_xdk("IDirectSoundBuffer_SetOutputBuffer", {sound, source}) == 0);
                CHECK(guest.call_xdk("IDirectSoundBuffer_Play", {sound, 0, 0, 1}) == 0);
                std::this_thread::sleep_for(std::chrono::milliseconds(15));
                guest.put32(bins, 2), guest.put32(pairs, 2), guest.put32(pairs + 8, 5), guest.put32(pairs + 12, 0);
                CHECK(guest.call_xdk("IDirectSoundBuffer_SetMixBins", {source, bins}) == 0);
                std::this_thread::sleep_for(std::chrono::milliseconds(15));
                CHECK(guest.call_xdk("IDirectSoundBuffer_Stop", {sound}) == 0);
                CHECK(guest.call_xdk("IDirectSoundBuffer_Release", {sound}) == 0);
            }
            {
                // A cutscene that runs fast: a sound of 1.5 s, the clock moved
                // on by 1.6. It is over then, as it would be, and was unheard.
                constexpr uint32_t kLong = 33075;
                std::this_thread::sleep_for(std::chrono::milliseconds(15));  // (the last sound's end is heard)
                guest.put32(desc + 4, 0), guest.put32(desc + 8, kLong);
                CHECK(guest.call_xdk("IDirectSound_CreateSoundBuffer", {device, desc, result, 0}) == 0);
                const uint32_t line = guest.u32(result), status = guest.alloc(4);
                CHECK(guest.call_xdk("IDirectSoundBuffer_Lock", {line, 0, 0, ptr1, len1, ptr2, len2, 2}) == 0);
                std::memset(guest.ram.get() + guest.u32(ptr1), 0xFF, kLong);
                const auto from = std::chrono::steady_clock::now();
                host::unheard_audio(true);
                CHECK(!host::film_heard() && guest.call_xdk("IDirectSoundBuffer_Play", {line, 0, 0, 0}) == 0);
                CHECK(guest.call_xdk("IDirectSoundBuffer_GetStatus", {line, status}) == 0 && (guest.u32(status) & 1));
                for (int k = 0; k < 200; ++k) {
                    host::clock::leap(std::chrono::milliseconds(8));
                    host::pump_audio(guest.c);
                    // (1.37 s, and what the computer itself took: a busy one may be past the sound's end)
                    if (k == 170) CHECK(guest.call_xdk("IDirectSoundBuffer_GetStatus", {line, status}) == 0 &&
                                        ((guest.u32(status) & 1) || std::chrono::steady_clock::now() - from > std::chrono::milliseconds(100)));
                }
                CHECK(guest.call_xdk("IDirectSoundBuffer_GetStatus", {line, status}) == 0 && !(guest.u32(status) & 1));
                CHECK(std::chrono::steady_clock::now() - from < std::chrono::milliseconds(1000));
                host::unheard_audio(false);
                CHECK(guest.call_xdk("IDirectSoundBuffer_Release", {line}) == 0);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(15));
            host::pump_audio(guest.c);
        }
        host::shutdown_dsound(); host::shutdown_dsound();
        CHECK(std::filesystem::file_size(wav_path) > 44);
        std::ifstream wave(wav_path, std::ios::binary);
        char riff[4]{}; wave.read(riff, 4);
        CHECK(std::memcmp(riff, "RIFF", 4) == 0);
        wave.close();
        std::filesystem::remove(wav_path);
        // The sound log has the buffer played and stopped above, and nothing
        // twice; the speakers' own capture has their channels, and as much sound.
        if (create) {
            std::ifstream lines(log_path);
            int sounds = 0;
            for (std::string line; std::getline(lines, line);)
                if (line.starts_with("sound\t")) {
                    ++sounds;
                    CHECK(line.find("\tbuffer\t?\t") != std::string::npos && line.find("\t22050\t") != std::string::npos);
                    CHECK(line.find("\tstopped\t") != std::string::npos || (sounds == 3 && line.find("\tplayed out\t") != std::string::npos));
                }
            CHECK(sounds == 3);
            lines.close();
            std::ifstream heard(heard_path, std::ios::binary);
            char head[44]{};
            heard.read(head, 44);
            CHECK(std::memcmp(head, "RIFF", 4) == 0 && head[22] == 6 && head[32] == 12);
            int loudest[6] = {}, step[6] = {};
            int16_t now[6], last[6] = {};
            while (heard.read(reinterpret_cast<char*>(now), sizeof now))
                for (int k = 0; k < 6; ++k) {
                    loudest[k] = std::max(loudest[k], std::abs(int(now[k])));
                    step[k] = std::max(step[k], std::abs(now[k] - last[k]));
                    last[k] = now[k];
                }
            for (const int k : {0, 2, 5}) CHECK(loudest[k] > 8000 && step[k] < 600 && last[k] == 0);  // (8,208 in one frame before)
            heard.close();
            CHECK((std::filesystem::file_size(heard_path) - 44) % 12 == 0 && std::filesystem::file_size(heard_path) > 44);
            std::filesystem::remove(log_path);
            std::filesystem::remove(heard_path);
        }
    }

    // Another run in the same process has a device of its own, which plays from
    // its own guest's memory: it went on with the last one's, freed by then,
    // and fell wherever the new guest's hadn't been given the same place.
    {
        Guest last, guest;  // (both there, so at two places)
        const auto names = scratch() / "last-run.tsv";  // the last run's sound log
        const auto run = [&](Guest& g, uint8_t high, uint8_t low, const std::filesystem::path& wav) {
            host::vm().init(g.ram.get(), 0x10000, 0x80000);
            host::register_dsound(utf8_path(wav), nullptr);
            if (&g == &last) host::follow_sounds(utf8_path(names), {}, 2);
            const uint32_t desc = g.alloc(24), format = g.alloc(18), result = g.alloc(4), samples = g.alloc(4096);
            for (uint32_t i = 0; i < 4096; ++i) g.ram[samples + i] = i & 32 ? high : low;
            g.put32(format, 1 | (1u << 16));  // PCM, mono, 8-bit
            g.put32(format + 4, 22050), g.put32(format + 8, 22050), g.put32(format + 12, 1 | (8u << 16));
            g.put32(desc, 24), g.put32(desc + 12, format);
            CHECK(g.call_xdk("DirectSoundCreate", {0, result, 0}) == 0);
            const uint32_t device = g.u32(result);
            CHECK(g.call_xdk("IDirectSound_CreateSoundBuffer", {device, desc, result, 0}) == 0);
            const uint32_t sound = g.u32(result);
            CHECK(g.call_xdk("IDirectSoundBuffer_SetBufferData", {sound, samples, 4096}) == 0);
            CHECK(g.call_xdk("IDirectSoundBuffer_Play", {sound, 0, 0, 1}) == 0);
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
            host::pump_audio(g.c);
            CHECK(g.call_xdk("IDirectSound_Release", {device}) == 0);  // (its one reference)
            host::shutdown_dsound();
            host::pump_audio(g.c);  // nothing more is mixed
            // ... and the clock XACT reads goes on: the mix standing still was
            // taken for a computer that had slept, and the clock put back.
            const uint32_t clock = rt::mmio_read32(0xFE80200C, 0);
            host::clock::leap(std::chrono::seconds(6));
            CHECK(rt::mmio_read32(0xFE80200C, 0) - clock >= 6 * 48000 - 1 && rt::mmio_read32(0xFE80200C, 0) - clock < 60 * 48000);
            std::ifstream in(wav, std::ios::binary);
            in.seekg(44);
            int loudest = 0;
            for (int16_t sample; in.read(reinterpret_cast<char*>(&sample), sizeof sample);) loudest = std::max(loudest, std::abs(int(sample)));
            in.close();
            std::error_code gone;
            CHECK(std::filesystem::remove(wav, gone));  // (each run has its capture)
            return loudest;
        };
        CHECK(run(last, 0x80, 0x80, scratch() / "last-run.wav") == 0);
        std::error_code gone;
        CHECK(std::filesystem::remove(names, gone));
        CHECK(run(guest, 0xC0, 0x40, scratch() / "this-run.wav") > 1000);
        CHECK(!std::filesystem::exists(names, gone));  // (not the last run's log again)
    }

    {
        Guest guest;
        host::vm().init(guest.ram.get(), 0x10000, 0x80000);
        host::register_dsound({}, nullptr);
        const uint32_t desc = guest.alloc(24), format = guest.alloc(18), result = guest.alloc(4);
        guest.put32(format, 1 | (1u << 16));  // PCM, mono, 8-bit
        guest.put32(format + 4, 22050), guest.put32(format + 8, 22050), guest.put32(format + 12, 1 | (8u << 16));
        guest.put32(desc, 24), guest.put32(desc + 12, format);
        CHECK(guest.call_xdk("DirectSoundCreate", {0, result, 0}) == 0);
        const uint32_t device = guest.u32(result);
        // A submix released while a voice still feeds it lives on until that voice is gone, or feeds another: the
        // voice holds a reference, as in the library. (It ended the game.)
        const auto make = [&](uint32_t flags, uint32_t bytes) {
            guest.put32(desc + 4, flags), guest.put32(desc + 8, bytes);
            CHECK(guest.call_xdk("IDirectSound_CreateSoundBuffer", {device, desc, result, 0}) == 0);
            return guest.u32(result);
        };
        const uint32_t sound = make(0, 4096), one = make(0x2000, 0), two = make(0x2000, 0);
        CHECK(guest.call_xdk("IDirectSoundBuffer_SetOutputBuffer", {sound, one}) == 0);
        CHECK(guest.call_xdk("IDirectSoundBuffer_SetOutputBuffer", {sound, one}) == 0);  // (again: one reference)
        CHECK(guest.call_xdk("IDirectSoundBuffer_Release", {one}) == 1);
        CHECK(guest.call_xdk("IDirectSoundBuffer_Play", {sound, 0, 0, 1}) == 0);
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
        host::pump_audio(guest.c);
        CHECK(guest.call_xdk("IDirectSoundBuffer_SetOutputBuffer", {sound, two}) == 0);
        CHECK(make(0x2000, 0) == one);  // (gone with the change: its place is given out again)
        CHECK(guest.call_xdk("IDirectSoundBuffer_Release", {two}) == 1);
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
        host::pump_audio(guest.c);
        CHECK(guest.call_xdk("IDirectSoundBuffer_Release", {sound}) == 0);
        const uint32_t next = make(0x2000, 0), after = make(0x2000, 0);
        CHECK((next == sound && after == two) || (next == two && after == sound));
        CHECK(guest.call_xdk("IDirectSoundBuffer_SetOutputBuffer", {make(0, 4096), next}) == 0);
        const uint32_t feeder = guest.u32(result);
        CHECK(guest.call_xdk("IDirectSoundBuffer_SetOutputBuffer", {feeder, 0}) == 0);
        for (const uint32_t b : {one, next, after, feeder}) CHECK(guest.call_xdk("IDirectSoundBuffer_Release", {b}) == 0);
        host::shutdown_dsound();
    }

#if !defined(_WIN32)
    // An access to guest memory that isn't mapped stops the runtime, naming
    // the guest address (guest_ram.cpp's fault handler), in a child process.
    {
        int out[2];
        CHECK(pipe(out) == 0);
        const pid_t child = fork();
        if (child == 0) {
            dup2(out[1], 2);
            std::string why;
            uint8_t* base = host::map_guest_ram(0x100000, &why);
            if (!base) std::_Exit(10);
            base[0x1234] = 1;                                  // RAM: fine
            host::g_lifted_function_at = [](uintptr_t, uintptr_t* offset) { return *offset = 0x1C, 0x00123450u; };
            std::atomic_signal_fence(std::memory_order_seq_cst);  // set before the fault: GCC on ARM64 had it after
            volatile uint8_t* past = base + 0x7FFE1230u;       // the virtual memory, not committed
            *past = 1;
            std::_Exit(11);                                    // not reached
        }
        close(out[1]);
        std::string text;
        char buf[256];
        for (ssize_t n; (n = read(out[0], buf, sizeof buf)) > 0;) text.append(buf, size_t(n));
        close(out[0]);
        int status = 0;
        waitpid(child, &status, 0);
        CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 3);
        CHECK(text.find("guest memory access at 7FFE1230") != std::string::npos);
#if defined(__x86_64__) || defined(__aarch64__)
        // The code that did it, and the game's function there (the hook's answer).
        CHECK(text.find("\n  in the code at ") != std::string::npos);
        CHECK(text.find("the game's function 00123450 (+0x1C)") != std::string::npos);
#endif
    }
    // A write to read-only data (protect_guest_pages: the XBE's read-only
    // sections) stops the runtime, naming the address as read-only data;
    // reading there is fine.
    {
        int out[2];
        CHECK(pipe(out) == 0);
        const pid_t child = fork();
        if (child == 0) {
            dup2(out[1], 2);
            std::string why;
            uint8_t* base = host::map_guest_ram(0x100000, &why);
            if (!base) std::_Exit(10);
            base[0x20010] = 7;
            if (!host::protect_guest_pages(0x1F800, 0x22000, &why)) std::_Exit(12);  // whole host pages only
            base[0x1F900] = 1;                                 // the partial page before stays writable
            if (base[0x20010] != 7) std::_Exit(13);            // reads still work
            volatile uint8_t* ro = base + 0x20010u;
            *ro = 1;
            std::_Exit(11);                                    // not reached
        }
        close(out[1]);
        std::string text;
        char buf[256];
        for (ssize_t n; (n = read(out[0], buf, sizeof buf)) > 0;) text.append(buf, size_t(n));
        close(out[0]);
        int status = 0;
        waitpid(child, &status, 0);
        CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 3);
        CHECK(text.find("wrote to read-only data at 00020010") != std::string::npos);
    }
    // A wrapped register + displacement that faults (here a write to a
    // read-only page in RAM's first 64 KB, protected in the wrap view too)
    // names the wrapped address and says it wrapped.
    {
        int out[2];
        CHECK(pipe(out) == 0);
        const pid_t child = fork();
        if (child == 0) {
            dup2(out[1], 2);
            std::string why;
            uint8_t* base = host::map_guest_ram(0x100000, &why);
            if (!base || !host::protect_guest_pages(0, 0x10000, &why)) std::_Exit(10);
            volatile uint8_t* wrapped = base + (uint64_t(1) << 32) + 0x1010;
            *wrapped = 1;
            std::_Exit(11);                                    // not reached
        }
        close(out[1]);
        std::string text;
        char buf[256];
        for (ssize_t n; (n = read(out[0], buf, sizeof buf)) > 0;) text.append(buf, size_t(n));
        close(out[0]);
        int status = 0;
        waitpid(child, &status, 0);
        CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 3);
        CHECK(text.find("guest memory access at 00001010 (register + displacement past 4 GB") != std::string::npos);
    }
#endif

    // Texture packs (texture_packs.hpp): names both ways, the hash a file
    // format (fixed values), the mip chain, and a dump read back as a
    // replacement through the worker.
    {
        CHECK(host::pack_name(64, 32, 0x0123456789abcdefull) == "64x32_0123456789abcdef.png");
        uint32_t w = 0, h = 0;
        uint64_t hash = 0;
        CHECK(host::pack_hash("64x32_0123456789ABCDEF.PNG", w, h, hash) && w == 64 && h == 32 && hash == 0x0123456789abcdefull);
        CHECK(!host::pack_hash("64x32_0123456789abcde.png", w, h, hash) && !host::pack_hash("64x32_0123456789abcdef.bmp", w, h, hash) &&
              !host::pack_hash("frame_00001.png", w, h, hash));
        // A label after the hash, and DDS files.
        CHECK(host::pack_hash("8x4_0123456789abcdef_front door.png", w, h, hash) && w == 8 && h == 4 && hash == 0x0123456789abcdefull);
        CHECK(host::pack_hash("8x4_0123456789abcdef.old.DDS", w, h, hash) && !host::pack_hash("8x4_0123456789abcdef0.dds", w, h, hash));
        uint8_t bytes[40];
        for (uint8_t i = 0; i < 40; ++i) bytes[i] = uint8_t(i + 1);
        // Names already in packs depend on these values: they must never change.
        CHECK(host::pack_bytes_hash(bytes, sizeof bytes) == 0x4d63b54a1debcf63ull);
        const uint64_t key = host::pack_key(host::pack_bytes_hash(bytes, sizeof bytes), 0x00062129, 0, 0);
        CHECK(key == 0x63fdebc7a435d53dull);
        CHECK(key != host::pack_key(host::pack_bytes_hash(bytes, sizeof bytes), 0x00062128, 0, 0));
        CHECK(key != host::pack_key(host::pack_bytes_hash(bytes, sizeof bytes), 0x00062129, 1, 0));
        CHECK(key != host::pack_key(host::pack_bytes_hash(bytes, sizeof bytes), 0x00062129, 0, 1));
        CHECK(host::pack_bytes_hash(bytes, sizeof bytes) != host::pack_bytes_hash(bytes, sizeof bytes - 1));
        std::vector<uint32_t> px = {0x000000FFu, 0x0000FF00u, 0x00FF0000u, 0xFF000000u, 0, 0, 0, 0};  // 4x2
        host::mip_chain(px, 4, 2, 3);
        CHECK(px.size() == 8 + 2 + 1);
        CHECK(px[8] == 0x00004040u && px[9] == 0x40400000u && px[10] == 0x20202020u);

        // The game's button pictures as the player's own: what each is, and that something is drawn for it.
        {
            using ui::ButtonFace;
            platform::Settings s = platform::default_settings();
            const auto faces = [&](ui::PlayedWith with, const ui::PadNames& names, const platform::PadMap& map) { return ui::button_faces(s, map, with, names, ui::Lang::English); };
            const platform::PadMap plain = platform::default_pad_map();
            s.keys[platform::kCtlA] = {"Left Shift"}, s.keys[platform::kCtlB] = {"Mouse Right"}, s.keys[platform::kCtlX].clear();
            for (uint32_t d = 0; d < 4; ++d) s.keys[platform::kCtlUp + d].clear();
            s.keys[platform::kCtlLeftStickUp] = {"Up"};
            const ui::ButtonFaces keys = faces(ui::PlayedWith::Keyboard, {}, plain);
            CHECK(keys[0].kind == ButtonFace::Key && keys[0].words[0] == "\x07" && keys[1].kind == ButtonFace::Mouse && keys[1].words[0] == "3");
            CHECK(keys[2].kind == ButtonFace::Original && keys[7].kind == ButtonFace::Keys && keys[7].words[0] == "\x01");
            // An Xbox controller: only what the first Xbox's hadn't, or what was exchanged.
            ui::ButtonFaces pad = faces(ui::PlayedWith::Controller, {}, plain);
            CHECK(pad[0].kind == ButtonFace::Original && pad[4].words[0] == "RB" && pad[5].words[0] == "LB" && pad[6].kind == ButtonFace::Original);
            platform::PadMap other = plain;
            std::swap(other[platform::kCtlA], other[platform::kCtlB]);
            pad = faces(ui::PlayedWith::Controller, {}, other);
            CHECK(pad[0].kind == ButtonFace::Round && pad[0].words[0] == "B" && pad[1].words[0] == "A" && pad[3].kind == ButtonFace::Original);
            ui::PadNames sony;
            sony.faces = {ui::PadNames::kCross, ui::PadNames::kCircle, ui::PadNames::kSquare, ui::PadNames::kTriangle};
            sony.shoulders = {"R1", "L1", "L2", "R2"}, sony.xbox = false;
            pad = faces(ui::PlayedWith::Controller, sony, plain);
            CHECK(pad[0].words[0] == "x" && pad[6].kind == ButtonFace::Shoulders && pad[6].words[1] == "R2" && pad[7].kind == ButtonFace::Original);
            for (const ButtonFace& f : faces(ui::PlayedWith::Touch, sony, plain)) CHECK(f.kind == ButtonFace::Original && ui::draw_button(f, 64).empty());
            // On the screen too the layout counts: B does what the game calls A.
            const ui::ButtonFaces drawn_ones = faces(ui::PlayedWith::Touch, sony, other);
            CHECK(drawn_ones[0].words[0] == "B" && drawn_ones[1].words[0] == "A" && drawn_ones[2].kind == ButtonFace::Original && drawn_ones[4].kind == ButtonFace::Original);
            {  // what was played with last, while it's there
                using enum ui::PlayedWith;
                CHECK(ui::played_with({}, true, true) == Controller && ui::played_with({}, false, true) == Touch && ui::played_with({}, false, false) == Keyboard);
                CHECK(ui::played_with(Controller, false, true) == Touch && ui::played_with(Controller, false, false) == Keyboard);
                CHECK(ui::played_with(Controller, true, true) == Controller && ui::played_with(Keyboard, true, true) == Keyboard && ui::played_with(Touch, true, true) == Touch);
            }
            for (const auto& all : {keys, pad})
                for (const ButtonFace& f : all) {
                    if (f.kind == ButtonFace::Original) continue;
                    const std::vector<uint32_t> drawn = ui::draw_button(f, 128);
                    CHECK(drawn.size() == 128 * 128 && drawn[0] == 0 && std::ranges::any_of(drawn, [](uint32_t p) { return p >> 24 == 255; }));
                }
            // A key whose name is long has its sign, all of it where the next picture of a scary scene's row (24 further) doesn't cover it.
            for (const char* name : {"Space", "Return", "Keypad Enter", "Right Shift", "Backspace", "Tab", "CapsLock"}) {
                s.keys[platform::kCtlA] = {name};
                const ButtonFace f = faces(ui::PlayedWith::Keyboard, {}, plain)[0];
                const std::vector<uint32_t> drawn = ui::draw_button(f, 64);
                CHECK(f.words[0].size() == 1 && f.words[0][0] < 0x20 && drawn.size() == 64 * 64);
                bool ink = false, covered = false;
                for (size_t y = 20; y < 42; ++y)
                    for (size_t x = 16; x < 42; ++x)
                        if ((drawn[y * 64 + x] & 255) < 0x80) (x < 37 ? ink : covered) = true;
                CHECK(ink && !covered);
            }
            // The letters are drawn: another word is another picture.
            CHECK(ui::draw_button({ButtonFace::Key, {"Q"}}, 128) != ui::draw_button({ButtonFace::Key, {"W"}}, 128));
        }

        {  // Sharper textures (sharp_textures.hpp).
            CHECK(host::sharp_scale(128, 256) == 4 && host::sharp_scale(512, 64) == 2 && host::sharp_scale(1024, 32) == 1 && host::sharp_scale(256, 2) == 1);
            // One colour stays that colour, to the bit, see-through or not.
            const std::vector<uint32_t> plain(16 * 16, 0x80C04020u);
            CHECK(host::enlarge_sharply(plain, 16, 16, 4, true, false) == std::vector<uint32_t>(64 * 64, 0x80C04020u));
            // An outline: narrower than the graphics card's (whose ramp is a
            // whole texel, four of the new), in its place, never brighter or
            // darker than its two sides, and alike across and down.
            std::vector<uint32_t> across(16 * 16), down(16 * 16);
            for (size_t i = 0; i < across.size(); ++i) across[i] = i % 16 < 8 ? 0xFF282828u : 0xFFC8C8C8u, down[i] = i / 16 < 8 ? 0xFF282828u : 0xFFC8C8C8u;
            const std::vector<uint32_t> wide = host::enlarge_sharply(across, 16, 16, 4, false, false), high = host::enlarge_sharply(down, 16, 16, 4, false, false);
            CHECK(wide.size() == 64 * 64 && high.size() == wide.size());
            size_t between = 0;
            bool held = true, alike = true, middle = true;
            for (size_t y = 0; y < 64; ++y)
                for (size_t x = 0; x < 64; ++x) {
                    const uint32_t one = wide[y * 64 + x] & 255, two = high[x * 64 + y] & 255;
                    held = held && one >= 0x28 && one <= 0xC8 && wide[y * 64 + x] >> 24 == 255;
                    alike = alike && (one > two ? one - two : two - one) <= 1;
                    middle = middle && (x < 32 ? one < 0x78 : one > 0x78);
                    between += y == 32 && one > 0x38 && one < 0xB8;
                }
            CHECK(held && alike && middle && between <= 2);
            // Repeated, its first column's neighbour is its last; else its own.
            CHECK((wide[32 * 64] & 255) == 0x28 && (host::enlarge_sharply(across, 16, 16, 4, true, false)[32 * 64] & 255) > 0x30);
            // Detail: a line darker than its wall more so, by an eighth at
            // most, its colour's kind and what shows through as they were;
            // nothing at 0, nor on a plain wall.
            {
                std::vector<uint32_t> wall(32 * 32, 0x90804020u);
                for (size_t y = 0; y < 32; ++y) wall[y * 32 + 16] = 0x90603018u;
                std::vector<uint32_t> more = wall, none = wall;
                host::bring_out(more, 32, 32, 1, true, true), host::bring_out(none, 32, 32, 0, true, true);
                const uint32_t line = more[10 * 32 + 16];
                CHECK(none == wall && more[10 * 32 + 2] == wall[10 * 32 + 2] && line >> 24 == 0x90);
                CHECK((line >> 16 & 255) < 0x58 && (line >> 16 & 255) > 0x60 - 0x30 && (line >> 16 & 255) / 2 - (line >> 8 & 255) + 1 <= 2);
            }
            // As blocks and back: a grey ramp and what shows through it within a few levels.
            std::vector<uint32_t> ramp(16 * 16);
            for (size_t i = 0; i < ramp.size(); ++i) ramp[i] = uint32_t(i % 16 * 8 + 60) * 0x010101u | uint32_t(i / 16 * 17) << 24;
            for (const bool alpha : {false, true}) {
                gfx::TextureShape shape;
                shape.width = shape.height = 16, shape.compressed = true, shape.color_format = alpha ? 0x0F : 0x0C, shape.bits_per_texel = alpha ? 8 : 4;
                std::vector<uint8_t> blocks;
                host::make_blocks(ramp.data(), 16, 16, alpha, blocks);
                shape.bytes = blocks.size();
                CHECK(blocks.size() == (alpha ? 256u : 128u));
                const gfx::TextureData back = gfx::decode_texture(shape, blocks.data());
                int off = 0;
                CHECK(back.rgba.size() == ramp.size() * 4);
                for (size_t i = 0; i < back.rgba.size(); ++i)
                    off = std::max(off, std::abs(int(back.rgba[i]) - (i % 4 == 3 && !alpha ? 255 : int(ramp[i / 4] >> (8 * (i % 4)) & 255))));
                CHECK(off <= 8);
                // The whole: two levels more, the game's own under them as they were.
                shape.levels = 3;
                blocks.resize(alpha ? 256 + 64 + 16 : 128 + 32 + 8, 0x5A);
                shape.bytes = blocks.size();
                host::PackImage sharp;
                CHECK(host::sharper_texture(shape, blocks.data(), true, true, 0, sharp));
                CHECK(sharp.width == 64 && sharp.levels == 5 && sharp.blocks == (alpha ? gfx::Blocks::Bc3 : gfx::Blocks::Bc1));
                CHECK(sharp.block_data.size() == (4096 + 1024) / (alpha ? 1 : 2) + blocks.size() && std::equal(blocks.rbegin(), blocks.rend(), sharp.block_data.rbegin()));
                // With detail, only the fourth of the game's levels and those below stay.
                shape.levels = 4;
                blocks.insert(blocks.end(), alpha ? 16 : 8, 0x5A);
                CHECK(host::sharper_texture(shape, blocks.data(), true, true, 1, sharp) && std::equal(blocks.rbegin(), blocks.rbegin() + 8, sharp.block_data.rbegin()));
                shape.levels = 1;
                CHECK(!host::sharper_texture(shape, blocks.data(), true, true, 0, sharp));  // (without levels it would shimmer far away)
                // By the packs: asked for, made, drawn; never once it was light or shadow; gone with the setting.
                shape.levels = 3;
                host::TexturePacks packs;
                const std::string mine = host::pack_name(16, 16, 7);
                packs.configure({}, {}, {.blocks = false, .sharpen = 60});
                CHECK(packs.update() && !packs.sharpening() && !packs.active());
                packs.configure({}, {}, {.blocks = true, .sharpen = 60});
                CHECK(packs.update() && packs.active() && packs.sharpens(mine) && !packs.has(mine));
                CHECK(packs.sharpen(mine, shape, blocks.data(), true, true) && packs.has(mine));
                packs.wait_idle();
                CHECK(!packs.update() && packs.ready(mine) && packs.replacement(mine, true)->width == 64);
                packs.keep_plain(mine, "in a test");
                CHECK(!packs.has(mine) && !packs.ready(mine) && !packs.sharpens(mine) && !packs.sharpen(mine, shape, blocks.data(), true, true));
                // (The slider's steps wait until it rests.)
                packs.configure({}, {}, {.blocks = true, .sharpen = 61});
                CHECK(!packs.update());
                std::this_thread::sleep_for(std::chrono::milliseconds(320));
                CHECK(packs.update() && packs.sharpening());
                packs.configure({}, {}, {.blocks = true});
                CHECK(packs.update() && !packs.active());
                // One kept as it is, and then a pack with a file for it: that one is drawn. The game's own is still to save where it is made sharper.
                const std::filesystem::path of_pack = scratch() / "qilin_texture_kept_plain_test";
                const std::string other = host::pack_name(16, 16, 8);
                std::error_code gone;
                std::filesystem::remove_all(of_pack, gone);
                packs.configure({}, of_pack, {.blocks = true, .sharpen = 60});
                CHECK(packs.update() && packs.sharpen(other, shape, blocks.data(), true, true));
                CHECK(packs.has(other) && packs.made_sharper(other) && !packs.made_sharper(mine) && packs.want_dump(other));
                CHECK(packs.dump(mine, 16, 16, ramp));
                packs.wait_idle();
                packs.configure(of_pack, {}, {.blocks = true, .sharpen = 60});
                CHECK(packs.update() && packs.has(mine) && !packs.replacement(mine, true));
                packs.wait_idle();
                CHECK(!packs.update() && packs.ready(mine) && packs.replacement(mine, true) && packs.replacement(mine, true)->width == 16);
                // The slider moved: only what was made sharper is made again. The pack's file isn't read again (it is gone here), nor one lost that is being read.
                CHECK(packs.sharpen(other, shape, blocks.data(), true, true));
                packs.wait_idle();
                CHECK(!packs.update() && packs.ready(other));
                const uint64_t of_file = packs.pictures(mine), of_sharp = packs.pictures(other);
                std::filesystem::remove(of_pack / mine, gone);
                packs.configure(of_pack, {}, {.blocks = true, .sharpen = 30});
                std::this_thread::sleep_for(std::chrono::milliseconds(320));
                CHECK(packs.update() && packs.ready(mine) && packs.pictures(mine) == of_file && !packs.has(other) && packs.pictures(other) != of_sharp);
                CHECK(packs.sharpen(other, shape, blocks.data(), true, true));
                packs.wait_idle();
                CHECK(!packs.update() && packs.ready(other) && packs.ready(mine));
                packs.reload();
                CHECK(packs.update() && !packs.has(mine));
                CHECK(packs.dump(mine, 16, 16, ramp));  // (no dump folder: nothing is written)
                // Too much for what is kept, and never drawn, as its room was left: it goes after a while, and is made again when it is asked for.
                host::TexturePacks small(1);
                small.configure({}, {}, {.blocks = true, .sharpen = 60});
                CHECK(small.update() && small.sharpen(other, shape, blocks.data(), true, true));
                small.wait_idle();
                CHECK(!small.update() && small.ready(other));
                for (int k = 0; k < 700; ++k) small.update();
                CHECK(!small.ready(other) && !small.has(other) && small.sharpen(other, shape, blocks.data(), true, true));
                std::filesystem::remove_all(of_pack, gone);
            }
        }

        const std::filesystem::path dir = scratch() / "qilin_texture_packs_test";
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
        const std::string name = host::pack_name(4, 2, key);
        {
            host::TexturePacks packs;
            CHECK(!packs.update() && !packs.active());
            packs.configure({}, dir / "dump");
            CHECK(packs.update() && packs.active() && packs.dumping() && packs.generation() == 1);
            CHECK(packs.want_dump(name));
            packs.dump(name, 4, 2, std::vector<uint32_t>(px.begin(), px.begin() + 8));
            CHECK(!packs.want_dump(name));
            packs.wait_idle();
            CHECK(std::filesystem::is_regular_file(dir / "dump" / name));
            // The dump as a pack: in a folder in the load folder, read on the worker.
            std::filesystem::create_directories(dir / "load" / "sub", ec);
            std::filesystem::copy_file(dir / "dump" / name, dir / "load" / "sub" / name, ec);
            packs.configure(dir / "load", {});
            CHECK(packs.update() && packs.has(name) && !packs.dumping());
            CHECK(packs.replacement(name, true) == nullptr);  // asked for
            packs.wait_idle();
            CHECK(!packs.update() && packs.ready(name));
            const auto p = packs.replacement(name, true);
            CHECK(p && p->width == 4 && p->height == 2 && p->levels == 3 && p->pixels == px);
            CHECK(packs.replaced() == 1);
            // Pictures made here come before the folder's; one with none leaves it.
            {
                const std::string other = host::pack_name(8, 8, 1);
                const uint64_t was = packs.generation();
                auto mine = std::make_shared<host::PackImage>();
                mine->width = mine->height = 1, mine->pixels = {5};
                packs.set_own({{name, mine}, {other, nullptr}});
                const uint64_t first = packs.own_generation();
                CHECK(first && packs.generation() == was + 1 && packs.own(name) && packs.own(other) && packs.has(name) && !packs.has(other));
                CHECK(packs.ready(name) && packs.replacement(name, false) == mine && packs.replaced() == 1);
                packs.set_own({{name, nullptr}, {other, mine}});
                CHECK(packs.own_generation() != first && packs.generation() == was + 1 && packs.replacement(name, true) == p && packs.has(other));
                packs.set_own({});
                CHECK(!packs.own_generation() && packs.generation() == was + 2 && !packs.own(name) && packs.has(name) && !packs.has(other));
            }
            // Reload: what was read is dropped, the folder read again.
            packs.reload();
            CHECK(packs.update() && packs.has(name) && !packs.ready(name) && packs.generation() == 5);
            // A file that isn't a PNG: said in the log, the game's own texture stays.
            std::filesystem::remove(dir / "load" / "sub" / name, ec);
            std::ofstream(dir / "load" / name, std::ios::binary) << "not a picture";
            packs.reload();
            CHECK(packs.update() && packs.has(name));
            CHECK(packs.replacement(name, false) == nullptr);
            packs.wait_idle();
            CHECK(!packs.update() && !packs.ready(name) && packs.replacement(name, false) == nullptr);
        }
        std::filesystem::remove_all(dir, ec);
    }

    // FSR 3's camera motion (scene_motion.hpp): a D3D perspective camera
    // moved and turned a little; a point of the world on this frame's screen
    // is carried to where it was on the last frame's, its lens found again,
    // and a turn by half the view is a cut.
    {
        namespace sm = host::scene_motion;
        const double fov = 1.0, zn = 0.5, zf = 500, qz = zf / (zf - zn), cot = 1 / std::tan(fov / 2), aspect = 4.0 / 3;
        auto camera = [&](double x, double yaw) {  // view (turned about y, moved along x) then projection: rows
            const double cy = std::cos(yaw), sy = std::sin(yaw);
            const sm::Mat view = {cy, 0, -sy, -cy * x, 0, 1, 0, 0, sy, 0, cy, -sy * x, 0, 0, 0, 1};
            const sm::Mat proj = {cot / aspect, 0, 0, 0, 0, cot, 0, 0, 0, 0, qz, -qz * zn, 0, 0, 1, 0};
            return sm::mul(proj, view);
        };
        const float scale[3] = {320, -240, 1}, offset[3] = {320, 240, 0};
        auto screen = [&](const sm::Mat& clip) {
            float f[16];
            for (int k = 0; k < 16; ++k) f[k] = float(clip[size_t(k)]);
            return sm::screen_matrix(f, scale, offset, 1.0f);
        };
        const sm::Mat before = camera(0, 0), now = camera(0.3, 0.05);
        const sm::Camera cam = sm::find_camera(screen(before), screen(now), now, 640, 480);
        CHECK(cam.found && !cam.cut);
        CHECK(std::abs(cam.fov_y - 1.0f) < 1e-3f && std::abs(cam.near_plane - 0.5f) < 1e-2f && std::abs(cam.far_plane - 500.0f) < 5.0f);
        const double world[4] = {1, 2, 10, 1};
        auto project = [&](const sm::Mat& m, double* x, double* y, double* z) {
            double pv[4] = {};
            for (int r = 0; r < 4; ++r)
                for (int k = 0; k < 4; ++k) pv[r] += m[size_t(r * 4 + k)] * world[k];
            *x = pv[0] / pv[3], *y = pv[1] / pv[3], *z = pv[2] / pv[3];
        };
        double x0, y0, z0, x1, y1, z1, rx = 0, ry = 0;
        project(screen(before), &x0, &y0, &z0);
        project(screen(now), &x1, &y1, &z1);
        CHECK(sm::carry(cam.reproject, x1, y1, z1, &rx, &ry));
        CHECK(std::abs(rx - x0) < 0.01 && std::abs(ry - y0) < 0.01 && std::abs(x1 - x0) > 5);
        CHECK(sm::find_camera(screen(before), screen(camera(0, 0.8)), before, 640, 480).cut);
        // The same screen as a pinhole's, for the ambient occlusion: the
        // point's place before the lens from its pixel and its depth.
        float across = 0, down = 0, mx = 0, my = 0, a = 0, b = 0;
        CHECK(sm::pinhole(screen(now), &across, &down, &mx, &my, &a, &b));
        const double far_off = double(b) / (z1 - double(a)), cy = std::cos(0.05), sy = std::sin(0.05);
        CHECK(std::abs(far_off - (sy * (world[0] - 0.3) + cy * world[2])) < 0.01);
        CHECK(std::abs((x1 - double(mx)) / double(across) * far_off - (cy * (world[0] - 0.3) - sy * world[2])) < 0.01);
        CHECK(std::abs(double(down) - 240 * cot) < 0.1 && std::abs(my - 240) < 0.1f);
        CHECK(!sm::pinhole(sm::Mat{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}, &across, &down, &mx, &my, &a, &b));  // (flat)
        // Straight ahead: a step is none, a cut in or out is one, and so are another lens and a camera on its side.
        const auto ahead = [&](double z) { return sm::mul(before, sm::Mat{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, -z, 0, 0, 0, 1}); };
        const auto cut_to = [&](const sm::Mat& to) { return sm::find_camera(screen(before), screen(to), to, 640, 480).cut; };
        CHECK(!cut_to(ahead(0.4)) && !cut_to(ahead(-0.4)));
        CHECK(cut_to(ahead(8)) && cut_to(ahead(-8)));
        CHECK(!cut_to(sm::mul(sm::Mat{1.1, 0, 0, 0, 0, 1.1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}, before)));
        CHECK(cut_to(sm::mul(sm::Mat{2, 0, 0, 0, 0, 2, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}, before)));
        CHECK(cut_to(sm::mul(before, sm::Mat{0, 1, 0, 0, -1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1})));
    }

    // The occlusion's lens is that of the draws since the depth was cleared:
    // a mirror's room turned over has a draw more or less than the room itself.
    {
        struct Seen {
            uint32_t draws = 0, earlier = 0;
        };
        std::map<uint64_t, Seen> cameras{{1, {889, 0}}};
        const auto lens = [&] { return host::scene_motion::most_since_clear(cameras); };
        CHECK(lens() == &cameras[1]);
        cameras[1].earlier = 889;
        CHECK(!lens());
        for (const uint32_t draws : {888u, 889u, 890u}) {
            cameras[2] = {draws, 0};
            CHECK(lens() == &cameras[2]);
        }
        // FSR 3's camera is the room's too; but something small put over the
        // picture after a clear isn't what the picture is of.
        const auto camera = [&] { return host::scene_motion::camera_of_picture(cameras); };
        for (const uint32_t draws : {888u, 890u, 535u}) {
            cameras[2] = {draws, 0};
            CHECK(camera() == &cameras[2]);
        }
        cameras[2].earlier = cameras[2].draws;
        cameras[3] = {38, 0};
        CHECK(lens() == &cameras[3] && camera() == &cameras[1]);
        cameras.clear();
        CHECK(!camera());
        cameras[3] = {38, 0};
        CHECK(camera() == &cameras[3]);
    }
    // A cut the lens doesn't show, by the game's camera. Of a run at 60 a
    // second: play turned it by 2.2 degrees a frame at most and moved it by
    // 0.9, a hit shook it by 14; the cuts were of 56 degrees and more.
    {
        namespace sm = host::scene_motion;
        const auto eye = [](double degrees, double x, double z) {  // turned about the upright, at (x, 0, z)
            const double a = degrees / 57.29578, cs = std::cos(a), sn = std::sin(a);
            return sm::Mat{cs, 0, sn, -(cs * x + sn * z), 0, 1, 0, 0, -sn, 0, cs, sn * x - cs * z, 0, 0, 0, 1};
        };
        const auto cut = [&](const sm::Mat& to) { return sm::view_cut(eye(30, 100, -40), to, 345.78, 461.03, 640); };
        CHECK(!cut(eye(30, 100, -40)) && !cut(eye(32.2, 100.9, -40)) && !cut(eye(44, 100, -40)) && !cut(eye(16, 100, -40)));
        CHECK(cut(eye(86, 100, -40)) && cut(eye(-26, 100, -40)) && cut(eye(210, 100, -40)));
        CHECK(cut(eye(30, 180, -40)) && cut(eye(30, 100, 60)) && cut(eye(30, 40, -130)));
        // About what stands 50 ahead: a step of 3 degrees is none, another side of it is a cut.
        const auto about = [&](double degrees) {
            const double was = 30 / 57.29578, is = (30 + degrees) / 57.29578;
            return eye(30 + degrees, 100 + 50 * (std::sin(was) - std::sin(is)), -40 - 50 * (std::cos(was) - std::cos(is)));
        };
        CHECK(!cut(about(3)) && cut(about(40)) && cut(about(-40)));
        CHECK(!sm::view_cut(sm::Mat{}, sm::Mat{}, 345.78, 461.03, 640));  // (no camera)
    }
    // What ends the 3D scene, by the draws of a run: the HUD's flat pictures
    // (depth tested or not); not the two a ghoul's end is made of.
    {
        const auto ends = [](bool flat, bool on_screen, bool depth, bool stencil, uint32_t modes, bool darkens = false) {
            return host::scene_motion::ends_scene(flat, on_screen, depth, stencil, modes, darkens);
        };
        CHECK(ends(true, false, true, false, 0x1) && ends(true, false, false, false, 0x21) && ends(false, true, false, false, 0x1));
        CHECK(!ends(false, false, true, true, 0x54420) && !ends(false, false, false, true, 0x21));
        CHECK(!ends(true, false, true, false, 0x54420) && !ends(true, false, false, true, 0x21));  // (were they flat)
        CHECK(!ends(true, false, false, false, 0x1, true));  // a room's light, over what is drawn of it so far
    }
    // A room from a page, by the viewport: a cutscene's 2.35:1 is a room's in
    // any frame, a 4:3 page is none in a wide one, nor is a small picture.
    {
        const auto room = host::scene_motion::shows_room;
        CHECK(room(1, 1, 4.0f / 3) && room(1, 1, 32.0f / 9) && room(1, 0.757f, 16.0f / 9) && room(2.35f * 9 / 32, 1, 32.0f / 9));
        for (const float aspect : {16.0f / 9, 21.0f / 9, 32.0f / 9}) CHECK(!room(4.0f / 3 / aspect, 1, aspect));
        CHECK(!room(0.4f, 0.4f, 32.0f / 9));
    }
    // What a program's position depends on (scene_motion.hpp): the world's
    // row and the camera's, not a constant only a colour reads; all of them
    // through a0.
    {
        namespace vsh = gfx::vsh;
        vsh::Program p;
        vsh::Instruction world, colour, place;
        world.mac = vsh::Mac::Dp4, world.a.kind = vsh::Src::Input, world.b.kind = vsh::Src::Const, world.constant = 2;
        world.temp = 1, world.mac_temp_mask = 8;
        colour.mac = vsh::Mac::Mov, colour.a.kind = vsh::Src::Const, colour.constant = 40, colour.out_mask = 15, colour.out_address = vsh::kD0;
        place.mac = vsh::Mac::Dph, place.a.kind = vsh::Src::Temp, place.a.index = 1, place.b.kind = vsh::Src::Const, place.constant = 70;
        place.out_mask = 8, place.out_address = vsh::kPos, place.final = true;
        p.code = {world, colour, place};
        const auto used = host::scene_motion::position_constants(p);
        CHECK(used[0] == (uint64_t(1) << 2) && used[1] == (uint64_t(1) << 6) && used[2] == 0 && used[3] == 0);
        p.code[0].relative = true;
        CHECK(host::scene_motion::position_constants(p)[3] == ~0ull);
    }

    // A picture's part of the window: whole, bars at the sides, above and
    // below, and at whole multiples of the console's lines.
    {
        const auto is = [](host::hud::Share s, float x, float y) { return std::fabs(s.x - x) < 1e-5f && std::fabs(s.y - y) < 1e-5f; };
        CHECK(is(host::hud::picture_share(1920, 1080, 16.0f / 9), 1, 1) && is(host::hud::picture_share(1920, 1080, 4.0f / 3), 0.75f, 1));
        CHECK(is(host::hud::picture_share(1000, 1000, 2), 1, 0.5f) && is(host::hud::picture_share(1920, 1080, 4.0f / 3, 480), 1280.0f / 1920, 960.0f / 1080));
        CHECK(is(host::hud::picture_share(0, 1080, 2), 1, 1));
    }
    // A flat picture over the whole viewport reaches its edges (hud::cover_edges):
    // a fade half a pixel in, a screen transition half a pixel short, a page
    // in a viewport of its own; a picture past the edges and a small one stay.
    {
        const auto at = [](const host::hud::Cover& k, float x) { return x * k.scale + k.offset; };
        const host::hud::Cover fade = host::hud::cover_edges(0.5f, 640.5f, 0, 640), turn = host::hud::cover_edges(-0.5f, 639.5f, 0, 640),
                               page = host::hud::cover_edges(80.5f, 559.5f, 80, 560);
        CHECK(std::fabs(at(fade, 0.5f)) < 1e-3f && std::fabs(at(fade, 640.5f) - 640.5f) < 1e-3f);
        CHECK(std::fabs(at(turn, -0.5f) + 0.5f) < 1e-3f && std::fabs(at(turn, 639.5f) - 640) < 1e-3f);
        CHECK(std::fabs(at(page, 80.5f) - 80) < 1e-3f && std::fabs(at(page, 559.5f) - 560) < 1e-3f);
        const host::hud::Cover past = host::hud::cover_edges(-100, 740, 0, 640), small = host::hud::cover_edges(0.5f, 8, 0, 640),
                               inside = host::hud::cover_edges(20, 600, 0, 640);
        for (const host::hud::Cover& k : {past, small, inside}) CHECK(k.scale == 1 && k.offset == 0);
        CHECK(host::hud::spans(0.5f, 640.5f, 0, 640) && host::hud::spans(-0.5f, 639.5f, 0, 640) && !host::hud::spans(0.5f, 620, 0, 640));
    }
    // A panel's lines as their rows' quads (hud::rows_of_lines): from the line's
    // own height a row down; lines that aren't level are left as lines.
    {
        const float two[16] = {48, 299, 0, 1, 592, 299, 0, 1, 48, 300, 0, 1, 592, 300, 0, 1}, slanted[8] = {0, 0, 0, 1, 9, 1, 0, 1};
        CHECK(host::hud::lines_across(two, 4) && !host::hud::lines_across(slanted, 2) && !host::hud::lines_across(two, 3) && !host::hud::lines_across(two, 0));
        float quads[32] = {}, colours[32] = {};
        host::hud::rows_of_lines(two, 4, 1, quads), host::hud::rows_of_lines(two, 4, 0, colours);
        const float first[16] = {48, 299, 0, 1, 592, 299, 0, 1, 592, 300, 0, 1, 48, 300, 0, 1};
        CHECK(std::equal(first, first + 16, quads) && quads[17] == 300 && quads[25] == 301);  // the next starts where the first ends
        CHECK(colours[9] == 299 && colours[13] == 299 && colours[8] == 592 && colours[12] == 48);
    }
    // A rounded panel's lines (0x61360) as slices whose ends follow its
    // corners' circle: no row's end is over a step from the next, the rows
    // keep their places, and lines that aren't such a panel's stay rows.
    {
        constexpr size_t kRows = 10, kLines = 2 * kRows, kSteps = host::hud::kRoundSteps;
        std::array<float, kLines * 8> lines{};
        for (size_t i = 0; i < kRows; ++i) {
            const float in = 10.0f - std::sqrt(100.0f - float(i * i));
            const float down[8] = {100 + in, 200 + float(i), 0, 1, 300 - in, 200 + float(i), 0, 1}, up[8] = {100 + in, 150 - float(i), 0, 1, 300 - in, 150 - float(i), 0, 1};
            std::copy_n(down, 8, &lines[i * 16]), std::copy_n(up, 8, &lines[i * 16 + 8]);
        }
        CHECK(host::hud::rounded_ends(lines.data(), kLines * 2));
        CHECK(!host::hud::rounded_ends(lines.data(), kLines * 2 - 4));
        std::array<float, kLines * 8 * 2 * kSteps> slices{};
        host::hud::round_rows(lines.data(), kLines * 2, true, slices.data());
        bool level = true, meets = true, circle = true;
        for (size_t line = 0; line < kLines; ++line)
            for (size_t k = 0; k < kSteps; ++k) {
                const float* slice = &slices[(line * kSteps + k) * 16];
                level = level && slice[1] == lines[line * 8 + 1] + float(k) / kSteps && std::fabs(slice[9] - slice[1] - 1.0f / kSteps) < 1e-4f && slice[1] == slice[5] && slice[9] == slice[13];
                if (k + 1 < kSteps) meets = meets && slice[12] == slice[16] && slice[8] == slice[20];  // a slice begins where the one above ends
                // On the circle round (110, 150.5) or (110, 200.5), or straight between the two.
                const float out = std::max({150.5f - slice[1], slice[1] - 200.5f, 0.0f});
                circle = circle && std::fabs(std::hypot(110 - slice[0], out) - 10) < 1e-2f && std::fabs(slice[0] - 100 - (300 - slice[4])) < 1e-3f;
            }
        CHECK(level && meets && circle);
        std::array<float, kLines * 8 * 2 * kSteps> colours{};
        host::hud::round_rows(lines.data(), kLines * 2, false, colours.data());
        CHECK(colours[0] == lines[0] && colours[12] == lines[0] && colours[8] == lines[4]);  // other attributes as they are
        lines[16 * 5] += 0.5f;
        CHECK(!host::hud::rounded_ends(lines.data(), kLines * 2));
    }
    // Where the HUD is in the frame's corners: what is in the middle is in none.
    {
        std::array<host::hud::Rect, 4> corners{};
        for (const host::hud::Rect& r : {host::hud::Rect{0.80f, 0.86f, 0.1f, 0.2f}, {0.9f, 0.95f, 0.05f, 0.15f}, {0.4f, 0.6f, 0.1f, 0.2f}, {0.02f, 0.1f, 0.45f, 0.55f}, {0.03f, 0.1f, 0.8f, 0.9f}})
            host::hud::add_to_corner(r, &corners);
        CHECK((corners[1] == host::hud::Rect{0.80f, 0.95f, 0.05f, 0.2f}) && corners[0][1] == 0 && corners[3][1] == 0 && corners[2][3] == 0.9f);
    }
    // The pause menu's page is 4:3: a room's camera has the page's shape on
    // it, a cut scene's its own share of it.
    CHECK(std::fabs(host::pause_page_aspect(43.0f / 18, 43.0f / 18) - 4.0f / 3) < 1e-5f && std::fabs(host::pause_page_aspect(2.35f, 16.0f / 9) - 1.7625f) < 1e-4f);
    CHECK(host::pause_page_aspect(4.0f / 3, 4.0f / 3) == 4.0f / 3);
    // A screen a little wider than the cut scenes takes them whole; the
    // others keep the game's 2.35. The comic pages' widening is the image's
    // own at 16:9, and the picture's shape over 4:3 at any other.
    {
        for (const float a : {4.0f / 3, 16.0f / 9, 2.35f, 32.0f / 9}) CHECK(host::cinema_aspect(a, 2.35f) == 2.35f);
        for (const float a : {2560.0f / 1080, 3440.0f / 1440, 3840.0f / 1600}) CHECK(host::cinema_aspect(a, 2.35f) == a);
        CHECK(host::page_widening(1.7778f, 1.7778f, 1.3333f) == 1.3333f);
        CHECK(std::fabs(host::page_widening(1.6f, 1.7778f, 1.3333f) - 1.2f) < 1e-5f);
        CHECK(std::fabs(host::page_widening(32.0f / 9, 1.7778f, 1.3333f) - 8.0f / 3) < 1e-5f);
    }
    // A wider screen changes the film formats' shapes alone: film width over
    // focal length is how much a camera sees from top to bottom.
    {
        constexpr uint32_t formats = 0x42A460;
        auto table = std::make_unique<uint8_t[]>(0x560000);
        const rt::Mem m{table.get(), 0x560000};
        const std::array<float, 9> image{4.0f / 3, 15.5448f, 14.9306f, 16.0f / 9, 24.003f, 23.0547f, 2.35f, 24.003f, 23.0547f};
        for (uint32_t i = 0; i < image.size(); ++i) rt::st32(m, formats + 4 * i, std::bit_cast<uint32_t>(image[i]), 0);
        const auto at = [&](uint32_t i) { return std::bit_cast<float>(rt::ld32(m, formats + 4 * i, 0)); };
        for (const float a : {32.0f / 9, 64.0f / 27, 1.6f, 4.0f / 3, 16.0f / 9}) {
            host::set_game_aspect(m, a, false);
            CHECK(at(3) == (a == 4.0f / 3 ? 16.0f / 9 : a) && at(6) == host::cinema_aspect(a, 2.35f));
            for (const uint32_t i : {0u, 1u, 2u, 4u, 5u, 7u, 8u}) CHECK(at(i) == image[i]);
            // A wider view (view_width) while it runs, and back: the wide format's film alone, not at 4:3.
            host::set_game_aspect(m, a, true, 1.25f);
            for (const uint32_t i : {0u, 1u, 2u, 5u, 7u, 8u}) CHECK(at(i) == image[i]);
            CHECK(at(4) == (a == 4.0f / 3 ? image[4] : image[4] * 1.25f));
            host::set_game_aspect(m, a, true);
            CHECK(at(4) == image[4]);
        }
    }

    // The HUD's custom placement (hud_placement.hpp): a corner group squeezed
    // about its own side, all its pieces moved alike to the insets; nothing
    // outside the corners moves.
    {
        using host::hud::Rect;
        host::hud::Placement placed, twin;
        const std::array<Rect, 2> timer = {{{40, 80, 30, 50}, {82, 120, 30, 50}}};
        for (const float k : {1.0f, 0.75f, 0.5f}) {
            CHECK(host::hud::corner_placement(timer[0], timer, 640, 480, k, 5, 10, &placed));
            CHECK(host::hud::corner_placement(timer[1], timer, 640, 480, k, 5, 10, &twin));
            CHECK(placed.about == 0 && std::fabs(40 * k + placed.offset.x - 32) < 1e-4f && std::fabs(30 + placed.offset.y - 48) < 1e-4f);
            CHECK(twin.about == placed.about && twin.offset.x == placed.offset.x && twin.offset.y == placed.offset.y);
        }
        CHECK(host::hud::corner_placement({560, 620, 420, 450}, {}, 640, 480, 0.75f, 0, 0, &placed));
        CHECK(placed.about == 640 && std::fabs(640 + (620 - 640) * 0.75f + placed.offset.x - 638) < 1e-4f && 450 + placed.offset.y == 478);
        CHECK(!host::hud::corner_placement({280, 360, 200, 240}, {}, 640, 480, 0.75f, 5, 5, &placed));  // a message in the middle
        CHECK(!host::hud::corner_placement({20, 60, 220, 260}, {}, 640, 480, 0.75f, 5, 5, &placed));    // the left side's middle
        CHECK(!host::hud::corner_placement({0, 640, 0, 480}, {}, 640, 480, 0.75f, 5, 5, &placed));      // a fill
        // A timer and the score well under it: one corner, moved together.
        const std::array<Rect, 2> rows = {{{30, 100, 50, 80}, {30, 80, 100, 125}}};
        CHECK(host::hud::corner_placement(rows[0], rows, 640, 480, 1, 10, 10, &placed));
        CHECK(host::hud::corner_placement(rows[1], rows, 640, 480, 1, 10, 10, &twin));
        CHECK(placed.offset.x == twin.offset.x && placed.offset.y == twin.offset.y && 50 + placed.offset.y == 48);
        // Button prompts down the right side, a bar in the middle beside them:
        // the prompts move together, the bar isn't part of their corner.
        const std::array<Rect, 3> prompts = {{{420, 625, 72, 123}, {420, 625, 148, 199}, {224, 416, 42, 90}}};
        CHECK(host::hud::corner_placement(prompts[0], prompts, 640, 480, 1, 10, 10, &placed));
        CHECK(host::hud::corner_placement(prompts[1], prompts, 640, 480, 1, 10, 10, &twin));
        CHECK(placed.about == 640 && 625 + placed.offset.x == 576 && 72 + placed.offset.y == 48);
        CHECK(twin.offset.x == placed.offset.x && twin.offset.y == placed.offset.y);
        CHECK(!host::hud::corner_placement(prompts[2], prompts, 640, 480, 1, 10, 10, &placed));
        // Twice the game's size: its corner still sits at the insets.
        CHECK(host::hud::corner_placement(timer[0], timer, 640, 480, 0.75f * 2, 5, 10, &placed, 2));
        CHECK(std::fabs(40 * 1.5f + placed.offset.x - 32) < 1e-4f && std::fabs(30 * 2 + placed.offset.y - 48) < 1e-4f);
        CHECK(host::hud::corner_placement({560, 620, 420, 450}, {}, 640, 480, 0.5f, 0, 0, &placed, 0.5f));
        CHECK(std::fabs(640 + (620 - 640) * 0.5f + placed.offset.x - 638) < 1e-4f && std::fabs(450 * 0.5f + placed.offset.y - 478) < 1e-4f);
        // A head coming in over the top, beside a heart that is there: only what
        // is in the frame counts, so the heart isn't pushed down by the rest.
        const std::array<Rect, 2> slide = {{{470, 520, -70, 30}, {530, 610, 48, 100}}};
        CHECK(host::hud::corner_placement(slide[1], slide, 640, 480, 1, 5, 5, &placed));
        CHECK(placed.offset.y == 24 && 610 + placed.offset.x == 608);
        CHECK(host::hud::corner_placement({600, 700, 20, 60}, {}, 640, 480, 1, 5, 5, &placed));  // over the side
        CHECK(placed.offset.x == -32 && 20 + placed.offset.y == 24);
        const auto edge = host::hud::corner_inset({486, 586, 320, 440}, {}, 720, 480, 1, 0, 0);
        CHECK(586 + edge.x == 718 && 440 + edge.y == 478);
    }

    // The side a line belongs to: its middle's third, or the one it begins at if
    // it is long. The two lines at a challenge's end, in English and in Spanish
    // (the second reaches past the middle), stay together, custom placement too.
    {
        using host::hud::Rect, host::hud::side_of;
        CHECK(side_of(40, 80, 640) == -1 && side_of(560, 620, 640) == 1 && side_of(280, 360, 640) == 0);
        CHECK(side_of(45, 290, 640) == -1 && side_of(45, 433, 640) == -1 && side_of(207, 595, 640) == 1);
        CHECK(side_of(45, 595, 640) == 0 && side_of(135.5f, 503.5f, 640) == 0 && side_of(0, 640, 640) == 0);
        const std::array<Rect, 2> lines = {{{45, 268, 366, 396}, {45, 433, 398, 428}}};
        host::hud::Placement one, two;
        CHECK(host::hud::corner_placement(lines[0], lines, 640, 480, 0.75f, 5, 5, &one) && host::hud::corner_placement(lines[1], lines, 640, 480, 0.75f, 5, 5, &two));
        CHECK(one.about == 0 && two.about == 0 && one.offset.x == two.offset.x && one.offset.y == two.offset.y);
    }

    // The clock beside the pause menu's title (a challenge's, as the game places
    // them): in play its line is its own, with the title's letters it reaches the
    // middle, and as one of the pieces that were there before it stays on the left.
    {
        using host::hud::Rect;
        const std::array<Rect, 3> play = {{{40.5f, 104.5f, 112, 176}, {125.3f, 150.9f, 131.2f, 156.8f}, {142.1f, 167.7f, 131.2f, 156.8f}}};
        const std::array<Rect, 3> title = {{{135.5f, 503.5f, 109.5f, 146.5f}, {159.4f, 183.4f, 116.5f, 140.5f}, {382.9f, 406.9f, 116.6f, 140.6f}}};  // its panel, two letters
        const Rect alone = host::hud::line_of(play[2], {play}, 640), joined = host::hud::line_of(play[2], {play, title}, 640);
        CHECK(alone[0] == 125.3f && alone[1] == 167.7f && alone[2] == play[2][2] && alone[3] == play[2][3]);
        CHECK(joined[0] == 125.3f && joined[1] == 503.5f);
        CHECK(host::hud::one_of({140, 170, 129, 159}, play, 640));  // its digit, larger as it changes
        for (const Rect& r : title) CHECK(!host::hud::one_of(r, play, 640));
        CHECK(!host::hud::one_of(play[0], {}, 640));
    }

    // The frame-time counter's summary, which puts only the slowest 1% in
    // order, against every frame time sorted, at each fill of its window.
    {
        ui::FrameTimes ft;
        std::mt19937 rng(7);
        std::vector<float> all;
        for (size_t i = 0; i < ui::FrameTimes::kWindow + 300; ++i) {
            const float ms = rng() % 50 == 0 ? float(20 + rng() % 200) : 16.0f + float(rng() % 1000) / 1000.0f;
            ft.add(ms), all.push_back(ms);
            if (i % 97 != 0 && i != ui::FrameTimes::kWindow - 1) continue;
            std::vector<float> w(all.end() - std::ptrdiff_t(std::min(all.size(), ui::FrameTimes::kWindow)), all.end());
            std::sort(w.begin(), w.end(), std::greater<float>());
            const auto low = [&](size_t per_thousand) {
                const size_t n = std::max<size_t>(1, w.size() * per_thousand / 1000);
                double sum = 0;
                for (size_t k = 0; k < n; ++k) sum += w[k];
                return 1000.0 / (sum / double(n));
            };
            const ui::FrameTimes::Summary s = ft.summary();
            CHECK(s.frames == w.size() && s.worst_ms == w[0]);
            CHECK(std::fabs(s.low1_fps - low(10)) < 1e-9 && std::fabs(s.low01_fps - low(1)) < 1e-9);
        }
        // At 15 a second the window is 80 s: 26 s after a setting made it 20, it says 20.
        ui::FrameTimes slow;
        for (int k = 0; k < 1200; ++k) slow.add(66.7);
        for (int k = 0; k < 520; ++k) slow.add(50);
        CHECK(std::fabs(slow.summary().fps - 20) < 1e-6);
    }

    // The save signatures' hashes (XcSHAInit/Update/Final, XcHMAC), read in
    // place from guest memory: FIPS 180's "abc" and a two-block message fed
    // in uneven pieces, RFC 2202's HMAC-SHA1 case 2 with its data split in
    // XcHMAC's two parts. And RtlCompareMemoryUlong's whole-ULONG count.
    {
        host::register_kernel();
        Guest g;
        auto hex = [&](uint32_t at, uint32_t n) {
            std::string out;
            for (uint32_t k = 0; k < n; ++k) out += strf("%02x", unsigned(g.ram[at + k]));
            return out;
        };
        const uint32_t ctx = g.alloc(116), digest = g.alloc(20);
        const std::string abc = "abc";
        const uint32_t abc_at = g.bytes(abc.data(), uint32_t(abc.size()));
        g.call("XcSHAInit", {ctx});
        g.call("XcSHAUpdate", {ctx, abc_at, 3});
        g.call("XcSHAUpdate", {ctx, 0, 0});  // nothing, at no address: no change
        g.call("XcSHAFinal", {ctx, digest});
        CHECK(hex(digest, 20) == "a9993e364706816aba3e25717850c26c9cd0d89d");
        const std::string two = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
        const uint32_t two_at = g.bytes(two.data(), uint32_t(two.size()));
        g.call("XcSHAInit", {ctx});
        g.call("XcSHAUpdate", {ctx, two_at, 5});
        g.call("XcSHAUpdate", {ctx, two_at + 5, 50});
        g.call("XcSHAUpdate", {ctx, two_at + 55, uint32_t(two.size()) - 55});
        g.call("XcSHAFinal", {ctx, digest});
        CHECK(hex(digest, 20) == "84983e441c3bd26ebaae4aa1f95129e5e54670f1");
        const std::string key = "Jefe", data = "what do ya want for nothing?";
        const uint32_t key_at = g.bytes(key.data(), 4), data_at = g.bytes(data.data(), uint32_t(data.size()));
        g.call("XcHMAC", {key_at, 4, data_at, 10, data_at + 10, uint32_t(data.size()) - 10, digest});
        CHECK(hex(digest, 20) == "effcdf6ae5eb2fa2d27416d5f184df9c259a7c79");
        const uint32_t words = g.alloc(16);
        for (uint32_t k = 0; k < 3; ++k) g.put32(words + 4 * k, 0xA5A5A5A5u);
        g.put32(words + 12, 0);
        CHECK(g.call("RtlCompareMemoryUlong", {words, 16, 0xA5A5A5A5u}) == 12);
        CHECK(g.call("RtlCompareMemoryUlong", {words, 11, 0xA5A5A5A5u}) == 8);  // whole ULONGs only
        CHECK(g.call("RtlCompareMemoryUlong", {words, 16, 0}) == 0);
    }

    // Times and their fields (RtlTimeToTimeFields, RtlTimeFieldsToTime).
    {
        host::register_kernel();
        Guest g;
        // DbgPrint: the message put together, the arguments left for the caller to take off (cdecl), and success; a
        // string that isn't there is no fault.
        {
            const auto print = [&](std::initializer_list<uint32_t> args) {
                const uint32_t at = 0xF0000 - 4 * uint32_t(args.size() + 1);
                g.c.esp = at;
                g.put32(at, 0x5555);
                uint32_t k = 4;
                for (const uint32_t a : args) g.put32(at + (k += 4) - 4, a);
                const std::string text = host::debug_print_text(g.c);
                g.c.eax = 0x1234;
                rt::call_unlifted(g.c, host::kernel_addr(8));
                CHECK(g.c.eax == 0 && g.c.ret_to == 0x5555 && g.c.esp == at + 4);
                return text;
            };
            const auto text = [&](const std::string& s) { return g.bytes(s.c_str(), uint32_t(s.size() + 1)); };
            CHECK(print({text("hello\n")}) == "hello\n");
            CHECK(print({text("%s: %d of %u, %04x %c 100%%\n"), text("pool"), uint32_t(-3), 7, 0xAB, 'z'}) == "pool: -3 of 7, ab z 100%\n");
            CHECK(print({text("a %f b %d"), 1, 2, 3}) == "a %f b %d");
            CHECK(print({0}).empty() && print({0x7FFE1230}).empty() && print({0xFFFFFFFC}).empty());
            CHECK(print({text("[%s] [%s]"), 0x7FFE1230, 0}) == "[] [(null)]");
            CHECK(print({text("%")}) == "%");
            print({text("a check failed\n")});
            CHECK(host::failed_check_text(0x14FF9F).ends_with("; its last message: a check failed"));
            for (int k = 0; k < 40; ++k) print({text("again")});
        }
        const uint32_t time = g.alloc(8), fields = g.alloc(16), back = g.alloc(8);
        auto put64 = [&](uint32_t a, uint64_t value) { std::memcpy(g.ram.get() + a, &value, 8); };
        auto get64 = [&](uint32_t a) { uint64_t value; std::memcpy(&value, g.ram.get() + a, 8); return value; };
        auto field = [&](uint32_t k) { uint16_t value; std::memcpy(&value, g.ram.get() + fields + 2 * k, 2); return unsigned(value); };
        auto is = [&](unsigned y, unsigned mo, unsigned d, unsigned h, unsigned mi, unsigned s, unsigned ms, unsigned wd) {
            return field(0) == y && field(1) == mo && field(2) == d && field(3) == h && field(4) == mi && field(5) == s && field(6) == ms && field(7) == wd;
        };
        put64(time, 0);
        g.call("RtlTimeToTimeFields", {time, fields});
        CHECK(is(1601, 1, 1, 0, 0, 0, 0, 1));  // a Monday
        put64(time, ~uint64_t(0));  // before 1601 (an unset FILETIME): the earliest, not a stop
        g.call("RtlTimeToTimeFields", {time, fields});
        CHECK(is(1601, 1, 1, 0, 0, 0, 0, 1));
        put64(time, 116444736000000000ull);    // the Unix epoch
        g.call("RtlTimeToTimeFields", {time, fields});
        CHECK(is(1970, 1, 1, 0, 0, 0, 0, 4));  // a Thursday
        put64(time, 116444736000000000ull + 951782399ull * 10000000ull + 9990000ull);  // 2000-02-28 23:59:59.999
        g.call("RtlTimeToTimeFields", {time, fields});
        CHECK(is(2000, 2, 28, 23, 59, 59, 999, 1));
        CHECK((g.call("RtlTimeFieldsToTime", {fields, back}) & 0xFF) == 1 && get64(back) == get64(time));
        put64(time, get64(time) + 10000);  // a millisecond later: the leap day of a year divisible by 400
        g.call("RtlTimeToTimeFields", {time, fields});
        CHECK(is(2000, 2, 29, 0, 0, 0, 0, 2));
        CHECK((g.call("RtlTimeFieldsToTime", {fields, back}) & 0xFF) == 1 && get64(back) == get64(time));
        put64(time, 116444736000000000ull + 1064594583ull * 10000000ull);  // 2003-09-26 16:43:03, a Friday
        g.call("RtlTimeToTimeFields", {time, fields});
        CHECK(is(2003, 9, 26, 16, 43, 3, 0, 5));
        // Not a date: 1900 had no 29 February; month 13.
        const uint16_t bad1[8] = {1900, 2, 29, 0, 0, 0, 0, 0}, bad2[8] = {2003, 13, 1, 0, 0, 0, 0, 0};
        put64(back, 0x1234);
        std::memcpy(g.ram.get() + fields, bad1, 16);
        CHECK((g.call("RtlTimeFieldsToTime", {fields, back}) & 0xFF) == 0 && get64(back) == 0x1234);
        std::memcpy(g.ram.get() + fields, bad2, 16);
        CHECK((g.call("RtlTimeFieldsToTime", {fields, back}) & 0xFF) == 0);
    }

    // Sections loaded on demand (XeLoadSection, XeUnloadSection): the first
    // load copies the section's file data in and zeroes the rest, the last
    // unload zeroes it again, each counting the section and its shared pages.
    {
        Guest g;
        constexpr uint32_t va = 0x20000;
        const uint32_t header = g.alloc(0x24), head = g.alloc(2), tail = g.alloc(2);
        g.put32(header + 0x18, 0);
        g.put32(header + 0x1C, head);
        g.put32(header + 0x20, tail);
        std::memset(g.ram.get() + va, 0xCC, 0x100);
        host::set_demand_sections({{header, va, 0x100, {'d', 'a', 't', 'a'}}});
        CHECK(g.call("XeLoadSection", {header}) == 0 && g.u32(header + 0x18) == 1);
        CHECK(std::memcmp(g.ram.get() + va, "data", 4) == 0 && g.ram[va + 4] == 0 && g.ram[va + 0xFF] == 0);
        CHECK(g.ram[head] == 1 && g.ram[tail] == 1);
        g.ram[va + 4] = 0x77;  // the game's own change, kept while the section stays loaded
        CHECK(g.call("XeLoadSection", {header}) == 0 && g.u32(header + 0x18) == 2 && g.ram[va + 4] == 0x77 && g.ram[head] == 1);
        CHECK(g.call("XeUnloadSection", {header}) == 0 && g.u32(header + 0x18) == 1 && g.ram[va] == 'd');
        CHECK(g.call("XeUnloadSection", {header}) == 0 && g.u32(header + 0x18) == 0);
        CHECK(g.ram[va] == 0 && g.ram[va + 4] == 0 && g.ram[head] == 0 && g.ram[tail] == 0);
        CHECK(g.call("XeUnloadSection", {header}) == 0xC000000D);  // STATUS_INVALID_PARAMETER: not loaded
        host::set_demand_sections({});
    }

    // Virtual time (last: it can't be switched off): still until the guest
    // moves it, by work and by jumps, never back; the system time from
    // 2001-11-15 (100 ns since 1601); rdtsc's reads cost a little each.
    {
        host::clock::use_virtual();
        const auto t0 = host::clock::now();
        CHECK(host::clock::is_virtual() && host::clock::now() == t0);
        host::clock::spend(std::chrono::microseconds(3));
        CHECK(host::clock::now() - t0 == std::chrono::microseconds(3));
        host::clock::advance_to(t0 + std::chrono::milliseconds(10));
        host::clock::advance_to(t0 + std::chrono::milliseconds(5));  // no going back
        CHECK(host::clock::now() - t0 == std::chrono::milliseconds(10));
        CHECK(host::clock::system_time() == 126502560000000000LL + 10 * 10000);
        const uint64_t a = rt::rdtsc(0), b = rt::rdtsc(0);
        CHECK(a > 0 && b > a && b - a < 1000);  // 20 ns of work at 733 MHz: about 15 ticks

        Guest g;
        const auto performance_count = [&g] {
            const uint32_t low = g.call("KeQueryPerformanceCounter", {});
            return (uint64_t(g.c.edx) << 32) | low;
        };
        const uint64_t first = performance_count();
        CHECK(performance_count() > first);
        const uint32_t interrupt_low = g.call("KeQueryInterruptTime", {});
        CHECK(((uint64_t(g.c.edx) << 32) | interrupt_low) == host::sched::interrupt_time());
        // The drive's queue of requests, as CancelIo walks it: empty, so its head points at itself.
        const uint32_t channel = g.alloc(256), queue = channel + 0x28;
        host::init_kernel_data(g.c, 357, channel);
        uint32_t next = 0, last = 0;
        std::memcpy(&next, g.c.mem + queue, 4), std::memcpy(&last, g.c.mem + queue + 4, 4);
        CHECK(next == queue && last == queue);
    }

    // A virtual-time scheduler lets immediate waits exercise dispatcher state without a clock thread.
    {
        Guest g;
        const host::MemoryMap map{uint32_t(g.c.mem_size)};
        host::set_memory_map(map);
        host::vm().init(g.ram.get(), 0x10000, 0x80000);
        host::init_main_thread(g.c, map.kpcr(), map.kthread(), map.stack_top(), 0x10000, 0);
        constexpr uint32_t return_thread = 0x12340000, exit_thread = 0x12340004, abandon_mutants = 0x12340008, wait_event = 0x12340010;
        host::sched::init_main(g.c, map.kthread(),
            [](rt::Context& thread_context, uint32_t fn, std::initializer_list<uint32_t> args) {
                if (fn == return_thread) return;
                const rt::Mem mem{thread_context.mem, thread_context.mem_size};
                auto call_kernel = [&](const char* name, std::initializer_list<uint32_t> call_args) {
                    thread_context.esp -= 4 * uint32_t(call_args.size() + 1);
                    rt::st32(mem, thread_context.esp, 0x5555, 0);
                    uint32_t p = thread_context.esp + 4;
                    for (uint32_t arg : call_args) {
                        rt::st32(mem, p, arg, 0);
                        p += 4;
                    }
                    const auto* api = host::kernel_export(name);
                    rt::call_unlifted(thread_context, host::kernel_addr(api->ordinal));
                    return thread_context.eax;
                };
                if (fn == wait_event) {
                    CHECK(call_kernel("NtWaitForSingleObject", {*args.begin(), 0, 0}) == 0);
                    g_io_completion = {fn};
                    return;
                }
                if (fn == abandon_mutants) {
                    const uint32_t handles = *args.begin();
                    const uint32_t existing = rt::ld32(mem, handles + 4, 0);
                    CHECK(call_kernel("NtCreateMutant", {handles, 0, 1}) == 0);
                    CHECK(call_kernel("NtWaitForSingleObject", {existing, 0, 0}) == 0);
                    CHECK(call_kernel("NtWaitForSingleObject", {existing, 0, 0}) == 0);
                }
                if (fn == exit_thread || fn == abandon_mutants) {
                    call_kernel("PsTerminateSystemThread", {0});
                    CHECK(false);  // the thread exits without returning
                    return;
                }
                g_io_completion = {fn};
                g_io_completion.insert(g_io_completion.end(), args);
            });

        const uint32_t out = g.alloc(4), previous = g.alloc(4), immediate = g.alloc(8);
        // The scheduler has reserved its DPC stack, but has not allocated a pool chunk yet.
        const uint32_t occupied = host::vm().reserve(0, 0x60000, 4, false, 0x1000);
        CHECK(occupied != 0);
        const uint32_t event_name = g.attributes("RetriedEvent"), mutant_name = g.attributes("RetriedMutant");
        g.put32(0, 0xA5A5A5A5);
        g.put32(out, 0x1234);
        CHECK(g.call("NtCreateEvent", {out, event_name, 0, 0}) == 0xC0000017);
        CHECK(g.u32(out) == 0x1234 && g.u32(0) == 0xA5A5A5A5);
        CHECK(g.call("NtCreateMutant", {out, mutant_name, 1}) == 0xC0000017);
        CHECK(g.u32(out) == 0x1234 && g.u32(0) == 0xA5A5A5A5);
        CHECK(host::vm().release(occupied));
        CHECK(g.call("NtCreateEvent", {out, event_name, 0, 0}) == 0);
        const uint32_t retried_event = g.u32(out);
        CHECK(g.call("NtCreateMutant", {out, mutant_name, 1}) == 0);
        const uint32_t retried_mutant = g.u32(out);
        g.put32(previous, 0x5678);
        CHECK(g.call("NtReleaseMutant", {retried_event, previous}) == 0xC0000024);
        CHECK(g.call("NtSetEvent", {retried_mutant, previous}) == 0xC0000024);
        CHECK(g.u32(previous) == 0x5678);
        CHECK(g.call("NtReleaseMutant", {retried_mutant, previous}) == 0 && g.u32(previous) == 0);
        CHECK(g.call("NtSetEvent", {retried_event, previous}) == 0 && g.u32(previous) == 0);
        CHECK(g.call("NtWaitForSingleObject", {retried_event, 0, immediate}) == 0);

        CHECK(g.call("NtCreateSemaphore", {out, 0, 2, 1}) == 0xC000000D);
        CHECK(g.call("NtCreateSemaphore", {out, 0, 0, 1}) == 0);
        const uint32_t empty = g.u32(out);
        g.put32(previous, 0x5678);
        CHECK(g.call("NtSetEvent", {empty, previous}) == 0xC0000024);
        CHECK(g.u32(previous) == 0x5678);
        CHECK(g.call("NtWaitForSingleObject", {empty, 0, immediate}) == 0x102);
        {
            constexpr uint32_t invalid = 0xC000000D, mismatch = 0xC0000024;
            const uint32_t snapshot = g.alloc(8), aliases = g.alloc(8), semaphore = g.alloc(20);
            CHECK(g.call("NtCreateEvent", {out, 0, 2, 0}) == invalid);
            CHECK(g.call("NtCreateEvent", {out, event_name, 1, 0}) == 0x40000000);
            const uint32_t re_event = g.u32(out);
            CHECK(host::sched::handle_object(re_event) == host::sched::handle_object(retried_event));
            CHECK(g.call("NtCreateEvent", {out, mutant_name, 0, 0}) == mismatch && g.u32(out) == re_event);
            CHECK(g.call("NtCreateMutant", {out, event_name, 0}) == mismatch && g.u32(out) == re_event);
            const uint32_t event_object = host::sched::handle_object(re_event);
            CHECK(g.call("KeResetEvent", {event_object}) == 1);
            CHECK(g.call("KeResetEvent", {event_object}) == 0);
            CHECK(g.call("NtSetEvent", {re_event, 0}) == 0);
            CHECK(g.call("NtQueryEvent", {re_event, snapshot}) == 0 && g.u32(snapshot) == 0 && g.u32(snapshot + 4) == 1);
            CHECK(g.call("NtPulseEvent", {re_event, previous}) == 0 && g.u32(previous) == 1);
            CHECK(g.call("NtWaitForSingleObject", {re_event, 0, immediate}) == 0x102);
            CHECK(g.call("NtQueryEvent", {empty, snapshot}) == mismatch && g.u32(snapshot + 4) == 1);
            CHECK(g.call("NtClose", {retried_event}) == 0);
            CHECK(g.call("NtCreateEvent", {out, event_name, 0, 1}) == 0x40000000);
            const uint32_t last_event = g.u32(out);
            CHECK(host::sched::handle_object(last_event) == event_object);
            CHECK(g.call("NtClose", {re_event}) == 0);
            CHECK(g.call("NtClose", {last_event}) == 0);
            CHECK(g.call("NtCreateEvent", {out, event_name, 1, 1}) == 0);
            const uint32_t new_event = g.u32(out);
            CHECK(host::sched::handle_object(new_event) != event_object);
            CHECK(g.call("NtQueryEvent", {new_event, snapshot}) == 0 && g.u32(snapshot) == 1 && g.u32(snapshot + 4) == 1);
            CHECK(g.call("NtClose", {new_event}) == 0);

            CHECK(g.call("NtCreateMutant", {out, mutant_name, 1}) == 0x40000000);
            const uint32_t re_mutant = g.u32(out);
            CHECK(g.call("NtQueryMutant", {re_mutant, snapshot}) == 0 && g.u32(snapshot) == 1);
            CHECK(g.call("NtWaitForSingleObject", {re_mutant, 0, immediate}) == 0);
            CHECK(g.call("NtQueryMutant", {re_mutant, snapshot}) == 0 && g.u32(snapshot) == 0);
            CHECK(g.ram[snapshot + 4] == 1 && g.ram[snapshot + 5] == 0);
            CHECK(g.call("NtReleaseMutant", {re_mutant, 0}) == 0);
            CHECK(g.call("NtClose", {re_mutant}) == 0);
            CHECK(g.call("NtClose", {retried_mutant}) == 0);
            CHECK(g.call("NtCreateMutant", {out, mutant_name, 1}) == 0);
            const uint32_t new_mutant = g.u32(out);
            CHECK(g.call("NtQueryMutant", {new_mutant, snapshot}) == 0 && g.u32(snapshot) == 0 && g.ram[snapshot + 4] == 1);
            CHECK(g.call("NtReleaseMutant", {new_mutant, 0}) == 0);
            CHECK(g.call("NtClose", {new_mutant}) == 0);

            g.call("KeInitializeSemaphore", {semaphore, 1, 3});
            CHECK(g.u32(semaphore + 4) == 1 && g.u32(semaphore + 0x10) == 3);
            CHECK(g.call("KeWaitForSingleObject", {semaphore, 0, 0, 0, immediate}) == 0);
            CHECK(g.call("KeWaitForSingleObject", {semaphore, 0, 0, 0, immediate}) == 0x102);
            g.put32(aliases, empty);
            g.put32(aliases + 4, empty);
            CHECK(g.call("NtReleaseSemaphore", {empty, 1, 0}) == 0);
            CHECK(g.call("NtWaitForMultipleObjectsEx", {2, aliases, 2, 0, 0, immediate}) == invalid);
            CHECK(g.call("NtWaitForMultipleObjectsEx", {2, aliases, 0, 2, 0, immediate}) == invalid);
            CHECK(g.call("NtWaitForMultipleObjectsEx", {2, aliases, 0, 0, 0, immediate}) == invalid);
            CHECK(g.call("NtQuerySemaphore", {empty, snapshot}) == 0 && g.u32(snapshot) == 1 && g.u32(snapshot + 4) == 1);
            CHECK(g.call("NtWaitForMultipleObjectsEx", {2, aliases, 1, 0, 0, immediate}) == 0);
            CHECK(g.call("NtQuerySemaphore", {empty, snapshot}) == 0 && g.u32(snapshot) == 0);

            const uint64_t reserved = host::vm().reserved_bytes();
            CHECK(g.call("ExAllocatePoolWithTag", {UINT32_MAX, 0}) == 0);
            CHECK(g.call("PsCreateSystemThreadEx", {out, UINT32_MAX, 0, 0, 0, 0, 0, 0, 0, 0}) == 0xC0000017);
            CHECK(g.call("PsCreateSystemThreadEx", {out, 0, 0xFFFFF000, 0x1000, 0, 0, 0, 0, 0, 0}) == 0xC0000017);
            CHECK(host::vm().reserved_bytes() == reserved);
            const uint32_t large = g.call("ExAllocatePoolWithTag", {0x12300, 0});
            CHECK(large != 0 && host::vm().reserved_bytes() == reserved + 0x13000);
            g.call("ExFreePool", {large});
            CHECK(host::vm().reserved_bytes() == reserved);

            const uint16_t wide_text[] = {0x00E9, 0x010F, 0};
            const uint32_t wide = g.bytes(wide_text, sizeof(wide_text));
            const uint32_t source = g.alloc(8), destination = g.alloc(8);
            g.call("RtlInitUnicodeString", {source, wide});
            CHECK(g.u32(source) == 0x00060004 && g.u32(source + 4) == wide);
            CHECK(g.call("RtlUnicodeStringToAnsiString", {destination, source, 1}) == 0);
            const uint32_t ansi = g.u32(destination + 4);
            CHECK(ansi && g.u32(destination) == 0x00030002 && g.ram[ansi] == 0xE9 && g.ram[ansi + 1] == '?');
            CHECK(g.call("RtlAnsiStringToUnicodeString", {source, destination, 1}) == 0);
            const uint32_t allocated_wide = g.u32(source + 4);
            CHECK(allocated_wide && g.u32(source) == 0x00060004 && g.u32(allocated_wide) == 0x003F00E9);
            g.call("RtlFreeAnsiString", {destination});
            g.call("RtlFreeUnicodeString", {source});
            CHECK(g.u32(source) == 0 && g.u32(source + 4) == 0 && g.call("ExQueryPoolBlockSize", {allocated_wide}) == 0);
            CHECK(g.u32(destination) == 0 && g.u32(destination + 4) == 0 && g.call("ExQueryPoolBlockSize", {ansi}) == 0);

            {
                const uint32_t lhs = g.object_string("ab"), rhs = g.object_string("aB");
                CHECK(g.call("RtlCompareString", {lhs, rhs, 0}) > 0);
                CHECK(g.call("RtlCompareString", {lhs, rhs, 1}) == 0);
                CHECK((g.call("RtlEqualString", {lhs, rhs, 1}) & 0xFF) == 1);
                // Case-insensitive order folds to upper case: '_' (0x5F) sorts after 'A' (0x41).
                const uint32_t underscore = g.object_string("_"), letter = g.object_string("a");
                CHECK(int32_t(g.call("RtlCompareString", {underscore, letter, 1})) > 0);
                CHECK(int32_t(g.call("RtlCompareString", {underscore, letter, 0})) < 0);

                const uint32_t work = g.alloc(16);
                g.put32(destination, 0x00020000);
                g.put32(destination + 4, work);
                g.put32(work, 0xCCCCCCCC);
                g.call("RtlCopyString", {destination, lhs});
                CHECK(g.u32(destination) == 0x00020002 && g.u32(work) == 0xCCCC6261);
                CHECK(g.call("RtlAppendStringToString", {destination, rhs}) == 0xC0000023);
                CHECK(g.u32(destination) == 0x00020002 && g.u32(work) == 0xCCCC6261);
                g.put32(destination, 0x00040002);
                CHECK(g.call("RtlAppendStringToString", {destination, destination}) == 0);
                CHECK(g.u32(destination) == 0x00040004 && g.u32(work) == 0x62616261);
                // With room past the copy, NT's RtlCopyString ends it with a NUL.
                g.put32(destination, 0x00040000);
                g.put32(work, 0xCCCCCCCC);
                g.call("RtlCopyString", {destination, lhs});
                CHECK(g.u32(destination) == 0x00040002 && g.u32(work) == 0xCC006261);
                g.call("RtlCopyString", {destination, 0});
                CHECK(g.u32(destination) == 0x00040000);

                const uint16_t glyphs[] = {'a', 'B', 0};
                const uint32_t letters = g.bytes(glyphs, sizeof(glyphs));
                g.call("RtlInitUnicodeString", {source, letters});
                g.put32(destination, 0x00100000);
                g.put32(work, 0xFFFFFFFF);
                g.put32(work + 4, 0xFFFFFFFF);
                g.call("RtlCopyUnicodeString", {destination, source});
                CHECK(g.u32(destination) == 0x00100004 && g.u32(work) == 0x00420061);
                CHECK((g.u32(work + 4) & 0xFFFF) == 0);
                CHECK(g.call("RtlAppendUnicodeStringToString", {destination, source}) == 0);
                CHECK(g.call("RtlAppendUnicodeToString", {destination, letters}) == 0);
                CHECK(g.u32(destination) == 0x0010000C && g.u32(work + 8) == 0x00420061);
                CHECK(int32_t(g.call("RtlCompareUnicodeString", {source, destination, 1})) < 0);
                CHECK((g.call("RtlEqualUnicodeString", {source, destination, 1}) & 0xFF) == 0);

                CHECK((g.call("RtlCreateUnicodeString", {destination, letters}) & 0xFF) == 1);
                const uint32_t owned = g.u32(destination + 4);
                CHECK(owned && owned != letters && g.u32(owned) == 0x00420061);
                g.call("RtlFreeUnicodeString", {destination});
                g.put32(destination, 0x00100000);
                g.put32(destination + 4, work);
                CHECK(g.call("RtlIntegerToUnicodeString", {0x2AB, 16, destination}) == 0);
                CHECK(g.u32(destination) == 0x00100006 && g.u32(work) == 0x00410032 && g.u32(work + 4) == 'B');
                CHECK(g.call("RtlUnicodeStringToInteger", {destination, 16, snapshot}) == 0 && g.u32(snapshot) == 0x2AB);

                const uint16_t signed_hex[] = {' ', '-', '0', 'x', '2', 'a', '?', 0};
                g.call("RtlInitUnicodeString", {source, g.bytes(signed_hex, sizeof(signed_hex))});
                CHECK(g.call("RtlUnicodeStringToInteger", {source, 0, snapshot}) == 0 && g.u32(snapshot) == uint32_t(-42));
                CHECK(g.call("RtlUnicodeStringToInteger", {source, 3, snapshot}) == invalid && g.u32(snapshot) == uint32_t(-42));
                g.put32(destination, 0x00040000);
                g.put32(work, 0xCCCCCCCC);
                CHECK(g.call("RtlIntegerToUnicodeString", {123, 10, destination}) == 0x80000005);
                CHECK(g.u32(destination) == 0x00040006 && g.u32(work) == 0xCCCCCCCC);
            }

            {
                // XC_MAX_OS, the whole user section: each field as its single setting answers.
                const uint32_t section = g.alloc(0x60), type = g.alloc(4), size = g.alloc(4), single = g.alloc(4);
                CHECK(g.call("ExQueryNonVolatileSetting", {0xFF, type, section, 0x5F, size}) == 0xC0000023);
                CHECK(g.call("ExQueryNonVolatileSetting", {0xFF, type, section, 0x60, size}) == 0);
                CHECK(g.u32(type) == 3 && g.u32(size) == 0x60);
                const std::pair<uint32_t, uint32_t> fields[] = {{0x007, 0x30}, {0x008, 0x34}, {0x009, 0x38}, {0x00A, 0x3C},
                                                                {0x00B, 0x40}, {0x00C, 0x44}, {0x011, 0x58}, {0x012, 0x5C}};
                for (const auto& [setting, offset] : fields) {
                    CHECK(g.call("ExQueryNonVolatileSetting", {setting, type, single, 4, size}) == 0);
                    CHECK(g.u32(section + offset) == g.u32(single));
                }
                CHECK(g.u32(section + 0x5C) == 1);  // DVD region 1
            }

            CHECK(g.call("RtlNtStatusToDosError", {0xC0000001}) == 31);
            CHECK(g.call("RtlNtStatusToDosError", {0xC000004B}) == 5);
            CHECK(g.call("RtlNtStatusToDosError", {0x102}) == 1460);
            CHECK(g.call("RtlNtStatusToDosError", {0xC0000056}) == 5);
            CHECK(g.call("RtlNtStatusToDosError", {0xD0000008}) == 6);
            CHECK(g.call("RtlNtStatusToDosError", {0x80070005}) == 5);
            CHECK(g.call("RtlNtStatusToDosError", {0xE0000001}) == 0xE0000001);

            const uint16_t late_date[] = {30827, 12, 31, 23, 59, 59, 999, 0};
            const uint32_t date = g.bytes(late_date, sizeof(late_date));
            const uint32_t ticks = g.alloc(8);
            CHECK(g.call("RtlTimeFieldsToTime", {date, ticks}) == 1);
            CHECK(g.u32(ticks) == 0xF06C58F0 && g.u32(ticks + 4) == 0x7FFF35F4);
            g.put32(date, 30828u | 1u << 16);
            CHECK(g.call("RtlTimeFieldsToTime", {date, ticks}) == 0);
            CHECK(g.u32(ticks) == 0xF06C58F0 && g.u32(ticks + 4) == 0x7FFF35F4);

            host::sched::queue_apc_self(0x12345, 1, 2, 3);
            CHECK(g.call("KeDelayExecutionThread", {1, 1, immediate}) == 0xC0);
            CHECK(g_io_completion == std::vector<uint32_t>({0x12345, 1, 2, 3}));
            g_io_completion.clear();

            const uint32_t far_timer = g.alloc(40), near_timer = g.alloc(40);
            g.call("KeInitializeTimerEx", {far_timer, 0});
            g.call("KeInitializeTimerEx", {near_timer, 1});
            // KPROCESSOR_MODE and BOOLEAN are bytes: what a caller left above
            // them doesn't make an alertable user-mode wait an ordinary one
            // (whose queued APCs then never ran).
            host::sched::queue_apc_self(0x12345, 4, 5, 6);
            CHECK(g.call("KeDelayExecutionThread", {0xFFFFFF01u, 0xFFFFFF01u, immediate}) == 0xC0);
            CHECK(g_io_completion == std::vector<uint32_t>({0x12345, 4, 5, 6}));
            g_io_completion.clear();
            host::sched::queue_apc_self(0x12345, 7, 8, 9);
            CHECK(g.call("KeWaitForSingleObject", {far_timer, 0, 0xFFFFFF01u, 0xFFFFFF01u, immediate}) == 0xC0);
            CHECK(g_io_completion == std::vector<uint32_t>({0x12345, 7, 8, 9}));
            g_io_completion.clear();
            CHECK(host::sched::set_timer(g.c, far_timer, INT64_MIN, 0, 0) == 0);
            CHECK(host::sched::set_timer(g.c, near_timer, -50, 0, 0) == 0);
            const auto start = host::clock::now();
            CHECK(g.call("KeWaitForSingleObject", {near_timer, 0, 0, 0, 0}) == 0);
            CHECK(host::clock::now() - start == std::chrono::microseconds(5));
            CHECK(host::sched::cancel_timer(g.c, far_timer));

            const uint32_t exec_info = g.alloc(16), due = g.alloc(8);
            CHECK(g.call("NtCreateTimer", {out, 0, 1}) == 0);
            const uint32_t executive = g.u32(out);
            const uint32_t executive_object = host::sched::handle_object(executive, false);
            CHECK(g.call("NtQueryTimer", {executive, exec_info}) == 0);
            CHECK(g.u32(exec_info) == 0 && g.u32(exec_info + 4) == 0 && g.ram[exec_info + 8] == 0);
            g.put32(due, uint32_t(-50));
            g.put32(due + 4, UINT32_MAX);
            g.put32(previous, 0xBABABA23);
            CHECK(g.call("NtSetTimerEx", {executive, due, 0x13579, 1, 0x2468, 0, 0, previous}) == 0);
            CHECK(g.u32(previous) == 0xBABABA00);
            CHECK(g.call("NtQueryTimer", {executive, exec_info}) == 0 && g.u32(exec_info) == 50);
            CHECK(g.call("NtWaitForSingleObject", {empty, 1, 0}) == 0xC0);
            CHECK(g_io_completion.size() == 4 && g_io_completion.front() == 0x13579 && g_io_completion[1] == 0x2468);
            g_io_completion.clear();
            CHECK(g.call("NtQueryTimer", {executive, exec_info}) == 0 && g.ram[exec_info + 8] == 1);
            CHECK(g.call("NtCancelTimer", {executive, previous}) == 0 && g.u32(previous) == 0xBABABA01);
            CHECK(g.call("NtWaitForSingleObject", {executive, 0, immediate}) == 0);
            CHECK(g.call("NtWaitForSingleObject", {executive, 0, immediate}) == 0x102);
            CHECK(g.call("NtClose", {executive}) == 0);
            CHECK(g.call("ExQueryPoolBlockSize", {executive_object}) == 0);
        }

        CHECK(g.call("NtSuspendThread", {empty, previous}) == 0xC0000024);
        CHECK(g.call("NtResumeThread", {empty, previous}) == 0xC0000024);
        const uint64_t thread_baseline = host::vm().reserved_bytes();
        for (uint32_t routine : {return_thread, exit_thread, return_thread, exit_thread}) {
            CHECK(g.call("PsCreateSystemThreadEx", {out, 0, 0, 32, 0, routine, 0, 0, 0, 0}) == 0);
            const uint32_t thread = g.u32(out);
            CHECK(host::vm().reserved_bytes() == thread_baseline + 0x5000);
            CHECK(g.call("NtWaitForSingleObject", {thread, 0, 0}) == 0);
            CHECK(host::vm().reserved_bytes() == thread_baseline);
            CHECK(g.call("NtWaitForSingleObject", {thread, 0, immediate}) == 0);
            CHECK(g.call("NtSuspendThread", {thread, previous}) == 0xC000004B);
            CHECK(g.call("NtQueueApcThread", {thread, 1, 2, 3, 4}) == 0xC0000001);
            CHECK(g.call("NtClose", {thread}) == 0);
        }
        {
            // NtYieldExecution gives way to a ready thread below the caller's
            // priority too (SwitchToThread waiting on a lower one's work).
            constexpr uint32_t lower_work = 0x1234000C;
            g_io_completion.clear();
            CHECK(g.call("PsCreateSystemThreadEx", {out, 0, 0, 0, 0, lower_work, 0, 0, 0, 0}) == 0);
            const uint32_t worker = g.u32(out);
            g.call("KeSetBasePriorityThread", {map.kthread(), 2});
            CHECK(g_io_completion.empty());
            CHECK(g.call("NtYieldExecution", {}) == 0);
            CHECK(!g_io_completion.empty() && g_io_completion.front() == lower_work);
            g.call("KeSetBasePriorityThread", {map.kthread(), 0});
            CHECK(g.call("NtWaitForSingleObject", {worker, 0, 0}) == 0 && g.call("NtClose", {worker}) == 0);
            CHECK(g.call("NtYieldExecution", {}) == 0x40000024);  // nothing ready: STATUS_NO_YIELD_PERFORMED
            g_io_completion.clear();
        }
        {
            // A suspended waiter takes nothing: the sync event set meanwhile
            // stays set, and goes to it when it's resumed.
            const uint32_t snapshot = g.alloc(8);
            CHECK(g.call("NtCreateEvent", {out, 0, 1, 0}) == 0);
            const uint32_t sync_event = g.u32(out);
            CHECK(g.call("PsCreateSystemThreadEx", {out, 0, 0, 0, 0, wait_event, sync_event, 0, 0, 0}) == 0);
            const uint32_t waiter = g.u32(out);
            CHECK(g.call("KeDelayExecutionThread", {0, 0, immediate}) == 0);  // it runs, and waits
            CHECK(g.call("NtSuspendThread", {waiter, previous}) == 0 && g.u32(previous) == 0);
            CHECK(g.call("NtSetEvent", {sync_event, previous}) == 0);
            CHECK(g.call("NtQueryEvent", {sync_event, snapshot}) == 0 && g.u32(snapshot + 4) == 1 && g_io_completion.empty());
            CHECK(g.call("NtResumeThread", {waiter, previous}) == 0 && g.u32(previous) == 1);
            CHECK(g.call("NtQueryEvent", {sync_event, snapshot}) == 0 && g.u32(snapshot + 4) == 0);
            CHECK(g.call("NtWaitForSingleObject", {waiter, 0, 0}) == 0);
            CHECK(g_io_completion == std::vector<uint32_t>({wait_event}));
            g_io_completion.clear();
            CHECK(g.call("NtClose", {waiter}) == 0 && g.call("NtClose", {sync_event}) == 0);
        }
        const uint32_t mutant_handles = g.alloc(8);
        CHECK(g.call("NtCreateMutant", {mutant_handles + 4, 0, 0}) == 0);
        CHECK(g.call("PsCreateSystemThreadEx", {out, 0, 0, 0, 0, abandon_mutants, mutant_handles, 0, 0, 0}) == 0);
        const uint32_t owner = g.u32(out);
        CHECK(g.call("NtWaitForSingleObject", {owner, 0, 0}) == 0);
        CHECK(g.call("NtClose", {owner}) == 0);
        const uint32_t abandoned_wait = g.alloc(8);
        g.put32(abandoned_wait, empty);
        for (uint32_t slot : {mutant_handles, mutant_handles + 4}) {
            const uint32_t mutant = g.u32(slot), mutant_object = host::sched::handle_object(mutant, false);
            g.put32(abandoned_wait + 4, mutant);
            CHECK(g.call("NtWaitForMultipleObjectsEx", {2, abandoned_wait, 1, 0, 0, immediate}) == 0x81);
            CHECK(g.call("NtReleaseMutant", {mutant, previous}) == 0 && g.u32(previous) == 0);
            CHECK(g.call("NtWaitForSingleObject", {mutant, 0, immediate}) == 0);
            CHECK(g.call("NtReleaseMutant", {mutant, 0}) == 0);
            CHECK(g.call("ExQueryPoolBlockSize", {mutant_object}) == 0x20);
            CHECK(g.call("NtClose", {mutant}) == 0);
            CHECK(g.call("ExQueryPoolBlockSize", {mutant_object}) == 0);  // freed with its last handle
        }
        {  // an owned mutant stays until its owner releases or abandons it; a kept object stays
            CHECK(g.call("NtCreateMutant", {out, 0, 1}) == 0);
            const uint32_t owned = g.u32(out), owned_object = host::sched::handle_object(owned, false);
            CHECK(g.call("NtCreateEvent", {out, 0, 0, 0}) == 0);
            const uint32_t kept = g.u32(out), kept_object = host::sched::handle_object(kept);
            CHECK(g.call("NtClose", {owned}) == 0 && g.call("NtClose", {kept}) == 0);
            CHECK(g.call("ExQueryPoolBlockSize", {owned_object}) == 0x20);
            CHECK(g.call("ExQueryPoolBlockSize", {kept_object}) == 0x10);
        }
        CHECK(g.call("NtCreateEvent", {out, 0, 0, 1}) == 0);
        const uint32_t event = g.u32(out), event_pool = host::sched::handle_object(event, false);
        CHECK(g.call("NtWaitForSingleObject", {event, 0, immediate}) == 0);
        CHECK(g.call("NtClearEvent", {event}) == 0);
        CHECK(g.call("NtWaitForSingleObject", {event, 0, immediate}) == 0x102);
        CHECK(g.call("NtClearEvent", {empty}) == 0xC0000024);
        CHECK(g.call("NtClose", {event}) == 0);
        CHECK(g.call("ExQueryPoolBlockSize", {event_pool}) == 0);  // freed with its last handle
        CHECK(g.call("NtClearEvent", {event}) == 0xC0000008);
        CHECK(g.call("NtCreateSemaphore", {out, g.attributes("SemaphoreTest"), 1, 2}) == 0);
        const uint32_t handle = g.u32(out);
        CHECK(g.call("NtCreateSemaphore", {out, g.attributes("semaphoretest"), 0, 1}) == 0x40000000);
        const uint32_t reopened = g.u32(out);
        CHECK(reopened != handle);

        const uint32_t handles = g.alloc(8);
        g.put32(handles, handle);
        g.put32(handles + 4, empty);
        CHECK(g.call("NtWaitForMultipleObjectsEx", {2, handles, 0, 0, 0, immediate}) == 0x102);
        CHECK(g.call("NtWaitForSingleObject", {reopened, 0, immediate}) == 0);
        CHECK(g.call("NtWaitForSingleObject", {handle, 0, immediate}) == 0x102);

        CHECK(g.call("NtReleaseSemaphore", {reopened, 2, previous}) == 0);
        CHECK(g.u32(previous) == 0);
        g.put32(previous, 0x1234);
        CHECK(g.call("NtReleaseSemaphore", {handle, 0x7FFFFFFF, previous}) == 0xC0000047);
        CHECK(g.call("RtlNtStatusToDosError", {0xC0000047}) == 298);  // ERROR_TOO_MANY_POSTS
        CHECK(g.call("RtlNtStatusToDosError", {0xC0000005}) == 998);  // ERROR_NOACCESS
        CHECK(g.u32(previous) == 0x1234);
        CHECK(g.call("NtReleaseSemaphore", {handle, 0, 0}) == 0xC000000D);
        CHECK(g.call("NtWaitForSingleObject", {handle, 0, immediate}) == 0);
        CHECK(g.call("NtWaitForSingleObject", {reopened, 0, immediate}) == 0);
        CHECK(g.call("NtWaitForSingleObject", {handle, 0, immediate}) == 0x102);
        const uint32_t objects = g.alloc(8);
        g.put32(objects, host::sched::handle_object(empty, false));
        g.put32(objects + 4, host::sched::handle_object(handle, false));
        CHECK(g.call("KeWaitForMultipleObjects", {2, objects, 1, 6, 1, 0, immediate, 0}) == 0x102);
        CHECK(g.call("NtReleaseSemaphore", {handle, 1, 0}) == 0);
        CHECK(g.call("KeWaitForMultipleObjects", {2, objects, 0, 6, 1, 0, immediate, 0}) == 0x102);
        CHECK(g.call("KeWaitForMultipleObjects", {2, objects, 1, 6, 1, 0, immediate, 0}) == 1);
        CHECK(g.call("NtReleaseSemaphore", {empty, 1, 0}) == 0);
        CHECK(g.call("NtReleaseSemaphore", {handle, 1, 0}) == 0);
        CHECK(g.call("KeWaitForMultipleObjects", {2, objects, 0, 6, 1, 0, immediate, 0}) == 0);
        CHECK(g.call("KeWaitForMultipleObjects", {4, objects, 1, 6, 1, 0, immediate, 0}) == 0xC000000D);
        CHECK(g.call("NtClose", {reopened}) == 0);
        CHECK(g.call("NtReleaseSemaphore", {reopened, 1, 0}) == 0xC0000008);
        CHECK(g.call("NtReleaseSemaphore", {handle, 1, 0}) == 0);
        CHECK(g.call("NtClose", {handle}) == 0);
        CHECK(g.call("ExQueryPoolBlockSize", {g.u32(objects + 4)}) == 0);  // the last handle closed
        CHECK(g.call("NtClose", {empty}) == 0);

        // Exercise the title's recompiled XInput entry points with a headless pad.
        {
            host::register_xinput(nullptr);
            const uint32_t gamepad = host::xdk_symbol("g_DeviceType_Gamepad")->address;
            const uint32_t inserted = g.alloc(4), removed = g.alloc(4), state = g.alloc(24), feedback = g.alloc(72);
            CHECK(g.call_xdk("XGetDevices", {gamepad}) == 0);
            const auto input_frame = static_cast<unsigned long long>(host::frames_shown());
            CHECK(host::set_input_script(strf("%llu:a/2", input_frame), nullptr, 3));
            CHECK(g.call_xdk("XGetDeviceChanges", {gamepad, 0, removed}) == 0);
            CHECK(g.call_xdk("XGetDeviceChanges", {gamepad, inserted, removed}) == 1);
            CHECK(g.u32(inserted) == 8 && g.u32(removed) == 0);
            const uint32_t controller = g.call_xdk("XInputOpen", {gamepad, 3, 0, 0});
            CHECK(controller);
            CHECK(g.call_xdk("XInputGetState", {controller, state}) == 0 && g.u32(state) == 1 && g.ram[state + 6] == 255);
            CHECK(g.call_xdk("XInputGetState", {controller, state}) == 0 && g.u32(state) == 1);

            CHECK(g.call("NtCreateEvent", {out, 0, 1, 0}) == 0);
            const uint32_t feedback_event = g.u32(out);
            g.put32(feedback + 4, feedback_event);
            CHECK(g.call_xdk("XInputSetState", {controller, feedback}) == 997 && g.u32(feedback) == 0);
            CHECK(g.u32(feedback + 4) == feedback_event);
            CHECK(g.call("NtWaitForSingleObject", {feedback_event, 0, immediate}) == 0);
            CHECK(g.call("NtWaitForSingleObject", {feedback_event, 0, immediate}) == 0x102);
            CHECK(g.call("NtClose", {feedback_event}) == 0);

            CHECK(host::set_input_script("", nullptr, 3));
            CHECK(host::set_input_script(strf("%llu:b/2", input_frame), nullptr, 3));
            CHECK(g.call_xdk("XGetDeviceChanges", {gamepad, inserted, removed}) == 1);
            CHECK(g.u32(inserted) == 8 && g.u32(removed) == 8);
            CHECK(g.call_xdk("XInputGetState", {controller, state}) == 1167);
            g.call_xdk("XInputClose", {controller});
            CHECK(g.call_xdk("XInputGetState", {controller, state}) == 6);
            CHECK(host::set_input_script("", nullptr, 3));
        }

        // Directory and device completions signal events immediately and
        // deliver their callbacks only when the calling thread waits alertably.
        namespace fs = std::filesystem;
        const auto root = scratch() / "qilin_io_completion_tests";
        fs::create_directories(root / "disc");
        std::ofstream(root / "disc" / "entry.dat") << "test";
        host::register_kernel_io({root / "disc", root / "disk"});
        const uint32_t file_handle = g.alloc(4), iosb = g.alloc(8), buffer = g.alloc(128);
        CHECK(g.call("NtOpenFile", {file_handle, 0x80100001, g.attributes("\\Device\\CdRom0\\"), iosb, 3, 0x21}) == 0);
        const uint32_t directory = g.u32(file_handle), mask = g.object_string("*.dat");
        CHECK(g.call("NtCreateEvent", {out, 0, 0, 0}) == 0);
        const uint32_t completion_event = g.u32(out);
        CHECK(g.call("NtQueryDirectoryFile", {directory, 0xFFFFFFFF, 0, 0, iosb, buffer, 128, 1, mask, 0}) == 0xC0000008);
        // An Event that isn't an event (a semaphore) is refused, as the kernel's
        // object type check refuses it, and the semaphore's count is left alone.
        CHECK(g.call("NtCreateSemaphore", {out, 0, 0, 5}) == 0);
        const uint32_t not_an_event = g.u32(out), count = g.alloc(8);
        CHECK(g.call("NtQueryDirectoryFile", {directory, not_an_event, 0, 0, iosb, buffer, 128, 1, mask, 0}) == 0xC0000024);
        CHECK(g.call("NtReadFile", {directory, not_an_event, 0, 0, iosb, buffer, 1, 0}) == 0xC0000024);
        CHECK(g.call("NtQuerySemaphore", {not_an_event, count}) == 0 && g.u32(count) == 0);
        CHECK(g.call("NtClose", {not_an_event}) == 0);
        CHECK(g.call("NtQueryDirectoryFile", {directory, completion_event, 0x12345, 0x54321, iosb, buffer, 128, 1, mask, 0}) == 0);
        CHECK(g.u32(iosb + 4) == 73 && g_io_completion.empty());
        CHECK(g.call("NtWaitForSingleObject", {completion_event, 0, immediate}) == 0);
        CHECK(g.call("NtWaitForSingleObject", {completion_event, 1, immediate}) == 0 && g_io_completion.empty());  // the set event first
        CHECK(g.call("KeDelayExecutionThread", {1, 1, immediate}) == 0xC0);
        CHECK(g_io_completion == std::vector<uint32_t>({0x12345, 0x54321, iosb, 0}));
        CHECK(g.call("NtClearEvent", {completion_event}) == 0);
        CHECK(g.call("NtQueryDirectoryFile", {directory, completion_event, 0, 0, iosb, buffer, 128, 1, 0, 0}) == 0x80000006);
        CHECK(g.u32(iosb) == 0x80000006 && g.u32(iosb + 4) == 0);
        CHECK(g.call("NtWaitForSingleObject", {completion_event, 0, immediate}) == 0);
        // A routine runs for a call that warns (no more files), not for one that returns an error (no such file).
        g_io_completion.clear();
        CHECK(g.call("NtQueryDirectoryFile", {directory, 0, 0x12345, 1, iosb, buffer, 128, 1, 0, 0}) == 0x80000006);
        CHECK(g.call("KeDelayExecutionThread", {1, 1, immediate}) == 0xC0 && g_io_completion.size() == 4);
        g_io_completion.clear();
        const uint32_t nowhere = g.alloc(8);
        g.put32(nowhere, 4 | 5u << 16), g.put32(nowhere + 4, g.bytes("none", 5));
        CHECK(g.call("NtQueryDirectoryFile", {directory, 0, 0x12345, 1, iosb, buffer, 128, 1, nowhere, 1}) == 0xC000000F);
        CHECK(g.call("KeDelayExecutionThread", {1, 1, immediate}) == 0 && g_io_completion.empty());
        CHECK(g.call("NtClose", {directory}) == 0);
        CHECK(g.call("NtOpenFile", {file_handle, 0x80100000, g.attributes("\\Device\\Harddisk0\\Partition3"), iosb, 0, 0x18}) == 0);
        const uint32_t device = g.u32(file_handle);
        CHECK(g.call("NtClearEvent", {completion_event}) == 0);
        g_io_completion.clear();
        CHECK(g.call("NtDeviceIoControlFile", {device, completion_event, 0x12345, 0x54321, iosb, 0x74004, 0, 0, buffer, 32}) == 0);
        CHECK(g.u32(iosb + 4) == 32);
        CHECK(g.call("NtWaitForSingleObject", {completion_event, 0, immediate}) == 0);
        CHECK(g.call("NtWaitForSingleObject", {completion_event, 1, immediate}) == 0 && g_io_completion.empty());  // the set event first
        CHECK(g.call("KeDelayExecutionThread", {1, 1, immediate}) == 0xC0);
        CHECK(g_io_completion == std::vector<uint32_t>({0x12345, 0x54321, iosb, 0}));
        CHECK(g.call("NtClearEvent", {completion_event}) == 0);
        CHECK(g.call("NtFsControlFile", {device, completion_event, 0, 0, iosb, 0x90020, 0, 0, 0, 0}) == 0);
        CHECK(g.call("NtWaitForSingleObject", {completion_event, 0, immediate}) == 0);
        CHECK(g.call("NtClose", {device}) == 0);
        CHECK(g.call("NtOpenFile", {file_handle, 0x80100000, g.attributes("\\Device\\Harddisk0\\Partition0"), iosb, 0, 0x18}) == 0);
        const uint32_t raw = g.u32(file_handle), offset = g.alloc(8), sector = g.alloc(512);
        CHECK(g.call("NtClearEvent", {completion_event}) == 0);
        g_io_completion.clear();
        CHECK(g.call("NtReadFile", {raw, completion_event, 0x12345, 0x54321, iosb, sector, 512, offset}) == 0);
        CHECK(g.u32(iosb + 4) == 512);
        CHECK(g.call("NtWaitForSingleObject", {completion_event, 0, immediate}) == 0);
        CHECK(g.call("NtWaitForSingleObject", {completion_event, 1, immediate}) == 0 && g_io_completion.empty());  // the set event first
        CHECK(g.call("KeDelayExecutionThread", {1, 1, immediate}) == 0xC0);
        CHECK(g_io_completion == std::vector<uint32_t>({0x12345, 0x54321, iosb, 0}));
        CHECK(g.call("NtClose", {raw}) == 0);
        CHECK(g.call("NtClose", {completion_event}) == 0);
        fs::remove(root / "disc" / "entry.dat");
    }

    // Real-time input routes must not depend on the number of frames.
    {
        host::clock::use_virtual();
        std::string why;
        CHECK(host::set_input_script("ms:100:a/200", &why, 3));
        CHECK(host::with_script(3, {}).analog[0] == 0);
        host::frame_shown();
        host::clock::spend(std::chrono::milliseconds(100));
        CHECK(host::with_script(3, {}).analog[0] == 255);
        host::clock::spend(std::chrono::milliseconds(199));
        CHECK(host::with_script(3, {}).analog[0] == 255);
        host::clock::spend(std::chrono::milliseconds(1));
        CHECK(host::with_script(3, {}).analog[0] == 0);
        CHECK(host::set_input_script("ms:10:b", &why, 3));
        CHECK(host::with_script(3, {}).analog[1] == 0);  // epoch reset
        host::clock::spend(std::chrono::milliseconds(10));
        CHECK(host::with_script(3, {}).analog[1] == 255);
        CHECK(!host::set_input_script("ms:", &why, 3) && host::with_script(3, {}).analog[1] == 255);
        CHECK(!host::set_input_script("ms:invalid", &why, 3));
        CHECK(why.find("MS:BUTTONS") != std::string::npos);
        CHECK(!host::set_input_script("ms:18446744073709551615:a/1", &why, 3));
        CHECK(why.find("millisecond") != std::string::npos);
        host::clock::spend(std::chrono::milliseconds(99));
        CHECK(host::with_script(3, {}).analog[1] == 255);  // rejected routes preserve the old epoch
        host::clock::spend(std::chrono::milliseconds(1));
        CHECK(host::with_script(3, {}).analog[1] == 0);
        CHECK(host::set_input_script("", &why, 3));
        CHECK(!(host::scripted_ports() & 8));
    }

    host::finish_file_work();  // nothing still being closed in the scratch folder
    std::error_code scratch_ec;
    std::filesystem::remove_all(scratch(), scratch_ec);
    if (failures) std::fprintf(stderr, "%d check(s) failed\n", failures);
    else std::printf("all host tests passed\n");
    return failures != 0;
}
