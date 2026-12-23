// Tests for loading.cpp: the lifted functions stood in for by what they read
// and write, on made-up memory. No game files. The files' own order (what the
// disc serves for the cache partition, a movie's pending read, a save that
// couldn't be written) is tested on made-up folders.
#include <algorithm>
#include <bit>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <random>
#include <string>
#include <thread>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

#include "host.hpp"
#include "settings.hpp"
#include "strf.hpp"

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

constexpr uint32_t kRam = 0x560000, kReadsDone = 0xE9E60, kOpenMovie = 0x1071A0, kStartPressed = 0x1431B0;
constexpr uint32_t kReadsLeft = 0x506624, kSceneReading = 0x4DEDAC, kNoDiscError = 0x4DD8F8, kMovies = 0x50E0B4;
std::unique_ptr<uint8_t[]> g_ram;
rt::Context g_c{};
platform::Settings g_s;
std::function<void(uint32_t fn, uint32_t arg)> g_called;  // what the runtime calls in the game

rt::Mem mem() { return {g_c.mem, g_c.mem_size}; }
uint32_t word(uint32_t a) { return rt::ld32(mem(), a, 0); }
void set(uint32_t a, uint32_t v) { rt::st32(mem(), a, v, 0); }

void clear() {
    std::fill_n(g_ram.get(), kRam, uint8_t(0));
    g_s = platform::Settings{};
    g_s.frame_rate = platform::Settings::FrameRate::Sixty;
    g_c.esp = 0x8000;
    g_c.ret_to = 0x1234;
}

void run(uint32_t fn, const std::function<void()>& original) {
    CHECK(host::loading_begin(g_c, fn));
    original();
    CHECK(host::loading_end(g_c, fn));
}

// A scene's file of `parts` reads, each done as it is asked for: how many
// were seen to in one frame.
int parts_in_a_frame(int parts) {
    int seen = 0;
    set(kSceneReading, 1), set(kReadsLeft, 1), set(0x54632C, 2);
    const auto look = [&] {
        if (++seen == parts) set(kSceneReading, 0), set(kReadsLeft, 0);
    };
    g_called = [&](uint32_t fn, uint32_t) {
        CHECK(fn == kReadsDone);
        g_c.ret_to = 0;
        run(kReadsDone, look);  // hooked as any call of it is
    };
    run(kReadsDone, look);
    CHECK(g_c.ret_to == 0x1234);
    return seen;
}

void reads() {
    clear();
    CHECK(parts_in_a_frame(5) == 5);
    // Another file's read alone, and the console's own pace: once a frame.
    clear();
    g_called = [](uint32_t, uint32_t) { CHECK(false); };
    set(kReadsLeft, 1);
    run(kReadsDone, [] {});
    clear();
    g_s.frame_rate = platform::Settings::FrameRate::Original;
    CHECK(parts_in_a_frame(5) == 1);
    // A file that never ends (its reads not done yet): back within the frame.
    clear();
    CHECK(parts_in_a_frame(-1) > 1);
    // The first scene, before any picture (the loader's step still 0): most
    // of a frame's time. Once it has been up, never again.
    const auto frame = [] {
        const auto from = std::chrono::steady_clock::now();
        parts_in_a_frame(-1);
        return std::chrono::steady_clock::now() - from;
    };
    clear();
    CHECK(frame() >= std::chrono::milliseconds(50));
    set(0x510F60, 5);
    parts_in_a_frame(1);
    set(0x510F60, 0);
    CHECK(frame() >= std::chrono::milliseconds(4));
    set(0x54632C, 0);
    int looks = 0;  // (a count, not a time: a busy computer may stop the test anywhere)
    g_called = [&](uint32_t, uint32_t) {
        ++looks;
        g_c.ret_to = 0;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    };
    set(kSceneReading, 1), set(kReadsLeft, 1);
    run(kReadsDone, [] {});
    CHECK(looks <= 1);  // (none, if the computer was away for the millisecond)
}

// ---- Files

namespace fs = std::filesystem;
uint32_t g_next = 0x10000;  // guest memory for names and structures

uint32_t put(const void* bytes, size_t n) {
    const uint32_t at = g_next;
    if (n) std::memcpy(g_ram.get() + at, bytes, n);
    g_next += uint32_t(n + 15) & ~15u;
    return at;
}
uint32_t named(const std::string& name) {  // OBJECT_ATTRIBUTES
    const uint32_t text = put(name.c_str(), name.size() + 1);
    const uint32_t string[2] = {uint32_t(name.size()) | uint32_t(name.size() + 1) << 16, text};
    const uint32_t attributes[3] = {0, put(string, sizeof string), 0x40};
    return put(attributes, sizeof attributes);
}
uint32_t nt(const char* fn, std::initializer_list<uint32_t> args) {
    g_c.esp = 0x8000 - 4 * uint32_t(args.size() + 1);
    uint32_t at = g_c.esp;
    set(at, 0x5555);
    for (const uint32_t a : args) set(at += 4, a);
    rt::call_unlifted(g_c, host::kernel_addr(host::kernel_export(std::string_view(fn))->ordinal));
    return g_c.eax;
}
constexpr uint32_t kHandle = 0x9000, kIosb = 0x9010, kTimes = 0x9100, kBuffer = 0x100000;
constexpr uint32_t kReading = 0x80100000, kWriting = 0xC0100000, kPendingStatus = 0x103;
uint32_t opened(const std::string& name, uint32_t access = kReading, uint32_t options = 0x40) {
    return nt("NtOpenFile", {kHandle, access, named(name), kIosb, 1, options});
}
uint32_t created(const std::string& name) { return nt("NtCreateFile", {kHandle, kWriting, named(name), kIosb, 0, 0x80, 0, 5, 0x60}); }
std::string text_of(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}
void write_text(const fs::path& file, const std::string& text) {
    fs::create_directories(file.parent_path());
    std::ofstream(file, std::ios::binary) << text;
}
std::string read_now(uint32_t handle, uint32_t length) {
    return nt("NtReadFile", {handle, 0, 0, 0, kIosb, kBuffer, length, 0}) ? "" : std::string(reinterpret_cast<const char*>(g_ram.get() + kBuffer), word(kIosb + 4));
}

// The cache partition's copies of the disc's files.
void copies(const fs::path& root) {
    const fs::path disc = root / "disc", hdd = root / "hdd", copy = hdd / "partition5" / "Bundles" / "a.bnl";
    const std::string z = "\\Device\\Harddisk0\\Partition5\\";
    const auto start = [&](platform::Settings::FrameRate rate) {
        clear();
        g_next = 0x10000;
        g_s.frame_rate = rate;
        write_text(copy, "copy");
        write_text(hdd / "partition5" / "Bundles" / "mine.bnl", "mine");
        write_text(hdd / "partition5" / "other.dat", "other");
        host::register_kernel_io({disc, hdd});
        host::finish_file_work();
    };
    write_text(disc / "bundles" / "A.bnl", "from the disc");
    write_text(disc / "other.dat", "x");
    start(platform::Settings::FrameRate::Sixty);
    // An earlier run's copy goes; what the disc hasn't, or isn't a copy the game makes, stays.
    CHECK(!fs::exists(copy) && fs::exists(hdd / "partition5" / "Bundles" / "mine.bnl") && fs::exists(hdd / "partition5" / "other.dat"));
    // The two compare as the same file, and the copy is the disc's own.
    CHECK(nt("NtQueryFullAttributesFile", {named("\\Device\\CdRom0\\bundles\\a.bnl"), kTimes}) == 0);
    const std::string there(reinterpret_cast<const char*>(g_ram.get() + kTimes), 48);
    CHECK(nt("NtQueryFullAttributesFile", {named(z + "bundles\\a.bnl"), kTimes}) == 0);
    CHECK(there == std::string(reinterpret_cast<const char*>(g_ram.get() + kTimes), 48));
    CHECK(opened(z + "bundles\\a.bnl") == 0 && read_now(word(kHandle), 64) == "from the disc");
    CHECK(nt("NtClose", {word(kHandle)}) == 0);
    CHECK(opened(z + "bundles\\mine.bnl") == 0 && read_now(word(kHandle), 64) == "mine");
    CHECK(nt("NtClose", {word(kHandle)}) == 0);
    CHECK(opened(z + "other.dat") == 0 && read_now(word(kHandle), 64) == "other");
    CHECK(nt("NtClose", {word(kHandle)}) == 0);
    // Changed in the menu meanwhile: as the run started, or a copy the game was told is there wouldn't be.
    g_s.frame_rate = platform::Settings::FrameRate::Original;
    CHECK(opened(z + "bundles\\a.bnl") == 0 && nt("NtClose", {word(kHandle)}) == 0);
    // To be written, it's the partition's; the disc's stays as it is.
    CHECK(created(z + "bundles\\a.bnl") == 0 && nt("NtClose", {word(kHandle)}) == 0);
    host::finish_file_work();
    CHECK(fs::exists(copy) && text_of(disc / "bundles" / "A.bnl") == "from the disc");
    // The console's own way: the copy stays and is what's read.
    start(platform::Settings::FrameRate::Original);
    CHECK(fs::exists(copy) && opened(z + "bundles\\a.bnl") == 0 && read_now(word(kHandle), 64) == "copy");
    CHECK(nt("NtClose", {word(kHandle)}) == 0);
}

// A movie read whole into memory: pending, then there; whatever is done with
// its handle waits for it.
void movie_reads(const fs::path& root) {
    const fs::path disc = root / "disc";
    const std::string movie(300'000, 'm');
    write_text(disc / "movie" / "one", movie);
    const auto start = [&](platform::Settings::FrameRate rate) {
        clear();
        g_next = 0x10000;
        g_s.frame_rate = rate;
        host::register_kernel_io({disc, root / "hdd"});
        CHECK(opened("\\Device\\CdRom0\\movie\\one") == 0);
        return word(kHandle);
    };
    const auto there = [&] { return std::memcmp(g_ram.get() + kBuffer, movie.data(), movie.size()) == 0; };
    uint32_t h = start(platform::Settings::FrameRate::Sixty);
    CHECK(nt("NtReadFile", {h, 0, 0, 0, kIosb, kBuffer, 300'000, 0}) == kPendingStatus);
    // Closed at once: the read ends first, and its status is told.
    CHECK(nt("NtClose", {h}) == 0);
    CHECK(word(kIosb) == 0 && word(kIosb + 4) == 300'000 && there());
    // The same handle afterwards: at the file's end, and read again from its start.
    h = start(platform::Settings::FrameRate::Sixty);
    CHECK(nt("NtReadFile", {h, 0, 0, 0, kIosb, kBuffer, 400'000, 0}) == kPendingStatus);
    CHECK(nt("NtReadFile", {h, 0, 0, 0, kIosb + 8, kBuffer, 16, 0}) == 0xC0000011);
    CHECK(word(kIosb) == 0 && word(kIosb + 4) == 300'000 && there());
    CHECK(nt("NtClose", {h}) == 0);
    // A part of one, one opened for waiting, and the console's own pace: read as they are asked for.
    h = start(platform::Settings::FrameRate::Sixty);
    CHECK(nt("NtReadFile", {h, 0, 0, 0, kIosb, kBuffer, 1000, 0}) == 0 && word(kIosb + 4) == 1000);
    CHECK(nt("NtClose", {h}) == 0);
    CHECK(opened("\\Device\\CdRom0\\movie\\one", kReading, 0x60) == 0);
    CHECK(nt("NtReadFile", {word(kHandle), 0, 0, 0, kIosb, kBuffer, 300'000, 0}) == 0);
    CHECK(nt("NtClose", {word(kHandle)}) == 0);
    h = start(platform::Settings::FrameRate::Original);
    CHECK(nt("NtReadFile", {h, 0, 0, 0, kIosb, kBuffer, 300'000, 0}) == 0 && there());
    CHECK(nt("NtClose", {h}) == 0);
#ifdef _WIN32
    // One the disk won't give (its bytes held here): told as read, and blank,
    // which the game leaves out; an error would be its disc-error screen.
    h = start(platform::Settings::FrameRate::Sixty);
    std::memset(g_ram.get() + kBuffer, 0xEE, 300'000);
    const HANDLE hold = CreateFileW((disc / "movie" / "one").c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(hold != INVALID_HANDLE_VALUE && LockFile(hold, 0, 0, 300'000, 0));
    CHECK(nt("NtReadFile", {h, 0, 0, 0, kIosb, kBuffer, 300'000, 0}) == kPendingStatus);
    CHECK(nt("NtClose", {h}) == 0);
    CHECK(word(kIosb) == 0 && word(kIosb + 4) == 300'000);
    CHECK(std::all_of(g_ram.get() + kBuffer, g_ram.get() + kBuffer + 300'000, [](uint8_t b) { return b == 0; }));
    CloseHandle(hold);
#endif
}

// A save the system refuses the new bytes of is, once closed, the old one.
void failed_save(const fs::path& root) {
#ifdef _WIN32
    clear();
    g_next = 0x10000;
    const fs::path save = root / "hdd" / "partition1" / "save.dat";
    write_text(save, "the old save");
    host::register_kernel_io({root / "disc", root / "hdd"});
    CHECK(created("\\Device\\Harddisk0\\Partition1\\save.dat") == 0);
    const uint32_t h = word(kHandle), bytes = put("new", 3);
    CHECK(fs::file_size(save) == 0);  // cut as it was opened
    const HANDLE hold = CreateFileW(save.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(hold != INVALID_HANDLE_VALUE && LockFile(hold, 0, 0, 100, 0));
    CHECK(nt("NtWriteFile", {h, 0, 0, 0, kIosb, bytes, 3, 0}) != 0);
    CloseHandle(hold);
    CHECK(nt("NtClose", {h}) != 0);  // the game is told all the same
    host::finish_file_work();
    CHECK(text_of(save) == "the old save");
    // One written whole is the new one.
    CHECK(created("\\Device\\Harddisk0\\Partition1\\save.dat") == 0);
    CHECK(nt("NtWriteFile", {word(kHandle), 0, 0, 0, kIosb, bytes, 3, 0}) == 0 && nt("NtClose", {word(kHandle)}) == 0);
    host::finish_file_work();
    CHECK(text_of(save) == "new");
#else
    (void)root;  // (no way to make one write fail without a full disk)
#endif
}

void movies() {
    clear();
    constexpr uint32_t name = 0x9000, made = 0xA000, other = 0xB000;
    std::copy_n("lost", 5, g_ram.get() + name);
    set(g_c.esp + 4, name), set(g_c.esp + 8, 0x14);
    set(kMovies + 4, other);
    std::fill_n(g_ram.get() + made, 0x3C, uint8_t(0xCC));
    g_called = [](uint32_t fn, uint32_t size) {
        CHECK(fn == 0xF72D0 && size == 0x3C);
        g_c.eax = made, g_c.ret_to = 0;
    };
    // One that opens is the game's own.
    run(kOpenMovie, [] { CHECK(word(kNoDiscError) == 1); g_c.eax = other; });
    CHECK(g_c.eax == other && word(kNoDiscError) == 0 && word(other + 4) == 0);
    // One that doesn't has ended, with nothing to free, last in the list.
    run(kOpenMovie, [] { g_c.eax = 0; });
    CHECK(g_c.eax == made && g_c.ret_to == 0x1234 && word(kNoDiscError) == 0);
    CHECK(word(made) == other && word(made + 4) == 0 && word(other + 4) == made);
    CHECK(word(made + 8) == 0 && word(made + 0x10) == 0x14 && word(made + 0x18) == 0 && word(made + 0x28) == 1 && word(made + 0x34) == 1 && word(made + 0x38) == 1);
    // As the game shuts down, the screen stays off.
    set(kNoDiscError, 1);
    run(kOpenMovie, [] { g_c.eax = other; });
    CHECK(word(kNoDiscError) == 1);
}

void opening() {
    clear();
    g_s.skip_intro = true;
    const auto pressed = [] {
        run(kStartPressed, [] { g_c.eax = 0; });
        return g_c.eax;
    };
    CHECK(!pressed());  // still being loaded
    set(0x510F5C, 1), set(0x54632C, 3);
    CHECK(!pressed());  // under a screen
    set(0x54632C, 0);
    CHECK(pressed() == 1);
    CHECK(!pressed());  // once a run
}

// The book's three functions with quick_transitions: the game's speed while
// each runs, and that it is as before after.
void book() {
    constexpr uint32_t kScreen = 0x546328, kBook = 0x9000, kSpeed = 0x4312C4, kUnderText = 0x546348;
    const auto value = [](float v) { return std::bit_cast<uint32_t>(v); };
    const auto speed = [&](uint32_t fn) {
        float during = 0;
        run(fn, [&] { during = std::bit_cast<float>(word(kSpeed)); });
        CHECK(word(kSpeed) == value(0.5f));
        return during;
    };
    clear();
    set(kSpeed, value(0.5f)), set(0x5096C0, value(1.0f / 60));
    set(g_c.esp + 4, kScreen), set(kScreen + 0x1034, kBook), set(kScreen + 4, 1), set(kUnderText, 15);
    CHECK(speed(0x12B370) == 0.5f && word(kUnderText) == 15);  // the console's
    g_s.quick_transitions = true;
    // Closing: the count goes with it, its last one left to the game.
    CHECK(speed(0x12B370) == 1.5f && word(kUnderText) == 14);
    for (int k = 0; k < 30; ++k) speed(0x12B370);
    CHECK(word(kUnderText) == 1);
    set(kBook + 0xCC, 1);  // a page is read
    CHECK(speed(0x12B370) == 0.5f);
    set(kBook + 0xCC, 2);  // and goes
    CHECK(speed(0x12B370) == 1.5f);
    set(kBook + 0x10, 1);  // closed: a chapter's title waits for a button
    CHECK(speed(0x12B370) == 0.5f);
    set(kScreen + 4, 2);
    CHECK(speed(0x12B370) == 0.5f);
    set(kScreen + 4, 3);
    CHECK(speed(0x12B370) == 1.5f);
    // A page turned in the menus: only while there is a book that moves.
    g_c.esi = 0xA000;
    CHECK(speed(0x83D90) == 0.5f);
    set(0xA000 + 0x120, kBook);
    CHECK(speed(0x83D90) == 0.5f);
    set(kBook + 0x10, 0);
    CHECK(speed(0x83D90) == 1.5f);
    // The pause menu: not while a choice is awaited.
    for (uint32_t state = 0; state < 10; ++state) {
        set(0x510CF4, state);
        CHECK(speed(0x11CFB0) == (state == 2 || state == 6 || state == 7 || state == 9 ? 1.5f : 0.5f));
    }
    // The speed the game sets meanwhile stays.
    set(0x510CF4, 2);
    run(0x11CFB0, [&] { set(kSpeed, value(1.0f)); });
    CHECK(word(kSpeed) == value(1.0f));
}
}  // namespace

namespace qilin::host {
void call_guest(rt::Context&, uint32_t fn, std::initializer_list<uint32_t> args) { g_called(fn, args.size() ? *args.begin() : 0); }
}  // namespace qilin::host

int main() {
    host::use_test_build_tables();
    g_ram = std::make_unique<uint8_t[]>(kRam);
    g_c.mem = g_ram.get();
    g_c.mem_size = kRam;
    host::D3dConfig config;
    config.settings = &g_s;
    host::register_d3d(config);

    reads();
    movies();
    opening();
    book();
    std::random_device random;
    const fs::path root = fs::temp_directory_path() / strf("qilin_loading_tests-%08x%08x", unsigned(random()), unsigned(random()));
    copies(root);
    movie_reads(root);
    failed_save(root);
    host::finish_file_work();
    std::error_code ec;
    fs::remove_all(root, ec);
    CHECK(!host::loading_begin(g_c, 0x1234) && !host::loading_end(g_c, 0x1234));

    if (failures) std::fprintf(stderr, "%d check(s) failed\n", failures);
    else std::puts("all loading tests passed");
    return failures != 0;
}
