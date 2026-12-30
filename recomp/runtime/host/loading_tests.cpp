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
#include <set>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

#include "clock.hpp"
#include "game_words.hpp"
#include "host.hpp"
#include "kept_files.hpp"
#include "scene_files.hpp"
#include "sched.hpp"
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
    CHECK(frame() >= std::chrono::milliseconds(12));  // (parts_in_a_frame's screen is closed and waits: 2)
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
void copies(const fs::path& root, bool console) {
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
    // At the console's frame rate too: the game keeps nearly every sound back until its copies are whole.
    start(platform::Settings::FrameRate::Original);
    CHECK(!fs::exists(copy) && opened(z + "bundles\\a.bnl") == 0 && read_now(word(kHandle), 64) == "from the disc");
    CHECK(nt("NtClose", {word(kHandle)}) == 0);
    // The console's own way, for --virtual-time (`console`: the clock stays so): the copy stays and is what's read.
    if (!console) return;
    host::clock::use_virtual();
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
    // Two freed by the game while they are read, one of them perhaps not begun
    // (0x1072B0, made-up objects): told as done and closed at once, and nothing
    // is written to their memory any more. One whose memory stays is waited for.
    write_text(disc / "movie" / "three", movie);
    (void)start(platform::Settings::FrameRate::Sixty);
    const uint32_t object = 0x60000, file = 0x60100, to[] = {0x100000, 0x180000, 0x200000};
    uint32_t reading[3];
#ifdef _WIN32
    const HANDLE held = CreateFileW((disc / "movie" / "three").c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(held != INVALID_HANDLE_VALUE && LockFile(held, 0, 0, 300'000, 0));  // (a second until the reader gives up)
#endif
    for (int k = 0; k < 3; ++k) {
        CHECK(opened("\\Device\\CdRom0\\movie\\" + std::string(k ? "one" : "three")) == 0);
        reading[k] = word(kHandle);
        std::memset(g_ram.get() + to[k], 0xEE, 300'000);
        CHECK(nt("NtReadFile", {reading[k], 0, 0, 0, kIosb + 8 * k, to[k], 300'000, 0}) == kPendingStatus);
    }
    const auto from = std::chrono::steady_clock::now();
    std::string left[2];
    for (int k = 0; k < 2; ++k) {
        set(object + 0x2C, file), set(object + 0x34, 0), set(object + 0x38, 0), set(file + 0x110, 1), set(file + 8, reading[k]);
        g_c.eax = object;
        run(0x1072B0, [&] { CHECK(word(kIosb + 8 * k) == 0 && word(kIosb + 8 * k + 4) == 300'000 && nt("NtClose", {reading[k]}) == 0); });
        left[k].assign(reinterpret_cast<const char*>(g_ram.get() + to[k]), 300'000);
    }
#ifdef _WIN32
    CHECK(std::chrono::steady_clock::now() - from < std::chrono::milliseconds(700));
    CHECK(left[0] == std::string(300'000, '\xEE') && left[1] == left[0] && word(kIosb + 16) == kPendingStatus);
    CloseHandle(held);
#else
    (void)from;
#endif
    set(object + 0x38, 1), set(file + 0x110, 1), set(file + 8, reading[2]);
    g_c.eax = object;
    run(0x1072B0, [&] { CHECK(nt("NtClose", {reading[2]}) == 0); });
    CHECK(word(kIosb + 16) == 0 && std::memcmp(g_ram.get() + to[2], movie.data(), movie.size()) == 0);
    host::finish_file_work();
    for (int k = 0; k < 2; ++k) CHECK(std::memcmp(g_ram.get() + to[k], left[k].data(), left[k].size()) == 0);
    // One freed as its bytes come, its status not told yet: told then, however far the reader is.
    h = start(platform::Settings::FrameRate::Sixty);
    std::memset(g_ram.get() + kBuffer, 0xEE, 300'000);
    CHECK(nt("NtReadFile", {h, 0, 0, 0, kIosb, kBuffer, 300'000, 0}) == kPendingStatus);
    for (int k = 0; k < 1'000'000 && !there(); ++k) std::this_thread::yield();
    CHECK(there());
    set(object + 0x38, 0), set(file + 0x110, 1), set(file + 8, h);
    g_c.eax = object;
    run(0x1072B0, [&] { CHECK(word(kIosb) == 0 && word(kIosb + 4) == 300'000 && nt("NtClose", {h}) == 0); });
}

// A sound bank streamed from: pending, then there, in the order asked for; the
// next piece in order given at once; the errors and the end as before.
void streams(const fs::path& root) {
    static constexpr uint32_t kPiece = 0x20000;
    host::sched::register_kernel_sched();  // the waits
    const fs::path disc = root / "disc";
    std::string bank(size_t(kPiece) * 7 + 5000, 0);
    for (size_t k = 0; k < bank.size(); ++k) bank[k] = char(k * 31 + (k >> 9));
    write_text(disc / "xwavebank" / "bank", bank);
    write_text(disc / "movie" / "one", std::string(300'000, 'm'));
    fs::remove(disc / "movie" / "two");
    const auto start = [&](platform::Settings::FrameRate rate, bool know) {
        clear();
        g_next = 0x10000;
        g_s.frame_rate = rate;
        host::register_kernel_io({disc, root / "hdd", false, UINT64_MAX, know});
        for (int k = 0; know && !host::disc_names_known() && k < 5000; ++k) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        CHECK(host::disc_names_known() == know);
        CHECK(opened("\\Device\\CdRom0\\XWaveBank\\BANK") == 0);
        return word(kHandle);
    };
    const uint32_t offset = 0x9040;  // a LARGE_INTEGER
    const auto read = [&](uint32_t h, uint32_t at, uint32_t to, uint32_t iosb, uint32_t n = 0x20000) {  // (kPiece: GCC takes no local name there)
        set(offset, at), set(offset + 4, 0);
        return nt("NtReadFile", {h, 0, 0, 0, iosb, to, n, offset});
    };
    const auto there = [&](uint32_t at, uint32_t to, uint32_t n) { return std::memcmp(g_ram.get() + to, bank.data() + at, n) == 0; };
    const uint32_t one = kBuffer, two = kBuffer + kPiece, iosb2 = kIosb + 8;
    for (const bool know : {false, true}) {
        uint32_t h = start(platform::Settings::FrameRate::Sixty, know);
        // Two at once, as XACT begins a sound: the wait on the file ends when both are there.
        CHECK(read(h, 4096, one, kIosb) == kPendingStatus && read(h, 4096 + kPiece, two, iosb2) == kPendingStatus);
        CHECK(nt("NtWaitForSingleObject", {h, 0, 0}) == 0);
        CHECK(word(kIosb) == 0 && word(kIosb + 4) == kPiece && there(4096, one, kPiece));
        CHECK(word(iosb2) == 0 && word(iosb2 + 4) == kPiece && there(4096 + kPiece, two, kPiece));
        // The next ones are in order: read ahead by now (a busy computer may be late with some).
        bool given = false;
        for (uint32_t k = 2; k < 6; ++k) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50 * k));
            const uint32_t status = read(h, 4096 + k * kPiece, one, kIosb);
            CHECK(status == 0 || status == kPendingStatus);
            given |= status == 0;
            CHECK(nt("NtWaitForSingleObject", {h, 0, 0}) == 0);
            CHECK(word(kIosb) == 0 && word(kIosb + 4) == kPiece && there(4096 + k * kPiece, one, kPiece));
        }
        CHECK(given);
        // Somewhere else, with one in order asked for at once after it: none overtakes another.
        CHECK(read(h, 50'000, one, kIosb) == kPendingStatus && read(h, 4096 + 3 * kPiece, two, iosb2) == kPendingStatus);
        CHECK(nt("NtWaitForSingleObject", {h, 0, 0}) == 0 && there(50'000, one, kPiece) && there(4096 + 3 * kPiece, two, kPiece));
        // The bank's end: the bytes there are, then none. A few bytes are read as they are asked for.
        const uint32_t last = uint32_t(bank.size()) - 5000;
        CHECK(read(h, last, one, kIosb) == kPendingStatus && nt("NtWaitForSingleObject", {h, 0, 0}) == 0);
        CHECK(word(kIosb) == 0 && word(kIosb + 4) == 5000 && there(last, one, 5000));
        CHECK(read(h, uint32_t(bank.size()), one, kIosb) == 0xC0000011);
        CHECK(read(h, 100, one, kIosb, 256) == 0 && there(100, one, 256));
        // Closed while one is under way: it is there first.
        CHECK(read(h, 9000, one, kIosb) == kPendingStatus && nt("NtClose", {h}) == 0);
        CHECK(word(kIosb) == 0 && word(kIosb + 4) == kPiece && there(9000, one, kPiece));
        if (know) {
            // A movie opened without the disk, and its size known; its bytes come when they're read, by either way.
            CHECK(opened("\\Device\\CdRom0\\movie\\ONE") == 0);
            h = word(kHandle);
            CHECK(nt("NtQueryInformationFile", {h, kIosb, one, 24, 5}) == 0 && word(one + 8) == 300'000);
            CHECK(nt("NtReadFile", {h, 0, 0, 0, kIosb, one, 1000, 0}) == 0 && g_ram[one + 999] == 'm');
            CHECK(nt("NtClose", {h}) == 0 && opened("\\Device\\CdRom0\\movie\\one") == 0);
            h = word(kHandle);
            CHECK(nt("NtReadFile", {h, 0, 0, 0, kIosb, one, 300'000, 0}) == kPendingStatus && nt("NtClose", {h}) == 0);
            CHECK(word(kIosb) == 0 && word(kIosb + 4) == 300'000 && g_ram[one + 299'999] == 'm');
            CHECK(opened("\\Device\\CdRom0\\movie\\two") == 0xC0000034 && opened("\\Device\\CdRom0\\nowhere\\two") != 0);
        }
    }
#ifdef _WIN32
    // Bytes the disk won't give: the read has the error, and silence.
    uint32_t h = start(platform::Settings::FrameRate::Sixty, true);
    std::memset(g_ram.get() + one, 0xEE, kPiece);
    const HANDLE hold = CreateFileW((disc / "xwavebank" / "bank").c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(hold != INVALID_HANDLE_VALUE && LockFile(hold, 0, 0, 200'000, 0));
    CHECK(read(h, 0, one, kIosb) == kPendingStatus && nt("NtWaitForSingleObject", {h, 0, 0}) == 0);
    CHECK(word(kIosb) == 0xC0000022 && word(kIosb + 4) == 0 && g_ram[one] == 0 && g_ram[one + kPiece - 1] == 0);
    CloseHandle(hold);
    CHECK(nt("NtClose", {h}) == 0);
#endif
    // A scene's file, by the bundles' own reader: larger pieces ahead, the same
    // bytes to its end, whether the game waits for each read or asks at once.
    for (const bool waits : {true, false}) {
        start(platform::Settings::FrameRate::Sixty, true);
        std::string scene(size_t(kPiece) * 21 + 7000, 0);
        for (size_t k = 0; k < scene.size(); ++k) scene[k] = char(k * 13 + (k >> 11));
        write_text(disc / "bundles" / "scene", scene);
        host::register_kernel_io({disc, root / "hdd", false, UINT64_MAX, false});
        CHECK(opened("\\Device\\CdRom0\\bundles\\scene") == 0);
        const uint32_t file = word(kHandle);
        for (uint32_t at = 0x28; at < scene.size(); at += kPiece) {
            const uint32_t n = std::min<uint32_t>(kPiece, uint32_t(scene.size()) - at);
            std::memset(g_ram.get() + one, 0xEE, kPiece);
            const uint32_t status = read(file, at, one, kIosb);
            CHECK(status == 0 || status == kPendingStatus);
            if (waits) std::this_thread::sleep_for(std::chrono::milliseconds(2));
            CHECK(nt("NtWaitForSingleObject", {file, 0, 0}) == 0);
            CHECK(word(kIosb) == 0 && word(kIosb + 4) == n && std::memcmp(g_ram.get() + one, scene.data() + at, n) == 0);
        }
        // Back to a place given already, and closed with pieces ahead.
        CHECK(read(file, 0x28, one, kIosb) == kPendingStatus && nt("NtClose", {file}) == 0);
        CHECK(word(kIosb) == 0 && std::memcmp(g_ram.get() + one, scene.data() + 0x28, kPiece) == 0);
        // Its reader lets go of it (Windows removes no open file).
        std::error_code ec;
        for (int k = 0; !fs::remove(disc / "bundles" / "scene", ec) && k < 5000; ++k) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        CHECK(!ec && !fs::exists(disc / "bundles" / "scene"));
    }
    // The console's own pace: read as they are asked for.
    const uint32_t slow = start(platform::Settings::FrameRate::Original, true);
    CHECK(read(slow, 4096, one, kIosb) == 0 && there(4096, one, kPiece));
    CHECK(nt("NtClose", {slow}) == 0);
}

// The small files the warm-up keeps, and a disc file opened by its first read.
void kept(const fs::path& root) {
    const fs::path disc = root / "disc";
    const std::string text = "a text of the game's", large(300'000, 'L');
    write_text(disc / "loctext" / "Words", text);
    write_text(disc / "demand" / "small", "small");
    write_text(disc / "demand" / "large", large);
    write_text(disc / "bundles" / "b.bnl", "a bundle");
    const auto start = [&](platform::Settings::FrameRate rate, bool warm) {
        clear();
        g_next = 0x10000;
        g_s.frame_rate = rate;
        host::register_kernel_io({disc, root / "hdd", warm, UINT64_MAX, true});
        for (int k = 0; (!host::disc_names_known() || (warm && host::kept_files::bytes_kept() < text.size() + 5)) && k < 5000; ++k)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
    };
    const std::string d = "\\Device\\CdRom0\\";
    // Read in full, in parts, over and over; then with the disc's own gone.
    start(platform::Settings::FrameRate::Sixty, true);
    CHECK(host::kept_files::bytes_kept() == text.size() + 5);  // not the large one, nor the bundle
    std::this_thread::sleep_for(std::chrono::milliseconds(50));  // (the warm-up's last file closed)
    fs::remove(disc / "loctext" / "Words");
    for (int k = 0; k < 2; ++k) {
        CHECK(opened(d + "loctext\\WORDS") == 0);
        const uint32_t h = word(kHandle);
        CHECK(nt("NtQueryInformationFile", {h, kIosb, kBuffer, 24, 5}) == 0 && word(kBuffer + 8) == text.size());
        CHECK(read_now(h, 4) == text.substr(0, 4) && read_now(h, 12) == text.substr(4, 12) && read_now(h, 100) == text.substr(16));
        CHECK(nt("NtReadFile", {h, 0, 0, 0, kIosb, kBuffer, 4, 0}) == 0xC0000011);
        CHECK(nt("NtClose", {h}) == 0);
    }
    write_text(disc / "loctext" / "Words", text);
    // One of another size isn't it.
    CHECK(host::kept_files::open("demand/small", 5) && !host::kept_files::open("demand/small", 6) && !host::kept_files::open("demand/large", {}));
    // Not kept: opened by its first read, its size known before; one that isn't there is told at once.
    CHECK(opened(d + "demand\\large") == 0);
    const uint32_t h = word(kHandle);
    CHECK(nt("NtQueryInformationFile", {h, kIosb, kBuffer, 24, 5}) == 0 && word(kBuffer + 8) == large.size());
    CHECK(read_now(h, 300'000) == large && nt("NtClose", {h}) == 0);
    CHECK(opened(d + "demand\\none") == 0xC0000034);
    // The console's own pace: from the disc.
    fs::remove(disc / "demand" / "small");
    g_s.frame_rate = platform::Settings::FrameRate::Original;
    CHECK(opened(d + "demand\\small") != 0);
    // The drive gone with the names known: the first read waits for it to be back, those of other files don't.
    write_text(disc / "demand" / "small", "small");
    start(platform::Settings::FrameRate::Sixty, false);
    const auto disc_sectors = [&] {
        CHECK(opened(d, 0x100001, 0x800021) == 0);
        CHECK(nt("NtQueryVolumeInformationFile", {word(kHandle), kIosb, kBuffer, 24, 3}) == 0 && word(kBuffer + 20) == 2048);
        CHECK(nt("NtClose", {word(kHandle)}) == 0);
        return word(kBuffer);
    };
    const uint32_t sectors = disc_sectors();
    start(platform::Settings::FrameRate::Sixty, false);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));  // (its files counted, after its names)
    std::error_code ec;
    fs::rename(disc, root / "away", ec);
    CHECK(!ec);
    for (const char* name : {"demand\\large", "demand\\small", "loctext\\words"}) {
        const auto from = std::chrono::steady_clock::now();
        CHECK(opened(d + name) == 0 && nt("NtReadFile", {word(kHandle), 0, 0, 0, kIosb, kBuffer, 4, 0}) == 0xC0000022);
        CHECK((std::chrono::steady_clock::now() - from > std::chrono::seconds(2)) == (name == std::string_view("demand\\large")));
        CHECK(nt("NtClose", {word(kHandle)}) == 0);
    }
    // Opened for waiting, as a scene's bundles are only to compare their times: nothing is asked of the drive
    // until the read. Nor for the size of its sectors, nor for how much there is on it.
    constexpr uint32_t kWaiting = 0x68;
    CHECK(opened(d + "demand\\large", kReading, kWaiting) == 0);
    const uint32_t waiting = word(kHandle);
    CHECK(nt("NtQueryInformationFile", {waiting, kIosb, kBuffer, 40, 4}) == 0 && word(kBuffer + 20) != 0);
    CHECK(opened(d + "demand\\none", kReading, kWaiting) == 0xC0000034);
    CHECK(sectors > 150 && disc_sectors() == sectors);
    CHECK(nt("NtQueryFullAttributesFile", {named(d + "demand\\none"), kTimes}) == 0xC0000034);
    CHECK(nt("NtQueryFullAttributesFile", {named(d + "none\\none"), kTimes}) == 0xC000003A);
    fs::rename(root / "away", disc, ec);
    CHECK(!ec && read_now(waiting, 300'000) == large && nt("NtClose", {waiting}) == 0);
    CHECK(opened(d + "demand\\small") == 0 && read_now(word(kHandle), 5) == "small" && nt("NtClose", {word(kHandle)}) == 0);
    // Another start has none of them.
    start(platform::Settings::FrameRate::Sixty, false);
    CHECK(host::kept_files::bytes_kept() == 0);
    // No more than kMost in all.
    for (int k = 0; k < 100; ++k) host::kept_files::keep(strf("demand/%d", k), std::string(host::kept_files::kLargest, 'x'));
    CHECK(host::kept_files::bytes_kept() == host::kept_files::kMost);
    host::kept_files::keep("demand/larger", std::string(host::kept_files::kLargest + 1, 'x'));
    CHECK(!host::kept_files::open("demand/larger", {}));
    host::kept_files::clear();
}

// The large files the scenes at hand can need, by tables made as the game's are.
void scenes(const fs::path& root) {
    const fs::path disc = root / "disc";
    CHECK(host::demand_file("aid_model_ghoulies_misc_transitionbook") == "demand/0fad942b");
    CHECK(host::demand_file("aid_texture_ghoulies_transition_chaptertitles_chapter2") == "demand/0c3e5762");
    const auto name = [](uint32_t at, const std::string& text) { std::memcpy(g_ram.get() + at, text.c_str(), text.size() + 1); };
    const auto map = [](int k) { return host::demand_file(strf("aid_model_map%d", k)); };
    const std::string title = host::demand_file("aid_texture_title"), book = host::demand_file("aid_model_ghoulies_misc_transitionbook");
    const auto bundle = [](int k) { return strf("bundles/aid_script/s%d.bnl", k); };
    const std::string large(300'000, 'L');
    for (int k = 0; k < 4; ++k) write_text(disc / fs::path(map(k)), large), write_text(disc / fs::path(bundle(k)), std::string(9000, 'b'));
    write_text(disc / fs::path(title), large), write_text(disc / fs::path(book), large);
    const auto start = [&](platform::Settings::FrameRate rate, bool warm) {
        clear();
        g_next = 0x10000;
        g_s.frame_rate = rate;
        // Four scenes, each with a map of its own; a title before the third.
        for (uint32_t k = 0; k < 4; ++k) {
            name(0x42AC80 + k * 0x90, strf("aid_script_s%u", k));
            set(0x42AC80 + k * 0x90 + 0x80, k == 2 ? 3 : 1), set(0x42AC80 + k * 0x90 + 0x88, k);
            name(0x422078 + k * 0x124 + 0x80, strf("aid_model_map%u", k));
        }
        name(0x43147C + 3 * 0x110, "aid_texture_title");
        set(0x43147C + 0x110 + 0x104, 0xFFFFFFFF), set(0x43147C + 3 * 0x110 + 0x104, 3);
        host::register_kernel_io({disc, root / "hdd", warm, UINT64_MAX, true});
    };
    const auto begin = [&](int k) {
        CHECK(opened("\\Device\\CdRom0\\bundles\\aid_script\\" + strf("s%d.bnl", k)) == 0);
        const uint32_t h = word(kHandle);
        CHECK(nt("NtReadFile", {h, 0, 0, 0, kIosb, kBuffer, 4096, 0}) == kPendingStatus && nt("NtClose", {h}) == 0);
    };
    const auto kept_are = [&](const std::vector<std::string>& files) {
        const uint64_t bytes = files.size() * large.size();
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(4);
        while (host::kept_files::bytes_of_scenes() != bytes && std::chrono::steady_clock::now() < until) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        return host::kept_files::bytes_of_scenes() == bytes && std::ranges::all_of(files, host::kept_files::has);
    };
    start(platform::Settings::FrameRate::Sixty, true);
    CHECK((host::files_of_scene(mem(), bundle(1)) == std::vector<std::string>{map(1), title, map(3)}));
    CHECK((host::files_of_scene(mem(), bundle(3)) == std::vector<std::string>{map(3)}));
    CHECK(host::files_of_scene(mem(), "bundles/aid_script/none.bnl").empty() && host::files_of_scene(mem(), "bundles/common.bnl").empty());
    CHECK(host::files_of_scene({g_ram.get(), 0x42AD00}, bundle(0)).empty());  // no such table
    CHECK(kept_are({book}));
    begin(0);
    CHECK(kept_are({book, map(0)}));
    begin(1);
    CHECK(kept_are({book, map(0), map(1), title, map(3)}));
    // Read with the disc's own gone (on Windows once the reader has closed it).
    std::error_code ec;
    for (int k = 0; !fs::remove(disc / fs::path(map(1)), ec) && k < 5000; ++k) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    CHECK(opened("\\Device\\CdRom0\\" + map(1).replace(6, 1, "\\")) == 0);
    const uint32_t h = word(kHandle);
    CHECK(read_now(h, 300'000) == large);
    // Two scenes on: let go of, but for the one the game still has open.
    begin(2), begin(3);
    CHECK(kept_are({book, map(2), title, map(3)}) && !host::kept_files::has(map(1)));
    CHECK(nt("NtClose", {h}) == 0);
    // Without the warm-up, and at the console's own pace: none.
    start(platform::Settings::FrameRate::Sixty, false);
    begin(0);
    CHECK(kept_are({}));
    start(platform::Settings::FrameRate::Original, true);
    CHECK(kept_are({}));
    // No more than there is room for.
    host::kept_files::want_of_scene({"a", "b", "c", "d", "e"});
    for (const char* one : {"a", "b", "c", "d"}) CHECK(host::kept_files::keep_of_scene(one, std::string(host::kept_files::kLargestOfScene, 'x')));
    CHECK(!host::kept_files::keep_of_scene("e", "x") && host::kept_files::keep_of_scene("f", "x") && !host::kept_files::has("f"));
    host::kept_files::clear();
    CHECK(host::kept_files::bytes_of_scenes() == 0);
}

// The disc's wrong words mended as a file of texts is read (made-up ones here).
void words() {
    using host::game_words::Change;
    const auto le = [](std::string& s, uint32_t v, int bytes) {
        for (int k = 0; k < bytes; ++k) s += char(v >> (8 * k));
    };
    // As the disc's: `tail` is the tables after the texts.
    const auto file = [&](const std::vector<std::u16string>& texts, const std::string& tail) {
        std::string list, letters;
        for (size_t k = 0; k < texts.size(); ++k) {
            le(list, uint32_t(k * 3), 2), le(list, uint32_t(letters.size() / 2), 4);
            for (const char16_t c : texts[k]) le(letters, c, 2);
            le(letters, 0, 2);
        }
        le(list, 0xFFFF, 2), le(list, uint32_t(letters.size() / 2), 4), le(letters, 0, 2);
        const uint32_t tables = uint32_t(0x24 + list.size() + letters.size());
        std::string s = "a name", all;
        s += "LSBL";
        for (const uint32_t v : {0x1Cu, 4u, 0x1Cu, tables, 0u, tables + 2, tables - 0x1C, uint32_t(texts.size())}) le(s, v, 4);
        s += list + letters + tail;
        for (const uint32_t v : {16u, 1u, 2u, 2u, 32u, uint32_t(s.size()), 0u, 0u}) le(all, v, 4);
        return all + s;
    };
    const std::u16string one = u"No, it is not so", two = u"left alone", three = u"a wrod in the midle";
    const Change changes[] = {{host::game_words::known_by(one), 0, 9, u"It is"},
                              {host::game_words::known_by(one), 9, 4, u""},
                              {host::game_words::known_by(three), 0, 0, u"\u00A1"},
                              {host::game_words::known_by(three), 2, 4, u"word"},
                              {host::game_words::known_by(three), 16, 0, u"d"},
                              {host::game_words::known_by(u"another"), 0, 1, u"A"}};
    std::string s = file({one, two, three, one}, "tables");
    CHECK(host::game_words::mend(s, changes) == 3);
    CHECK(s == file({u"It is so", two, u"\u00A1a word in the middle", u"It is so"}, "tables"));
    CHECK(host::game_words::mend(s, changes) == 0);  // (none of them known now)
    // Laid out otherwise, or cut short: as it was.
    const std::string whole = file({one, two}, "tables");
    for (const size_t cut : {size_t(0), size_t(20), size_t(40), size_t(80), whole.size() - 1}) {
        s = whole.substr(0, cut);
        CHECK(host::game_words::mend(s, changes) == 0 && s == whole.substr(0, cut));
    }
    for (size_t at = 0x14; at < 0x5E; ++at) {  // each byte of the header and the list wrong
        s = whole, s[at] = char(s[at] ^ 0x81);
        const size_t size = s.size();
        if (!host::game_words::mend(s, changes)) CHECK(s.size() == size);
    }
    // The table: a text's changes together, one after the other.
    const auto disc = host::game_words::disc_changes();
    std::set<uint64_t> seen;
    for (size_t k = 0; k < disc.size(); ++k) {
        CHECK(disc[k].cut || !disc[k].put.empty());
        if (k && disc[k].text == disc[k - 1].text) CHECK(disc[k].at >= disc[k - 1].at + disc[k - 1].cut);
        else CHECK(seen.insert(disc[k].text).second);
    }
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
    CHECK(text_of(save) == "the old save" && !fs::exists(root / "hdd" / "save-history" / "partition1" / "save.dat" / ".changing"));
    // One written whole is the new one.
    CHECK(created("\\Device\\Harddisk0\\Partition1\\save.dat") == 0);
    CHECK(nt("NtWriteFile", {word(kHandle), 0, 0, 0, kIosb, bytes, 3, 0}) == 0 && nt("NtClose", {word(kHandle)}) == 0);
    host::finish_file_work();
    CHECK(text_of(save) == "new");
    const std::string name = "\\Device\\Harddisk0\\Partition1\\save.dat";
    const fs::path note = root / "hdd" / "save-history" / "partition1" / "save.dat" / ".changing";
    const auto held = [&](DWORD share) {
        const HANDLE by = CreateFileW(save.c_str(), GENERIC_READ, share, nullptr, OPEN_EXISTING, 0, nullptr);
        CHECK(by != INVALID_HANDLE_VALUE && LockFile(by, 0, 0, 100, 0));
        return by;
    };
    constexpr DWORD kReadWrite = FILE_SHARE_READ | FILE_SHARE_WRITE;
    // Written whole and shorter, and not to be read as it is closed: no note of the one before stays.
    const uint32_t longer = put("a longer save", 13);
    CHECK(created(name) == 0 && nt("NtWriteFile", {word(kHandle), 0, 0, 0, kIosb, longer, 13, 0}) == 0 && nt("NtClose", {word(kHandle)}) == 0);
    host::finish_file_work();
    CHECK(created(name) == 0 && nt("NtWriteFile", {word(kHandle), 0, 0, 0, kIosb, bytes, 3, 0}) == 0);
    CHECK(nt("NtFlushBuffersFile", {word(kHandle), kIosb}) == 0);
    HANDLE by = held(kReadWrite);
    CHECK(nt("NtClose", {word(kHandle)}) == 0);
    host::finish_file_work();
    CloseHandle(by);
    CHECK(text_of(save) == "new" && !fs::exists(note));
    // One that can't be put back keeps its note; the next one, written whole and shorter, takes it away.
    CHECK(created(name) == 0 && nt("NtWriteFile", {word(kHandle), 0, 0, 0, kIosb, longer, 13, 0}) == 0 && nt("NtClose", {word(kHandle)}) == 0);
    host::finish_file_work();
    CHECK(created(name) == 0);
    by = held(kReadWrite);
    CHECK(nt("NtWriteFile", {word(kHandle), 0, 0, 0, kIosb, bytes, 3, 0}) != 0 && nt("NtClose", {word(kHandle)}) != 0);
    host::finish_file_work();
    CloseHandle(by);
    CHECK(text_of(save).empty() && fs::exists(note));
    CHECK(created(name) == 0 && nt("NtWriteFile", {word(kHandle), 0, 0, 0, kIosb, bytes, 3, 0}) == 0 && nt("NtClose", {word(kHandle)}) == 0);
    host::finish_file_work();
    CHECK(text_of(save) == "new" && !fs::exists(note));
    // Changed through another handle since: a failed one's close leaves that.
    CHECK(created(name) == 0);
    const uint32_t failing = word(kHandle);
    CHECK(opened(name, 0xC0100000) == 0);
    const uint32_t other = word(kHandle);
    CHECK(nt("NtWriteFile", {other, 0, 0, 0, kIosb, put("2nd", 3), 3, 0}) == 0 && nt("NtFlushBuffersFile", {other, kIosb}) == 0);
    by = held(kReadWrite);
    CHECK(nt("NtWriteFile", {failing, 0, 0, 0, kIosb, bytes, 3, 0}) != 0);
    CloseHandle(by);
    CHECK(nt("NtClose", {other}) == 0 && nt("NtClose", {failing}) != 0);
    host::finish_file_work();
    CHECK(text_of(save) == "2nd" && !fs::exists(note));
#else
    (void)root;  // (no way to make one write fail without a full disk)
#endif
}

// The player's progress the disk doesn't take: the game is told it's written,
// reads it back, and it is on the disk as soon as that lets it.
// `held`: only what a program that holds the file does; else the rest.
void late_save(const fs::path& root, bool held) {
    clear();
    g_next = 0x10000;
    const std::string name = "\\Device\\Harddisk0\\Partition1\\UDATA\\one\\progress.xsv";
    const fs::path hdd = root / "late", folder = hdd / "partition1" / "UDATA" / "one", save = folder / "progress.xsv";
    write_text(save, "the old save");
    host::register_kernel_io({root / "disc", hdd});
    const uint32_t bytes = put("new", 3), again = put("newer", 5);
    const auto saved = [&](uint32_t from, uint32_t n) {
        return created(name) == 0 && nt("NtWriteFile", {word(kHandle), 0, 0, 0, kIosb, from, n, 0}) == 0 && word(kIosb + 4) == n &&
               nt("NtFlushBuffersFile", {word(kHandle), kIosb}) == 0 && nt("NtClose", {word(kHandle)}) == 0;
    };
    const auto written = [&](const std::string& what) {
        for (int k = 0; k < 60 && host::save_waits_for_disk(); ++k) std::this_thread::sleep_for(std::chrono::milliseconds(100));
        return !host::save_waits_for_disk() && text_of(save) == what;
    };
    const auto read_back = [&] {
        CHECK(opened(name) == 0);
        const uint32_t h = word(kHandle);
        const std::string text = read_now(h, 64);
        CHECK(nt("NtClose", {h}) == 0);
        return text;
    };
    if (!held) {
        // Marked read-only: no longer, and saved at once.
        fs::permissions(save, fs::perms::owner_write | fs::perms::group_write | fs::perms::others_write, fs::perm_options::remove);
        CHECK(saved(bytes, 3) && !host::save_waits_for_disk());
        host::finish_file_work();
        CHECK(text_of(save) == "new");
        // Its folder gone, and back (a drive): twice saved meanwhile, the newer kept.
        fs::rename(hdd / "partition1", hdd / "away");
        // (The sector size the game divides by before each save, asked of the save's own folder.)
        CHECK(opened("\\Device\\Harddisk0\\Partition1\\UDATA\\", 0x100001, 0x800021) == 0);
        CHECK(nt("NtQueryVolumeInformationFile", {word(kHandle), kIosb, kBuffer, 24, 3}) == 0 && word(kBuffer + 20) == 512 && nt("NtClose", {word(kHandle)}) == 0);
        CHECK(opened("\\Device\\Harddisk0\\Partition1\\UDATA\\one\\", 0x100001, 0x21) != 0);
        // (It looks for the save's folder before each save; another's isn't there.)
        const auto there = [](const std::string& dir) { return nt("NtQueryFullAttributesFile", {named("\\Device\\Harddisk0\\Partition1\\UDATA\\" + dir), kTimes}); };
        CHECK(there("two") != 0 && there("one") == 0 && word(kTimes + 48) == 0x10);
        CHECK(saved(bytes, 3) && saved(again, 5) && host::save_waits_for_disk() && read_back() == "newer");
        CHECK(!fs::exists(hdd / "partition1"));  // (not made on whatever disk is there now)
        fs::rename(hdd / "away", hdd / "partition1");
        CHECK(written("newer") && read_back() == "newer");
        // A crash while it waits: tried again before the process ends.
        fs::rename(hdd / "partition1", hdd / "away");
        CHECK(saved(bytes, 3) && host::save_waits_for_disk());
        fs::rename(hdd / "away", hdd / "partition1");
        host::settle_file_work();
        CHECK(!host::save_waits_for_disk() && text_of(save) == "new");
        // One never seen in this run isn't taken for a save.
        CHECK(created("\\Device\\Harddisk0\\Partition1\\nowhere\\progress.xsv") != 0);
        return;
    }
#ifdef _WIN32
    CHECK(saved(again, 5));
    host::finish_file_work();
    // Refused at the write, then at the open, by a program that holds it.
    CHECK(created(name) == 0);
    const uint32_t h = word(kHandle);
    HANDLE hold = CreateFileW(save.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(hold != INVALID_HANDLE_VALUE && LockFile(hold, 0, 0, 100, 0));
    CHECK(nt("NtWriteFile", {h, 0, 0, 0, kIosb, bytes, 3, 0}) == 0 && word(kIosb + 4) == 3);
    CloseHandle(hold);
    CHECK(host::save_being_written() && nt("NtClose", {h}) == 0 && written("new"));
    hold = CreateFileW(save.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(hold != INVALID_HANDLE_VALUE && saved(again, 5) && host::save_waits_for_disk() && read_back() == "newer");
    // The run ends meanwhile: the last tries are made, and the old save stays.
    host::finish_file_work();
    CHECK(!host::save_waits_for_disk() && text_of(save) == "new");
    CloseHandle(hold);
    CHECK(!fs::exists(hdd / "save-history" / "partition1" / "UDATA" / "one" / "progress.xsv" / ".changing"));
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

// The part named is run (its real waits for a drive or a held file add up), or all of them.
int main(int argc, char** argv) {
    const std::string part = argc > 1 ? argv[1] : "";
    const bool all = part.empty();
    if (!all && part != "reads" && part != "kept" && part != "saves" && part != "held") {
        std::fprintf(stderr, "no part is called %s\n", part.c_str());
        return 1;
    }
    host::use_test_build_tables();
    g_ram = std::make_unique<uint8_t[]>(kRam);
    g_c.mem = g_ram.get();
    g_c.mem_size = kRam;
    host::D3dConfig config;
    config.settings = &g_s;
    host::register_d3d(config);

    if (all || part == "reads") reads(), movies(), opening(), book();
    std::random_device random;
    const fs::path root = fs::temp_directory_path() / strf("qilin_loading_tests-%08x%08x", unsigned(random()), unsigned(random()));
    if (all || part == "reads") copies(root, false), movie_reads(root), streams(root);
    if (all || part == "kept") kept(root), scenes(root), words();
    if (all || part == "saves") failed_save(root), late_save(root, false), copies(root, true);
    if (all || part == "held") late_save(root, true);
    host::finish_file_work();
    std::error_code ec;
    fs::remove_all(root, ec);
    CHECK(!host::loading_begin(g_c, 0x1234) && !host::loading_end(g_c, 0x1234));

    if (failures) std::fprintf(stderr, "%d check(s) failed\n", failures);
    else std::puts("all loading tests passed");
    return failures != 0;
}
