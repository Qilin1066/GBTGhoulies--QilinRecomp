// The kernel's I/O manager and object namespace, over host directories.
//
// Devices: \Device\CdRom0 is the extracted game disc, or its image played as
// it is (disc_image.hpp), read-only; the hard
// disk's partitions, \Device\Harddisk0\Partition1..6, are directories under
// the runtime's data directory, created when first used. Symbolic links
// (\??\D: and the other drive letters XAPI makes) map names onto those.
// Paths are case-insensitive, as on the Xbox's FATX and the disc's XDVDFS:
// each component is matched exactly first, then case-insensitively.
//
// Every Nt* function here follows the kernel's documented behaviour on the
// guest's own structures (OBJECT_ATTRIBUTES, IO_STATUS_BLOCK, the
// information classes), and I/O completes synchronously, but for movies read
// whole into memory (MovieReader). Anything the game
// asks for that isn't modelled yet stops the runtime with its name.
#include <set>
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cctype>
#include <cerrno>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#include <share.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

#include "clock.hpp"
#include "host.hpp"
#include "disc_image.hpp"
#include "file_io.hpp"
#include "file_store.hpp"
#include "file_worker.hpp"
#include "game_words.hpp"
#include "kept_files.hpp"
#include "mods.hpp"
#include "other_ghouls.hpp"
#include "path.hpp"
#include "saves.hpp"
#include "scene_files.hpp"
#include "sched.hpp"
#include "settings.hpp"
#include "short_memory.hpp"
#include "start_up.hpp"
#include "strf.hpp"
#include "threads.hpp"
#include "trouble.hpp"

namespace qilin::host {
namespace fs = std::filesystem;
bool warm_disc_wanted(const fs::path& relative);
bool warm_disc_wanted_name(const std::string& name);  // the same, of the guest's name for one
namespace {
std::atomic<uint64_t> g_io_ns{0};  // time spent reading the game's files, for the long-frame log
// Time in the file system on the calling thread, for the same: opening,
// writing and closing too (only the reads were counted, and a frame held up
// by an antivirus looking at a file as it was opened read as the game's own
// work). A call within another is part of it.
struct IoTime {
    std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    static inline thread_local int depth = 0;
    IoTime() { ++depth; }
    ~IoTime() {
        if (--depth) return;
        g_io_ns.fetch_add(uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count()),
                          std::memory_order_relaxed);
    }
    double ms() const { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count(); }
    IoTime(const IoTime&) = delete;
    IoTime& operator=(const IoTime&) = delete;
};
std::atomic<int> g_game_reads{0};                                 // reads of the game's in progress
std::atomic<std::chrono::steady_clock::rep> g_last_game_read{0};  // when its last one that waited for the disk ended

// A read of the game's over, `ns` long. The warm-up stands aside for 50 ms
// after one the disk was needed for; one out of the system's memory (or off a
// quick disk) isn't hurt by it. All counted once, and as the game always
// streams some sound, the warm-up stood still for nine of the first ten
// seconds.
void game_read_done(uint64_t ns, uint32_t bytes) {
    if (ns > 100'000 + uint64_t(bytes) * 2) g_last_game_read.store(std::chrono::steady_clock::now().time_since_epoch().count(), std::memory_order_relaxed);
    g_game_reads.fetch_sub(1, std::memory_order_relaxed);
}

// Whether files come as quickly as the host has them. With frame_rate =
// original or virtual time, all is read as the console did.
bool quick_files() {
    const auto* settings = d3d_config().settings;
    return settings && settings->frame_rate != platform::Settings::FrameRate::Original && !clock::is_virtual();
}

// QILIN_DISC_AHEAD=0 (a developer's, to compare): the disc asked and read only
// as the game does, on its own thread (DiscKnown, StreamReader).
bool disc_ahead() {
    static const bool on = [] { const char* v = std::getenv("QILIN_DISC_AHEAD"); return !v || *v != '0'; }();
    return on;
}
// QILIN_SLOW_DISC=READ,ASK,AFTER (a developer's): so many ms more for each read
// of the disc, and for each look at a name on it or opening of a file; from
// AFTER seconds on, so that the start isn't waited for.
struct SlowDisc {
    int read = 0, ask = 0, after = 0;
    std::chrono::steady_clock::time_point from;
};
void as_slow_disc(int SlowDisc::*what) {
    static const SlowDisc slow = [] {
        SlowDisc s;
        if (const char* v = std::getenv("QILIN_SLOW_DISC")) {
            int* const values[] = {&s.read, &s.ask, &s.after};
            for (int* value : values) {
                if (!v) break;
                *value = std::clamp(std::atoi(v), 0, 5000);
                v = std::strchr(v, ',');
                if (v) ++v;
            }
        }
        s.from = std::chrono::steady_clock::now() + std::chrono::seconds(s.after);
        return s;
    }();
    if (slow.*what && std::chrono::steady_clock::now() >= slow.from) std::this_thread::sleep_for(std::chrono::milliseconds(slow.*what));
}

// Whether the disc's own files stand for the game's copies of them on the
// cache partitions (disc_twin): always but with --virtual-time.
bool g_disc_for_copies = false;

// ---------------------------------------------------------------- statuses
constexpr uint32_t kSuccess = 0, kPending = 0x103, kNoMoreFiles = 0x80000006, kBufferOverflow = 0x80000005,
                   kInfoLengthMismatch = 0xC0000004, kInvalidHandle = 0xC0000008, kInvalidParameter = 0xC000000D, kObjectTypeMismatch = 0xC0000024,
                   kNoSuchFile = 0xC000000F, kInvalidDeviceRequest = 0xC0000010, kBufferTooSmall = 0xC0000023, kEndOfFile = 0xC0000011,
                   kAccessDenied = 0xC0000022, kDiskFull = 0xC000007F, kObjectNameInvalid = 0xC0000033, kNameNotFound = 0xC0000034,
                   kNameCollision = 0xC0000035, kPathNotFound = 0xC000003A, kDeletePending = 0xC0000056, kWriteProtected = 0xC00000A2,
                   kFileIsADirectory = 0xC00000BA, kDirectoryNotEmpty = 0xC0000101, kNotADirectory = 0xC0000103;

uint32_t filesystem_status(const std::error_code& ec, uint32_t missing = kPathNotFound) {
    if (ec == std::errc::no_such_file_or_directory) return missing;
    if (ec == std::errc::not_a_directory) return kNotADirectory;
    if (ec == std::errc::directory_not_empty) return kDirectoryNotEmpty;
    // A full disk is the game's "disk full", not "access denied" (XAPI's
    // ERROR_DISK_FULL), which a save screen tells apart.
    if (ec == std::errc::no_space_on_device || ec == std::errc::file_too_large) return kDiskFull;
    return kAccessDenied;
}

rt::Mem mem(const rt::Context& c) { return rt::Mem{c.mem, c.mem_size}; }
uint32_t ld(const rt::Context& c, uint32_t a) { return rt::ld32(mem(c), a, 0); }
void st(const rt::Context& c, uint32_t a, uint32_t v) { rt::st32(mem(c), a, v, 0); }
void st64(const rt::Context& c, uint32_t a, uint64_t v) { rt::st64(mem(c), a, v, 0); }

[[noreturn]] void unmodelled(const char* fn, const std::string& what) {
    static std::string why;
    why = strf("%s: %s isn't modelled yet", fn, what.c_str());
    rt::trap(0, why.c_str());
}

// An ANSI_STRING / OBJECT_STRING: Length, MaximumLength, Buffer.
std::string ansi(const rt::Context& c, uint32_t s) {
    if (!s) return {};
    const uint32_t len = rt::ld16(mem(c), s, 0), buf = ld(c, s + 4);
    std::string out(len, '\0');
    for (uint32_t k = 0; k < len; ++k) out[k] = char(rt::ld8(mem(c), buf + k, 0));
    return out;
}

std::string lower(std::string_view s) {
    std::string out(s);
    for (char& ch : out) ch = char(std::tolower(static_cast<unsigned char>(ch)));
    return out;
}

bool same_host_path(const fs::path& a, const fs::path& b) {
#if defined(_WIN32)
    return a == b || lower(qilin::utf8_path(a)) == lower(qilin::utf8_path(b));
#else
    return a == b;
#endif
}

// ---------------------------------------------------------------- namespace
// The retail hard disk: 8 GB, partitioned by the kernel's fixed table.
// Partition0 is the whole disk; its first 512 KB (sectors 0-0x3FF) are the
// configuration area, which holds the cache partition database (sector 4).
constexpr uint64_t kDiskBytes = 0x1DD156000ull, kConfigArea = 0x80000;
struct PartitionGeometry {
    uint64_t offset, size;
};
constexpr PartitionGeometry kPartitions[7] = {
    {0, kDiskBytes},                 // 0: the whole disk
    {0xABE80000ull, 0x1312D6000ull}, // 1: E:, title and user data
    {0x8CA80000ull, 0x1F400000ull},  // 2: C:, the system
    {0x00080000ull, 0x2EE00000ull},  // 3-5: X:, Y:, Z:, the title caches
    {0x2EE80000ull, 0x2EE00000ull},
    {0x5DC80000ull, 0x2EE00000ull},
    {0x1DD156000ull, 0},             // 6: F:, past the retail disk's end
};

struct Device {
    std::string name;  // lower case, no trailing backslash
    fs::path root;     // a directory; for partition0, the configuration area's file
    bool writable;
    int partition = -1;  // -1: the disc; 0-6: a hard disk partition
    fs::path header;     // partitions 1-6: the FATX volume header the last format wrote
};
std::vector<Device>& devices() {
    static std::vector<Device> d;
    return d;
}
std::set<fs::path>& made_roots() {  // partition folders made this run (resolve)
    static std::set<fs::path> m;
    return m;
}
std::map<std::string, std::string>& links() {  // lower-case link name -> target
    static std::map<std::string, std::string> l;
    return l;
}

// What the game asks of a file by its name: its time, size and kind, 0 and
// false for what can't be told.
struct FileFacts {
    bool exists = false, directory = false;
    uint64_t time = 0, size = 0;
};
FileFacts ask_facts(const fs::path& p);  // of the system
uint64_t host_size(const fs::path& p);
uint64_t tree_bytes(const fs::path& root, uint64_t cluster, bool exact);
constexpr uint64_t kDiscSector = 2048;

// The disc folder's names, with the facts of each, asked of the system once,
// on a thread, as the game starts (know_disc). Opening a file took the game
// five questions to the system, each answered from the disk where the system
// hadn't the answer in memory: two movies cost 65 ms of one frame on a busy
// computer. The disc doesn't change while the game runs (disc_names keeps its
// names too); one that goes away is found out by the open or read that needs
// it. Not for an image, whose names are in memory.
struct DiscKnown {
    struct Entry {
        fs::path host;
        FileFacts facts;
    };
    std::string root;                    // plain()
    std::map<std::string, Entry> names;  // by the name under the root, in lower case, '/' between; "": the root
    std::set<std::string> listed;        // the folders whose every name is here
    mutable std::atomic<uint64_t> bytes{0};  // of all the disc's files (tree_bytes), once they are counted
};
std::atomic<const DiscKnown*> g_disc_known{nullptr};  // never freed: another thread may be reading it
std::atomic<uint32_t> g_disc_registered{0};           // a listing for an earlier disc isn't used
std::string plain(const fs::path& p) {
    std::string s = lower(qilin::utf8_path(p));
#if defined(_WIN32)
    std::ranges::replace(s, '\\', '/');
#endif
    return s;
}
// The entry for a path: null when nothing is known of it, one that doesn't
// exist for a name its folder hasn't.
const DiscKnown::Entry* known(const fs::path& p) {
    const DiscKnown* const disc = g_disc_known.load(std::memory_order_acquire);
    if (!disc) return nullptr;
    std::string whole = plain(p);
    while (whole.ends_with('/')) whole.pop_back();
    if (whole == disc->root) return &disc->names.at("");
    if (whole.size() <= disc->root.size() + 1 || !whole.starts_with(disc->root) || whole[disc->root.size()] != '/') return nullptr;
    const std::string name = whole.substr(disc->root.size() + 1);
    if (const auto it = disc->names.find(name); it != disc->names.end()) return &it->second;
    static const DiscKnown::Entry missing;
    const size_t folder = name.rfind('/');
    return folder != std::string::npos && disc->listed.contains(name.substr(0, folder)) ? &missing : nullptr;
}
void know_disc(const fs::path& root) {
    g_disc_known.store(nullptr);
    const uint32_t registered = ++g_disc_registered;
    if (root.empty() || disc_image::covers(root) || !disc_ahead()) return;
    try { std::thread([root, registered] {
        name_thread("disc's names");
        auto disc = std::make_unique<DiscKnown>();
        disc->root = plain(root);
        while (disc->root.ends_with('/')) disc->root.pop_back();
        std::error_code ec;
        disc->names.emplace("", DiscKnown::Entry{root, ask_facts(root)});
        std::vector<fs::path> folders{root};
        while (!folders.empty()) {
            const fs::path folder = std::move(folders.back());
            folders.pop_back();
            for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
                if (g_disc_registered.load() != registered) return;
                const fs::path& path = it->path();
                as_slow_disc(&SlowDisc::ask);
                const std::string name = plain(path).substr(disc->root.size() + 1);
                const FileFacts facts = ask_facts(path);
                // (Two names that differ by case only: a disc has none, and
                // which of them the game means is the slow way's to say.)
                if (!facts.exists || !disc->names.emplace(name, DiscKnown::Entry{path, facts}).second) return;
                if (disc->names.size() > 20'000) return;  // (a disc has some 350: a folder linked into itself)
                // Only the game's own folders are looked into (warm_disc_wanted).
                if (facts.directory && warm_disc_wanted(path.lexically_relative(root) / "x")) folders.push_back(path), disc->listed.insert(name);
            }
            if (ec) return;  // not all of it: nothing is known
        }
        if (g_disc_registered.load() != registered) return;
        const DiscKnown* const there = disc.release();
        g_disc_known.store(there, std::memory_order_release);
        there->bytes.store(tree_bytes(root, kDiscSector, false), std::memory_order_relaxed);
    }).detach(); } catch (const std::system_error&) {  // no thread to be had: each name is asked for, the slow way
    }
}

// The host path for one component under `dir`: the exact name if it exists,
// else a case-insensitive match, else the name as given (for creating).
fs::path child(const fs::path& dir, const std::string& name) {
    if (disc_image::covers(dir)) return disc_image::child(dir, name);
    fs::path p = dir / name;
#ifdef _WIN32
    // Windows' own lookup ignores case already (NTFS's folders are case-
    // insensitive unless made otherwise), so the name is the same whether it
    // is there or not: asking cost a call to the system for each folder on
    // the way to each file, dozens in a scene's first frame.
    return p;
#else
    if (const auto* entry = known(p)) return entry->facts.exists ? entry->host : p;
    std::error_code ec;
    if (fs::exists(p, ec)) return p;
    const std::string want = lower(name);
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
        if (lower(qilin::utf8_path(it->path().filename())) == want) return it->path();
    return p;
#endif
}

struct Resolved {
    const Device* device = nullptr;
    fs::path host;          // empty for the device itself
    std::string object;     // the full object name, after links
};

// What a path on `d` is, from what is known of the disc if it's there.
fs::file_status look(const Device& d, const fs::path& p, std::error_code& ec) {
    if (!d.writable) {
        if (const auto* entry = known(p)) {
            ec.clear();
            return fs::file_status(!entry->facts.exists     ? fs::file_type::not_found
                                   : entry->facts.directory ? fs::file_type::directory
                                                            : fs::file_type::regular);
        }
        as_slow_disc(&SlowDisc::ask);
    }
    return disc_image::status(p, ec);
}

// The disc names found so far, by the disc's folder: the host path of each.
std::map<fs::path, std::map<std::string, fs::path>>& disc_names() {
    static std::map<fs::path, std::map<std::string, fs::path>> n;
    return n;
}

// A file the game looks for on a read-only device (the disc) that isn't in
// the game folder: said once, since a folder copied without it shows up
// as the game's disc-error screen. The first one says what to do about it.
void note_missing(const Resolved& r) {
    static std::set<std::string> said;
    if (!r.device || r.device->writable) return;
    // The files of \demand, named by a hash, the game looks for by what a
    // scene could have (a door's own camera, say) and does without: no disc
    // has them all. Every room listed some, with the advice to extract the
    // disc again. Said once, unless the folder itself is missing.
    if (const std::string name = lower(r.object); name.find("\\demand\\") != std::string::npos) {
        std::error_code ec;
        if (fs::is_directory(look(*r.device, r.host.parent_path(), ec))) {
            static bool told = false;
            if (!std::exchange(told, true))
                std::printf("qilin_run: %s isn't in the game folder: the game looks for some files its disc may not have "
                            "(said once for that folder)\n", r.object.c_str());
            return;
        }
    }
    if (said.insert(r.object).second)
        std::printf("qilin_run: %s isn't in the game folder%s\n", r.object.c_str(),
                    said.size() == 1 ? " (if the game shows a disc error, extract the whole disc again: every file and folder, "
                                       "not only default.xbe)"
                                     : "");
}

// A path component the host could read as something other than one name
// inside its directory: a host separator ('/' anywhere, "C:" on Windows,
// whose ':' also names an NTFS stream), a NUL the host would end the name
// at, a run of dots ("..." is a name to neither FATX nor the disc, and
// Windows trims trailing dots), or, on Windows, a device name (CON, NUL,
// COM1, ...) that opens the device rather than a file. FATX and the disc's
// file system allow none of these, so the game's own names never are.
bool host_unsafe(std::string_view comp) {
    if (comp.find_first_of(std::string_view("/:\0", 3)) != std::string_view::npos) return true;
    if (comp.find_first_not_of('.') == std::string_view::npos) return comp.size() > 1;  // "." is handled by the caller
#if defined(_WIN32)
    if (comp.ends_with('.') || comp.ends_with(' ')) return true;  // Win32 trims these suffixes.
    std::string stem = lower(comp.substr(0, comp.find('.')));
    while (!stem.empty() && stem.back() == ' ') stem.pop_back();
    if (stem == "con" || stem == "prn" || stem == "aux" || stem == "nul" || stem == "conin$" || stem == "conout$") return true;
    if (stem.size() == 4 && (stem.starts_with("com") || stem.starts_with("lpt")) && stem[3] >= '0' && stem[3] <= '9') return true;
#endif
    return false;
}

// An object name, relative to `root` (an object name too) if it isn't
// absolute, through symbolic links to a device and a host path. A name that
// can't be resolved sets *status: STATUS_OBJECT_PATH_NOT_FOUND for a ".."
// (never above the device's directory) or a name on no device,
// STATUS_OBJECT_NAME_INVALID for a component the host would read as more
// than one name (host_unsafe).
std::optional<Resolved> resolve(std::string name, const std::string& root, uint32_t* status) {
    if (!root.empty() && (name.empty() || name[0] != '\\')) name = root + (root.back() == '\\' ? "" : "\\") + name;
    for (int depth = 0; depth < 8; ++depth) {  // a link may point at another link
        const std::string low = lower(name);
        bool changed = false;
        for (const auto& [link, target] : links())
            if (low.starts_with(link) && (low.size() == link.size() || low[link.size()] == '\\')) {
                name = target + name.substr(link.size());
                changed = true;
                break;
            }
        if (!changed) break;
    }
    const std::string low = lower(name);
    for (const Device& d : devices()) {
        if (!low.starts_with(d.name) || (low.size() > d.name.size() && low[d.name.size()] != '\\')) continue;
        Resolved r{&d, {}, name};
        const std::string rest = name.substr(d.name.size());
        // Partitions are directories made on first use (once a run: a format
        // empties one but keeps it, and each look was several system calls
        // on every file the game opened or asked about).
        std::error_code ec;
        if (d.partition >= 0) {
            const fs::path folder = d.partition > 0 ? d.root : d.root.parent_path();
            if (!made_roots().contains(folder)) {
                fs::create_directories(folder, ec);
                static std::set<fs::path> said;
                if (!ec) {
                    made_roots().insert(folder);
                } else if (said.insert(folder).second) {
                    // Every save and cache the game writes there fails (the
                    // game's own "can't save" or a damaged-disk screen):
                    // said once, with why, for the log.
                    std::fprintf(stderr, "qilin: the hard disk's folder %s can't be made (%s): the game can't save or cache there\n",
                                 log_path(folder).c_str(), ec.message().c_str());
                }
                ec.clear();
            }
        }
        if (rest.empty()) return r;  // the device object itself: no host path
        // A mod's file in place of the disc's (mods.hpp).
        if (!d.writable && mods::active()) {
            std::string own = low.substr(d.name.size());
            own.erase(0, own.find_first_not_of('\\'));
            std::ranges::replace(own, '\\', '/');
            if (auto file = mods::stand_in(own)) {
                r.host = std::move(*file);
                return r;
            }
        }
        // A room of the story with other ghouls (other_ghouls.hpp), where no mod has it.
        if (!d.writable && low.find("\\aid_script\\") != std::string::npos) {
            std::string own = low.substr(d.name.size());
            own.erase(0, own.find_first_not_of('\\'));
            std::ranges::replace(own, '\\', '/');
            if (auto file = other_ghouls::stand_in(own)) {
                r.host = std::move(*file);
                return r;
            }
        }
        // A disc name found before: the disc doesn't change, and each look is
        // a call to the system for every folder in it (off Windows a name in
        // another case reads the whole folder, hundreds of files).
        if (!d.writable)
            if (const auto& names = disc_names()[d.root]; names.contains(low)) {
                r.host = names.at(low);
                return r;
            }
        fs::path p = d.root;         // "\\": the volume's root directory
        size_t at = 0;
        while (at < rest.size()) {
            if (rest[at] == '\\') {
                ++at;
                continue;
            }
            const size_t end = rest.find('\\', at);
            const std::string comp = rest.substr(at, end == std::string::npos ? std::string::npos : end - at);
            if (comp == "..") {  // never leave the device's directory
                *status = kPathNotFound;
                return std::nullopt;
            }
            if (host_unsafe(comp)) {
                *status = kObjectNameInvalid;
                return std::nullopt;
            }
            if (comp != ".") p = child(p, comp);
            at = end == std::string::npos ? rest.size() : end;
        }
        r.host = p;
        if (std::error_code there; !d.writable && fs::exists(look(d, p, there))) disc_names()[d.root][low] = p;
        return r;
    }
    *status = kPathNotFound;
    return std::nullopt;
}

// The game copies files from the disc to its cache partition (Z:), as the
// DVD was slow: at the first start two banks of sound, 128 MB, and at each
// scene the next ones' bundles, texts and pictures. From a PC's disk or a
// phone's storage the copy is no quicker than the file, and making it reads
// and writes 128 KB in every frame; opening one just written took up to 38 ms
// at a scene's change. So a copy asked for is the disc's own file:
// the game compares the two files' times, finds the copy good and makes none.
// With frame_rate = original too: until the first two are whole the game
// refuses nearly every sound but music, which a console did once, at its first
// start with the disc, and the port did for its first half minute.
// `r` a name on a cache partition; null if the disc has no such file.
std::optional<Resolved> disc_twin(const Resolved& r) {
    if (r.device->partition < 3 || r.device->partition > 5 || r.host.empty() || !g_disc_for_copies) return std::nullopt;
    const std::string name = r.object.substr(r.device->name.size());
    if (!warm_disc_wanted_name(name)) return std::nullopt;
    uint32_t status = 0;
    std::error_code ec;
    auto twin = resolve("\\device\\cdrom0" + name, {}, &status);
    if (!twin || !fs::is_regular_file(look(*twin->device, twin->host, ec))) return std::nullopt;
    return twin;
}

// ---------------------------------------------------------------- handles
struct MovieRead;
struct StreamFile;
struct Handle {
    enum class Kind { Device, File, Directory, Link } kind;
    explicit Handle(Kind k) : kind(k) {}
    const Device* device = nullptr;
    fs::path host;
    std::string object;  // object name, for relative opens
    std::unique_ptr<std::fstream> file;
    bool opens_later = false;            // a file known to be on the disc: `file` is opened by what reads it first
    std::shared_ptr<MovieRead> reading;  // MovieReader has the file meanwhile; find() waits for it
    std::shared_ptr<StreamFile> stream;  // a sound bank's or a scene's, once streamed from (StreamReader)
    uint64_t position = 0;
    uint32_t granted_access = 0, mode = 0;
    // A file on a read-only device (the disc): its size, asked of the host
    // at its first read (two calls to the file system for every read before).
    std::optional<uint64_t> fixed_size;
    uint64_t disc_stream_position = 0;
    std::optional<file_io::ArchiveReadAhead> archive_read_ahead;
    bool writable = false, write_attributes = false, delete_on_close = false;
    // delete_requested: the file is delete-pending now (FileDispositionInformation,
    // or a FILE_DELETE_ON_CLOSE handle to it has closed). FILE_DELETE_ON_CLOSE
    // alone does not make it pending while that handle stays open.
    bool delete_requested = false;
    // write_failed: a write or flush failed, and every write, flush and the
    // close after it fail too; history_saved: the file's save history has
    // its copy from before this handle changed it (preserve_save).
    bool write_failed = false, history_saved = false;
    bool had_content = false;  // a save that was there before this handle changed it
    uint64_t change = 0;       // the number of its change to a save (begin_change)
    // A save of the player's progress, made anew: all its bytes so far, and
    // whether they are kept here because the disk doesn't take them (LateSaves).
    std::optional<std::string> whole;
    bool late = false;
    bool formatting = false;  // a raw partition handle that has written a FATX volume header
    std::vector<fs::path> entries;  // directory enumeration, filled on first query
    size_t cursor = 0;
    bool scanned = false, returned = false;  // returned: an entry has matched since the scan began
    std::string mask;
};
std::map<uint32_t, Handle>& handles() {
    static std::map<uint32_t, Handle> h;
    return h;
}
// The disc's files in the order the game opened them this run, for the next
// one's warm-up (warm_disc), kept in the data folder as the run ends.
char g_last_disc_file[96] = "";
std::atomic<size_t> g_opened_now{0};  // its name's hash: the warm-up goes on from there
struct DiscOrder {
    std::vector<std::string> opened;  // disc_name's
    std::set<std::string> seen;
    fs::path file;  // empty: not kept (tests, no warm-up)
};
DiscOrder& disc_order() {
    static DiscOrder o;
    return o;
}
// A disc file's name in the list: under the disc's folder, '/' between, in
// lower case (on Windows its path has the case the game asked in).
// A mod's file has the name of the one it stands in for.
std::string disc_name(const fs::path& host, const fs::path& disc) {
    if (mods::active())
        if (const std::string* own = mods::name_of(host)) return *own;
    if (const std::string* own = other_ghouls::name_of(host)) return *own;
    std::string name = lower(qilin::utf8_path(host.lexically_relative(disc)));
    std::ranges::replace(name, '\\', '/');
    return name;
}
void note_disc_open(const Device& d, const fs::path& host) {
    std::string name = disc_name(host, d.root);
    std::snprintf(g_last_disc_file, sizeof g_last_disc_file, "%s", name.c_str());
    g_opened_now.store(std::hash<std::string>{}(name), std::memory_order_relaxed);
    // (A developer's, and a mod's maker's: each file as the game opens it.)
    static const bool trace = std::getenv("QILIN_TRACE_FILES") != nullptr;
    if (trace) {
        const std::string mod = mods::active() ? mods::whose(name) : std::string();
        std::fprintf(stderr, "qilin: opened %s%s%s\n", name.c_str(), mod.empty() ? "" : ", from the mod ", mod.c_str());
    }
    if (!disc_order().seen.insert(name).second) return;
    note_event("first opened", name);
    disc_order().opened.push_back(std::move(name));
}
std::vector<std::string> read_disc_order(const fs::path& file) {
    std::vector<std::string> names;
    std::string text;
    if (!platform::read_file(file, text)) return names;
    for (size_t at = 0; at < text.size() && names.size() < 20000;) {
        const size_t end = std::min(text.find('\n', at), text.size());
        if (end > at) names.push_back(text.substr(at, end - at));
        at = end + 1;
    }
    return names;
}
// This run's files first, then those of earlier runs it didn't come to.
void keep_disc_order() {
    DiscOrder& o = disc_order();
    if (o.file.empty() || o.opened.empty()) return;
    const std::vector<std::string> before = read_disc_order(o.file);
    std::vector<std::string> names = o.opened;
    for (const std::string& name : before)
        if (!o.seen.contains(name)) names.push_back(name);
    if (names == before) return;
    std::string text;
    for (const std::string& name : names) text += name + "\n";
    platform::atomic_write(o.file, text);
}

void settle(Handle& h);
void end_stream(Handle& h);
uint32_t new_handle(Handle h) {
    uint32_t v = 4;
    while (handles().contains(v)) v += 4;
    handles().emplace(v, std::move(h));
    return v;
}
Handle* find(uint32_t h) {
    auto it = handles().find(h);
    if (it == handles().end()) return nullptr;
    settle(it->second);
    return &it->second;
}

bool delete_pending(const fs::path& path) {
    return std::ranges::any_of(handles(), [&](const auto& item) {
        return item.second.delete_requested && same_host_path(item.second.host, path);
    });
}

// `attempt` made again for up to half a second while something else holds
// the file at `path`: on Windows an antivirus, the search indexer or a sync
// client (saves kept in a synced folder) opens a file just written for a
// moment without sharing it, and the game's save failed over it. `attempt`
// is true once it's done, or failed for a reason waiting won't mend. A file
// that stayed held (or is refused for good) isn't waited for again until
// an attempt at it succeeds, so the game isn't slowed at every try.
template <class Attempt>
void while_held([[maybe_unused]] const fs::path& path, Attempt attempt) {
#if defined(_WIN32)
    static std::mutex mutex;  // (the closer's thread comes here too)
    static std::set<fs::path> given_up;
    for (int tries = 0; !attempt(); ++tries) {
        std::error_code ec;
        const auto held = fs::status(path, ec);
        if (ec || !fs::exists(held) || (held.permissions() & fs::perms::owner_write) == fs::perms::none) return;  // missing or read-only: not held
        {
            const std::lock_guard lock(mutex);
            if (tries == 50) given_up.insert(path);
            if (given_up.contains(path)) return;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    const std::lock_guard lock(mutex);
    if (!given_up.empty()) given_up.erase(path);
#else
    attempt();
#endif
}
bool held_error([[maybe_unused]] const std::error_code& ec) {
#if defined(_WIN32)
    return ec.value() == 5 || ec.value() == 32 || ec.value() == 33;  // access denied, a sharing or a lock violation
#else
    return false;
#endif
}
void rename_held(const fs::path& from, const fs::path& to, std::error_code& ec) {
    while_held(from, [&] {
        fs::rename(from, to, ec);
        return !held_error(ec);
    });
}

// A file the game couldn't open, write or read, with the system's reason,
// said once for each file and act: the game's own message (or a save that
// just isn't there later) gives a player asking for help nothing to pass
// on. By its name on the console's disk, which holds no profile path.
void note_failure(const std::string& object, const char* act, const std::string& why) {
    static std::mutex mu;  // (the warm-up's thread too)
    const std::lock_guard lock(mu);
    static std::set<std::string> said;
    if (said.size() < 200 && said.insert(act + object).second) std::fprintf(stderr, "qilin: %s %s failed: %s\n", act, object.c_str(), why.c_str());
    note_event(act, object + ": " + why);
}
// The same for a change to a save, which the player is told of too.
void note_save_failure(const Device& d, const std::string& object, const char* act, const std::string& why) {
    note_failure(object, act, why);
    if (d.partition == 1) g_notice = Notice::SaveFailed;
}

std::atomic<bool> g_disc_given_up{false};
// The disc folder on a drive that went away while the game ran (a USB drive
// or a card after the computer slept, a network share): `attempt` again
// for up to four seconds, the time such a drive takes to be back. Once
// that has passed in vain the later attempts aren't waited for, until one
// succeeds or the disk opens a file. In the minute after the computer woke,
// half a minute: a network, or a disk that has to start up, takes longer then.
// With the folder there (`gone` false: a damaged
// sector, more likely), for one second, and once for a file: the game asks
// for it again and again. True once `attempt` is.
template <class Attempt>
bool when_disc_is_back(const std::string& object, bool gone, Attempt attempt) {
    if (attempt()) return g_disc_given_up = false, true;
    {
        static std::mutex mu;  // (the movies' reader comes here too)
        static std::set<std::string> tried;
        const std::lock_guard lock(mu);
        if (gone ? g_disc_given_up.load() : !tried.insert(object).second) return false;
    }
    std::fprintf(stderr, "qilin: %s can't be read: waiting for the drive the game is on\n", object.c_str());
    uint32_t sleeps = times_slept(clock::now());
    // (By the host's clock: virtual time stands still while this thread waits, and the wait had no end.)
    const auto patience = [&] { return std::chrono::steady_clock::now() + std::chrono::seconds(!gone ? 1 : woke_lately(clock::now()) ? 30 : 4); };
    auto until = patience();
    for (;;) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        if (!attempt()) {
            if (const uint32_t n = times_slept(clock::now()); std::exchange(sleeps, n) != n) until = patience();  // (it slept while this waited)
            if (std::chrono::steady_clock::now() >= until) break;
            continue;
        }
        std::fprintf(stderr, "qilin: the game's files can be read again\n");
        note_event("the disc folder came back");
        return true;
    }
    if (gone) g_disc_given_up = true;
    std::fprintf(stderr, "qilin: the game's files can't be read (is the drive they are on still connected?)\n");
    note_event("the disc folder can't be read");
    g_notice = Notice::DiscGone;
    return false;
}
bool folder_there(const Device& d) {
    if (disc_image::covers(d.root)) return disc_image::readable();
    std::error_code ec;
    return fs::is_directory(d.root, ec);
}
std::string reason(int error) { return error ? std::generic_category().message(error) : std::string("the system gave no reason"); }

// The file's bytes on the disk itself, not only in the system's cache.
bool sync_file(const fs::path& path) {
#if defined(_WIN32)
    int fd = -1;
    if (_wsopen_s(&fd, path.c_str(), _O_RDWR | _O_BINARY, _SH_DENYNO, 0) != 0) return errno == ENOENT;
    const bool ok = _commit(fd) == 0;
    _close(fd);
    return ok;
#else
    const auto sync = [](const fs::path& p) {
        const int fd = ::open(p.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) return errno == ENOENT;
#if defined(__APPLE__)
        // (fsync alone leaves the bytes in the drive's own cache there.)
        const bool ok = ::fcntl(fd, F_FULLFSYNC) == 0 || ::fsync(fd) == 0;
#else
        const bool ok = ::fsync(fd) == 0;
#endif
        ::close(fd);
        return ok;
    };
    const bool ok = sync(path);
    (void)sync(path.parent_path());  // the file's name in its folder, for a new one
    return ok;
#endif
}

// The notes of changes to saves under way (saves::note_change), by the save's
// folder in the history. On the closer's thread, but for a copy made on the
// game's (preserve_save), when the closer rests.
class SaveNotes {
public:
    // Before a change: `bytes` as they were. A change begun and never finished
    // (a save cut off, and not put back), in this run or an earlier one, keeps
    // the note it has: what is there now is a piece.
    void begin(const fs::path& folder, const std::string& bytes) {
        std::lock_guard lock(mutex_);
        if (changing_.contains(folder)) return;
        if (platform::saves::keep_change(folder, bytes)) {
            changing_.insert(folder);
            return;
        }
        if (bytes.find_first_not_of('\0') == std::string::npos) return;
        if (platform::saves::note_change(folder, bytes, false)) changing_.insert(folder);
    }
    // Closed by the game with these bytes, not yet synced.
    void written(const fs::path& folder, const std::string& bytes) {
        std::lock_guard lock(mutex_);
        changing_.erase(folder);
        // (The one from before must not come back over it.)
        if (bytes.empty() || !platform::saves::note_change(folder, bytes, true)) platform::saves::forget_change(folder);
    }
    void synced(const fs::path& folder) {
        std::lock_guard lock(mutex_);
        if (!changing_.contains(folder)) platform::saves::forget_change(folder);
    }
    void forget(const fs::path& folder) {
        std::lock_guard lock(mutex_);
        changing_.erase(folder);
        platform::saves::forget_change(folder);
    }
    // The change begun came to nothing: `path` is as it was.
    void not_changed(const fs::path& folder, const fs::path& path) {
        std::lock_guard lock(mutex_);
        std::string bytes;
        if (!platform::read_file(path, bytes) || platform::saves::keep_change(folder, bytes)) return;  // (a piece from before is still one)
        changing_.erase(folder);
        platform::saves::forget_change(folder);
    }
    void new_run() {
        std::lock_guard lock(mutex_);
        changing_.clear();
    }
private:
    std::mutex mutex_;
    std::set<fs::path> changing_;
};
SaveNotes& save_notes() {
    static SaveNotes* const s = new SaveNotes;  // (never destroyed: the closer's thread may outlast the statics)
    return *s;
}

// The closer's work asked for and not yet done, for settle_file_work.
std::atomic<int> g_file_work{0};

// Files the game wrote are closed on a thread of their own. On Windows the
// close of a file just written can take a long time: the antivirus scans it
// then, and the game thread stood still meanwhile (0.5 s and 1.7 s
// for the 800 KB cache files the mansion writes; the console's close is immediate). Its
// bytes are flushed to the system first, on the game thread, so a failed
// write is still the close's error and every later open sees them. What
// needs the file closed waits for it (wait_closed): opening the path to
// write or truncate, deleting it, formatting the partition. The rest
// (reading, its size and attributes) works on a file still open here, as a
// host file opened for sharing. A save's copy in the save history
// (preserve_save) is published there too. When nothing else waits, the
// saves closed are synced to the disk: a power cut in the seconds before
// the system writes its cache out left a save the game had said was made
// empty or half old. The game waits for none of that but to delete the file.
class Closer {
public:
    // `history`: the folder of a save that was changed, whose note goes with the sync.
    void close_later(fs::path path, std::unique_ptr<std::fstream> file, bool sync, fs::path history = {}) {
        auto shared = std::shared_ptr<std::fstream>(std::move(file));
        later(path, [this, path, shared, sync, history] {
            shared->close();
            // (Read now, before the game can open it again, which waits for this; the note is written after, which it doesn't wait for.)
            if (!history.empty()) {
                std::string bytes;
                bool read = false;
                while_held(path, [&] { return read = platform::read_file(path, bytes); });
                later(history, [history, read, bytes = std::move(bytes)] {
                    if (read) save_notes().written(history, bytes);
                    else save_notes().forget(history);  // (whole, and the one before must not come back over it)
                });
            }
            if (sync) {
                std::lock_guard lock(mutex_);
                const auto waiting = std::ranges::find_if(syncs_, [&](const Sync& s) { return same_host_path(s.path, path); });
                if (waiting == syncs_.end()) syncs_.push_back({path, history}), ++g_file_work;
                else if (!history.empty()) waiting->history = history;
            }
            if (shared->fail()) std::fprintf(stderr, "qilin: closing %s failed after its bytes were written\n", log_path(path).c_str());
        });
    }
    // `work` on the closer's thread, after what was asked before; `path` is
    // the file it makes or closes, for wait_closed.
    void later(fs::path path, std::function<void()> work) {
        std::lock_guard lock(mutex_);
        if (!thread_.joinable()) thread_ = needed_thread([this] { run(); });
        queue_.emplace_back(std::move(path), std::move(work));
        ++g_file_work;
        wake_.notify_all();
    }
    // Until no close of `path` (empty: of any file, and no sync) is waiting
    // or running. `deleting`: nor a sync of it, which holds it open.
    void wait_closed(const fs::path& path, bool deleting = false) {
        std::unique_lock lock(mutex_);
        done_.wait(lock, [&] {
            if (path.empty()) return queue_.empty() && !working_ && syncs_.empty() && syncing_.empty();
            if (deleting) {
                if (const int dropped = int(std::erase_if(syncs_, [&](const Sync& s) { return same_host_path(s.path, path); }))) {
                    g_file_work -= dropped;
                    done_.notify_all();  // another thread may wait for the last of them
                }
                if (!syncing_.empty() && same_host_path(syncing_, path)) return false;
            }
            if (!closing_.empty() && same_host_path(closing_, path)) return false;
            return std::none_of(queue_.begin(), queue_.end(), [&](const auto& q) { return same_host_path(q.first, path); });
        });
    }
    ~Closer() {
        {
            std::lock_guard lock(mutex_);
            stop_ = true;
            wake_.notify_all();
        }
        if (thread_.joinable()) thread_.join();
    }

private:
    struct Sync {
        fs::path path, history;
    };
    void run() {
        std::unique_lock lock(mutex_);
        for (;;) {
            wake_.wait(lock, [&] { return stop_ || !queue_.empty() || !syncs_.empty(); });
            if (queue_.empty()) {
                if (syncs_.empty()) return;  // stopping, everything closed
                const fs::path history = std::move(syncs_.front().history);
                syncing_ = std::move(syncs_.front().path);
                syncs_.pop_front();
                lock.unlock();
                const bool synced = sync_file(syncing_);
                if (!synced)
                    std::fprintf(stderr, "qilin: %s couldn't be synced to the disk (%s)\n", qilin::utf8_path(syncing_.filename()).c_str(),
                                 reason(errno).c_str());
                lock.lock();
                // (Its next change begun meanwhile: that one's note takes this one's place.)
                if (synced && !history.empty() && std::ranges::none_of(queue_, [&](const auto& q) { return q.first == history; })) {
                    lock.unlock();
                    save_notes().synced(history);
                    lock.lock();
                }
                syncing_.clear();
                --g_file_work;
                done_.notify_all();
                continue;
            }
            auto [path, work] = std::move(queue_.front());
            queue_.pop_front();
            closing_ = path, working_ = true;
            lock.unlock();
            work();
            work = nullptr;
            lock.lock();
            closing_.clear(), working_ = false;
            --g_file_work;
            done_.notify_all();
        }
    }
    std::mutex mutex_;
    std::condition_variable wake_, done_;
    std::deque<std::pair<fs::path, std::function<void()>>> queue_;
    fs::path closing_;      // the file of the work being done, where it has one
    bool working_ = false;
    std::deque<Sync> syncs_;  // saves closed and not yet synced
    fs::path syncing_;
    bool stop_ = false;
    std::thread thread_;
};
Closer& closer() {
    static Closer c;
    return c;
}

// The save history: before a file on partition 1 (E:, the title's saves and
// data) is first changed through a handle (truncated, written, resized or
// deleted), the copy there is kept in save-history/partition1/<its path>/
// beside the partitions, outside the guest's disk: 1.bin the newest, 5.bin
// the oldest. The cache partitions (X:, Y:, Z:) aren't kept. These are
// copies of single files, not of a whole save at once.
//
// On the game thread the save's bytes are read (before the game writes over
// them) and the history's folder made, if it wasn't as the save was (on the
// closer's thread); if either fails, the change is refused
// (STATUS_ACCESS_DENIED) and the save is left as it was. The copy is then
// published on the closer's thread (GBTGhoulies': writing and
// syncing it on the game thread stood it still for 100 to 200 ms at each
// save, longer where the antivirus scans the new file): the new 1.bin is
// written whole and synced in a staging folder first, and only then do the
// older copies move one place down, each rename undone if a later one
// fails, so a failure never loses or reorders the history there was. If
// that publication fails, the save has already changed without its copy:
// that is said on stderr, and until a copy is published again each later
// save's copy is made on the game thread, before its change, which is
// refused if the copy can't be made.
//
// Beside the copies a note is kept while a change is under way (SaveNotes),
// from which the next start puts back a save this run left cut off.
constexpr int kSaveHistory = 5;
constexpr uint64_t kMostWhole = 1u << 20;  // of the player's progress held in memory: it is 1 KB
constexpr uint64_t kTightRoom = 8u << 20;
std::atomic<bool> g_history_failed{false};  // the closer's last publication failed
// Whose newest copy that is: that save's 1.bin is older than what it replaced,
// and isn't put back (put_back_save). Another save's copy says nothing of it.
class StaleHistories {
public:
    void set(const fs::path& folder, bool stale) {
        std::lock_guard lock(mutex_);
        if (stale) folders_.insert(folder);
        else folders_.erase(folder);
    }
    bool has(const fs::path& folder) {
        std::lock_guard lock(mutex_);
        return folders_.contains(folder);
    }
private:
    std::mutex mutex_;
    std::set<fs::path> folders_;
};
StaleHistories& stale_histories() {
    static StaleHistories* const s = new StaleHistories;  // (never destroyed: the closer's thread may outlast the statics)
    return *s;
}

bool publish_copy(const fs::path& folder, const std::string& bytes);

// A staging folder an earlier run left (stopped while publishing, or kept
// after a failed restore): its oldest.bin back as 5.bin if that is missing
// (else it had dropped off the end), its finished incoming.bin published as
// the newest copy, then the folder gone. A copy that can't be read or
// published just now stays for the next time, unless a newer one is there by
// then. Publications run one at a time, so any staging folder seen here is
// an old one.
void recover_history_stages(const fs::path& folder) {
    std::error_code ec;
    std::vector<fs::path> stages;
    for (auto it = fs::directory_iterator(folder, ec); !ec && it != fs::directory_iterator(); it.increment(ec))
        if (it->path().filename().native().starts_with(fs::path(".history-").native()) && it->is_directory(ec)) stages.push_back(it->path());
    std::ranges::sort(stages);  // oldest first: the names hold the clock's ticks
    for (const fs::path& stage : stages) {
        std::error_code step;
        const fs::path last = folder / (std::to_string(kSaveHistory) + ".bin");
        if (fs::is_regular_file(stage / "oldest.bin", step) && !fs::exists(last, step) && !step) rename_held(stage / "oldest.bin", last, step);
        if (step && fs::exists(stage / "oldest.bin", ec)) continue;  // tried again next time
        const fs::path waiting = stage / "incoming.bin", taken = stage / "taken.bin";
        std::error_code there, newest;
        if (fs::is_regular_file(waiting, there)) {
            const auto written = fs::last_write_time(waiting, there), first = fs::last_write_time(folder / "1.bin", newest);
            if (there || newest || first <= written) {
                std::string incoming;
                if (!platform::read_file(waiting, incoming)) continue;
                // (Renamed first: a folder that then can't be removed doesn't bring it in again at every save.)
                rename_held(waiting, taken, there);
                if (there) continue;
                if (!publish_copy(folder, incoming)) {
                    rename_held(taken, waiting, there);
                    continue;
                }
                std::fprintf(stderr, "qilin: the save history's copy left unfinished in %s was published\n", log_path(folder).c_str());
            }
        }
        fs::remove_all(stage, step);  // (still there: left for the player, tried again next time)
    }
}

// `bytes` as the folder's new 1.bin, the older copies one place down. The
// same bytes as 1.bin's already are not published again: a file the game
// writes back unchanged pushed the older, different copies out, five
// synced copies of one content.
bool publish_copy(const fs::path& folder, const std::string& bytes) {
    std::error_code ec;
    std::array<fs::path, kSaveHistory + 1> slots;
    std::array<bool, kSaveHistory + 1> present{}, moved{};
    for (int n = 1; n <= kSaveHistory; ++n) {
        slots[n] = folder / (std::to_string(n) + ".bin");
        const auto entry = fs::symlink_status(slots[n], ec);
        if (ec && ec != std::errc::no_such_file_or_directory) return false;
        present[n] = fs::exists(entry);
        if (present[n] && !fs::is_regular_file(entry)) return false;
    }
    if (present[1] && fs::file_size(slots[1], ec) == bytes.size()) {
        std::string newest;
        if (platform::read_file(slots[1], newest) && newest == bytes) return true;
    }

    static std::atomic<uint64_t> sequence{0};
    const auto ticks = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto stage = folder / (".history-" + std::to_string(ticks) + "-" + std::to_string(sequence++));
    if (!fs::create_directory(stage, ec)) return false;
    const auto incoming = stage / "incoming.bin", oldest = stage / "oldest.bin";
    const auto cleanup = [&] {
        std::error_code ignored;
        fs::remove(incoming, ignored);
        fs::remove(oldest, ignored);
        fs::remove(stage, ignored);
    };
    if (!platform::atomic_write(incoming, bytes)) {
        cleanup();
        return false;
    }

    ec.clear();
    if (present.back()) rename_held(slots.back(), oldest, ec);
    const bool moved_oldest = present.back() && !ec;
    for (int n = kSaveHistory - 1; n >= 1 && !ec; --n) {
        if (!present[n]) continue;
        rename_held(slots[n], slots[n + 1], ec);
        moved[n] = !ec;
    }
    if (!ec) rename_held(incoming, slots[1], ec);
    if (!ec) {
        cleanup();
        return true;
    }

    // Restore the previous numbered history on failure. If the filesystem
    // prevents restoration, retain the staged copies for recovery.
    std::error_code restore_error;
    for (int n = 1; n < kSaveHistory && !restore_error; ++n)
        if (moved[n]) rename_held(slots[n + 1], slots[n], restore_error);
    if (!restore_error && moved_oldest) rename_held(oldest, slots.back(), restore_error);
    if (restore_error)
        std::fprintf(stderr, "qilin: could not restore save history; retained %s for recovery (%s)\n",
                     log_path(stage).c_str(), restore_error.message().c_str());
    else
        cleanup();
    return false;
}

bool publish_history(const fs::path& folder, const std::string& bytes) {
    recover_history_stages(folder);
    return publish_copy(folder, bytes);
}

fs::path history_folder(const Device& device, const fs::path& path) {
    return device.root.parent_path() / "save-history" / "partition1" / path.lexically_relative(device.root);
}
// The save is as it was, whole anew or deleted: nothing for the next start to mend.
void forget_note(const Device& device, const fs::path& path) {
    if (device.partition != 1) return;
    const fs::path folder = history_folder(device, path);
    closer().later(folder, [folder] { save_notes().forget(folder); });
}

bool preserve_save(const Device& device, const fs::path& path, bool deleting = false) {
    if (device.partition != 1) return true;
    const IoTime measured;
    std::error_code ec;
    const bool exists = fs::exists(path, ec);
    if (ec) return false;
    const fs::path folder = history_folder(device, path);
    if (!exists) {
        // A new save: its folder is made now, off this thread, for the first change to it.
        closer().later(folder, [folder] {
            std::error_code made;
            fs::create_directories(folder, made);  // (one that can't be is made, or refused, at that change)
            save_notes().forget(folder);           // (one of the same name, deleted before)
        });
        return true;
    }
    // (Asked first: create_directories tries to make every folder on the way
    // again, 25 ms of the frame a save was opened in.)
    if (!fs::is_directory(folder, ec)) {
        fs::create_directories(folder, ec);
        if (ec) return false;
    }
    std::string bytes;
    bool read = false;
    while_held(path, [&] { return read = platform::read_file(path, bytes); });
    if (!read) return false;
    // On a nearly full disk too: the copy found no room behind a save that
    // was cut and then didn't fit either, and both were lost.
    const fs::space_info space = fs::space(path.parent_path(), ec);
    const bool tight = !ec && space.available < 2 * uint64_t(bytes.size()) + kTightRoom;
    if (g_history_failed.load() || tight) {
        // After a failed publication: this copy before the change, or no change.
        closer().wait_closed({});  // the closer's publications done (one may have failed meanwhile)
        if (!publish_history(folder, bytes)) {
            std::fprintf(stderr, "qilin: the save history's copy of %s couldn't be written; the change to it is refused\n",
                         log_path(path).c_str());
            g_notice = Notice::SaveFailed;
            return false;
        }
        g_history_failed.store(false);
        stale_histories().set(folder, false);
        if (!deleting) save_notes().begin(folder, bytes);
        return true;
    }
    closer().later(folder, [folder, path, deleting, bytes = std::move(bytes)] {
        if (!deleting) save_notes().begin(folder, bytes);
        const bool kept = publish_history(folder, bytes);
        stale_histories().set(folder, !kept);
        if (kept) return;
        g_history_failed.store(true);
        std::fprintf(stderr,
                     "qilin: the save history's copy of %s couldn't be written; the save changed without it "
                     "(later saves keep their copy first, or aren't changed)\n",
                     log_path(path).c_str());
    });
    return true;
}
// Each save's last change, by its path: a save can be open twice, and only the
// handle that began to change it last may put it back.
std::map<std::string, uint64_t>& last_changes() {
    static auto* const m = new std::map<std::string, uint64_t>;
    return *m;
}
std::string change_key(const fs::path& path) { return lower(utf8_path(path)); }
void begin_change(Handle& h) {
    static uint64_t number = 0;
    if (h.device->partition == 1) h.change = last_changes()[change_key(h.host)] = ++number;
}
// Whether another handle still open changes `h`'s save too.
bool changed_by_another(const Handle& h) {
    return std::ranges::any_of(handles(), [&](const auto& item) {
        const Handle& o = item.second;
        return &o != &h && o.change && o.file && same_host_path(o.host, h.host);
    });
}
bool preserve_save(Handle& h, bool deleting = false) {
    if (h.history_saved) return true;
    if (!preserve_save(*h.device, h.host, deleting)) return false;
    std::error_code ec;
    h.had_content = h.device->partition == 1 && fs::file_size(h.host, ec) > 0 && !ec;
    h.history_saved = true;
    if (!deleting) begin_change(h);
    return true;
}

// A save the game couldn't write whole (a full disk, a drive gone for a
// moment), as it's closed: back as it was before, from the copy just kept.
// The game cuts the file as it opens it, so what lay there was neither the
// old save nor the new one. Not where another handle changed the file since:
// what is there now isn't this one's.
void put_back_save(const Handle& h) {
    if (!h.had_content || h.delete_on_close) return;
    if (last_changes()[change_key(h.host)] != h.change) {
        if (!changed_by_another(h)) forget_note(*h.device, h.host);
        return;
    }
    const fs::path folder = history_folder(*h.device, h.host);
    closer().wait_closed(folder);
    std::string bytes;
    if (auto noted = platform::saves::noted_before(folder)) bytes = std::move(*noted);
    else if (stale_histories().has(folder) || !platform::read_file(folder / "1.bin", bytes) || bytes.empty()) return;
    bool back = platform::atomic_write(h.host, bytes);
    if (!back) {  // no room beside what was written of the new one, which is of no use
        std::error_code ec;
        fs::resize_file(h.host, 0, ec);
        back = platform::atomic_write(h.host, bytes);
    }
    if (back) forget_note(*h.device, h.host);  // (else the next start tries)
    std::fprintf(stderr, back ? "qilin: %s is back as it was before the save that failed\n" : "qilin: %s can't be put back; the save history has it\n", h.object.c_str());
    note_event(back ? "a failed save undone" : "a failed save left", h.object);
}

// The player's progress that the disk doesn't take: a file another program
// holds, a full or read-only disk, a drive that is gone. The game must not
// be told: it frees the save's name as the open fails and uses it at the next
// save (0xE9A9A, the pointer it takes for its own is its argument), which then
// went to a name of garbage and soon stopped the game; and after a failed
// write it calls the save damaged and, going on, saves no more until it is
// started again. So the open and the writes succeed, and the bytes are kept
// here and tried again, once a second at first, until they are written or the
// game's next save takes their place.
class LateSaves {
public:
    void keep(const fs::path& file, const std::string& object, std::string bytes) {
        const std::lock_guard writing(writing_);
        std::lock_guard lock(mutex_);
        const auto it = std::ranges::find_if(saves_, [&](const Save& s) { return same_host_path(s.file, file); });
        if (it != saves_.end()) it->bytes = std::move(bytes);
        else saves_.push_back({file, object, std::move(bytes)});
        waiting_ = true;
        if (running_) return;
        if (thread_.joinable()) thread_.join();
        thread_ = needed_thread([this] { run(); });  // (its first step waits for the lock)
        running_ = true;
    }
    std::optional<std::string> bytes(const fs::path& file) {
        std::lock_guard lock(mutex_);
        const auto it = std::ranges::find_if(saves_, [&](const Save& s) { return same_host_path(s.file, file); });
        return it == saves_.end() ? std::nullopt : std::optional(it->bytes);
    }
    // The game writes or deletes the file itself: once no write of it here is under way.
    void drop(const fs::path& file) {
        if (!waiting_) return;
        const std::lock_guard writing(writing_);
        std::lock_guard lock(mutex_);
        std::erase_if(saves_, [&](const Save& s) { return same_host_path(s.file, file); });
        waiting_ = !saves_.empty();
    }
    static bool waiting() { return waiting_; }
    // The process is about to end in a crash: the thread tries at once and
    // goes on trying, as nothing may lock there (settle_file_work).
    static void hurry(bool on) { hurry_ = on; }
    // As the run ends: the last tries, two seconds of them by the clock (a try
    // at a file another program holds takes one itself), and what is lost is said.
    void finish() {
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (waiting_ && !write_all() && std::chrono::steady_clock::now() < until) std::this_thread::sleep_for(std::chrono::milliseconds(250));
        {
            std::lock_guard lock(mutex_);
            for (const Save& s : saves_) std::fprintf(stderr, "qilin: %s couldn't be written to the end: what was played since the save on the disk is lost\n", s.object.c_str());
            saves_.clear();
            waiting_ = false;
            wake_.notify_all();
        }
        if (thread_.joinable()) thread_.join();
    }
    ~LateSaves() { finish(); }

private:
    struct Save {
        fs::path file;
        std::string object, bytes;
    };
    bool write_all() {
        const std::lock_guard writing(writing_);
        std::vector<Save> now;
        {
            std::lock_guard lock(mutex_);
            now = saves_;
        }
        for (const Save& s : now) {
            std::error_code ec;
            // (Its folder isn't made again: where a drive was, that would be another disk.)
            if (!fs::is_directory(s.file.parent_path(), ec)) continue;
            std::string before;
            const bool had = platform::read_file(s.file, before) && !before.empty();
            if (!platform::atomic_write(s.file, s.bytes)) continue;
            std::fprintf(stderr, "qilin: %s is written now\n", s.object.c_str());
            note_event("a save that had to wait written", s.object);
            if (const fs::path folder = history_of(s.file); !folder.empty())
                closer().later(folder, [folder, before = had && before != s.bytes ? before : std::string()] {
                    if (!before.empty()) {
                        std::error_code made;
                        fs::create_directories(folder, made);
                        stale_histories().set(folder, !publish_history(folder, before));
                    }
                    save_notes().forget(folder);
                });
            std::lock_guard lock(mutex_);
            std::erase_if(saves_, [&](const Save& k) { return same_host_path(k.file, s.file); });
            waiting_ = !saves_.empty();
            if (saves_.empty()) g_notice = Notice::SaveWritten;
        }
        return !waiting_;
    }
    static fs::path history_of(const fs::path& file) {
        for (const Device& d : devices())
            if (d.partition == 1 && !file.lexically_relative(d.root).empty()) return history_folder(d, file);
        return {};
    }
    void run() {
        auto pause = std::chrono::milliseconds(1000);
        for (std::unique_lock lock(mutex_);;) {
            // (In short waits, for hurry.)
            const auto until = std::chrono::steady_clock::now() + pause;
            while (!saves_.empty() && std::chrono::steady_clock::now() < until) {
                wake_.wait_for(lock, std::chrono::milliseconds(100));
                if (hurry_) break;
            }
            if (saves_.empty()) {
                running_ = false;
                return;
            }
            lock.unlock();
            write_all();
            lock.lock();
            pause = std::min(pause * 3 / 2, std::chrono::milliseconds(5000));
        }
    }
    std::mutex writing_, mutex_;  // taken in this order
    std::condition_variable wake_;
    std::vector<Save> saves_;
    static inline std::atomic<bool> waiting_{false}, hurry_{false};
    bool running_ = false;
    std::thread thread_;
};
LateSaves& late_saves() {
    closer();  // (made first, so it outlives this)
    static LateSaves s;
    return s;
}
// The file that holds a player's progress, in its save's folder.
bool is_progress(const Device& d, const fs::path& host) { return d.partition == 1 && lower(utf8_path(host.filename())) == "progress.xsv"; }
// Those the game has read or written in this run: known to be saves with
// the drive they were on gone.
std::set<fs::path>& progress_seen() {
    static std::set<fs::path> s;
    return s;
}
// `h`'s bytes so far, and those to come, are kept: the disk didn't take them.
// False for any other file than the player's progress.
bool keep_late(Handle& h) {
    if (!h.whole) return false;
    if (h.file) {
        h.file->close();
        h.file.reset();
        put_back_save(h);  // (what the disk has is a save meanwhile)
    }
    h.late = true, h.write_failed = false;
    g_notice = Notice::SaveWaits;
    return true;
}

// A small disc file the warm-up keeps in memory (kept_files.hpp), or null.
std::unique_ptr<std::fstream> open_kept(const Device& d, const fs::path& host, std::optional<uint64_t> size = {}) {
    return d.writable || !quick_files() || !disc_ahead() ? nullptr : kept_files::open(disc_name(host, d.root), size);
}
// A disc file is open: the drive is there, unless the bytes are in memory, or
// an image's, whose names are: such a file opens with the drive gone.
void note_disc_there(const fs::path& host, const std::fstream& file) {
    if (!kept_files::in_memory(file) && !disc_image::covers(host)) g_disc_given_up = false;
}
// A disc file opened (again) for reading, if it is there with the size it had.
std::unique_ptr<std::fstream> open_disc_file(const fs::path& host, uint64_t size) {
    as_slow_disc(&SlowDisc::ask);
    std::unique_ptr<std::fstream> f = disc_image::open(host);
    if (!f) f = std::make_unique<std::fstream>(host, file_io::open_mode(file_io::WriteAccess::None));
    if (!*f || file_io::stream_size(*f) != size) f.reset();
    if (f) note_disc_there(host, *f);
    return f;
}

// A text file of the disc with the game's plainly wrong words mended
// (game_words.hpp), or null: it has none, or frame_rate = original asked for
// the game as it was when the first one was read (its size mustn't change
// between the game's asking for it and the read). Kept: the game opens each
// file three times, and reads it anew with every scene.
struct MendedWords {
    std::optional<bool> wanted;
    std::map<std::string, std::optional<std::string>> files;  // by disc_name
};
MendedWords& mended() {
    static MendedWords m;
    return m;
}
const std::string* mended_words(const Device& d, const fs::path& host) {
    if (d.writable || (mods::active() && mods::name_of(host))) return nullptr;  // (a mod's stands as it was made)
    MendedWords& m = mended();
    const std::string name = disc_name(host, d.root);
    if (!name.starts_with("loctext/")) return nullptr;
    if (!m.wanted) {
        const auto* settings = d3d_config().settings;  // (a virtual console's copies on Z: stay the disc's own)
        m.wanted = settings && settings->frame_rate != platform::Settings::FrameRate::Original && !clock::is_virtual_console();
    }
    if (!*m.wanted) return nullptr;
    auto it = m.files.find(name);
    if (it == m.files.end()) {
        const uint64_t size = host_size(host);
        if (!size || size > (uint64_t(4) << 20)) return nullptr;
        auto file = open_kept(d, host, size);
        if (!file) file = open_disc_file(host, size);
        std::string bytes(size, '\0');
        if (!file || !file->seekg(0) || !file->read(bytes.data(), std::streamsize(size))) return nullptr;  // (the game's own read says so)
        const bool any = game_words::mend(bytes) != 0;
        it = m.files.emplace(name, any ? std::optional(std::move(bytes)) : std::nullopt).first;
    }
    return it->second ? &*it->second : nullptr;
}

// OBJECT_ATTRIBUTES: RootDirectory, ObjectName, Attributes.
std::optional<Resolved> resolve_attributes(const rt::Context& c, uint32_t oa, uint32_t* status) {
    const uint32_t root = ld(c, oa), name = ld(c, oa + 4);
    std::string base;
    if (root == 0xFFFFFFFDu) {  // ObDosDevicesDirectory(): "D:\\…" names under \\??
        base = "\\??";
    } else if (root) {
        const Handle* h = find(root);
        if (!h) {
            *status = kInvalidHandle;
            return std::nullopt;
        }
        if (h->kind != Handle::Kind::Directory && h->kind != Handle::Kind::Device) {
            *status = kNotADirectory;
            return std::nullopt;
        }
        base = h->object;
    }
    const std::string object = ansi(c, name);
    auto r = resolve(object, base, status);
    // With QILIN_TRACE_HLE set, the trace shows each name and where it went.
    static const bool trace = [] {
        const char* v = std::getenv("QILIN_TRACE_HLE");
        return v && *v && *v != '0';
    }();
    if (trace) std::fprintf(stderr, " [%s%s -> %s]", base.empty() ? "" : (base + " + ").c_str(), object.c_str(),
                            r ? (r->host.empty() ? r->object.c_str() : qilin::utf8_path(r->host).c_str()) : "unresolved");
    return r;
}

// ---------------------------------------------------------------- times and attributes
using FileTime = fs::file_time_type;
using FileTicks = std::chrono::duration<int64_t, std::ratio<1, 10'000'000>>;
constexpr int64_t kFileTimeUnixEpoch = 116444736000000000LL;

uint64_t guest_time(FileTime t) {  // 100 ns since 1601
#ifdef _MSVC_STL_VERSION
    // MSVC's file clock uses the FILETIME epoch and unit.
    const int64_t ticks = t.time_since_epoch().count();
    return ticks > 0 ? uint64_t(ticks) : 0;
#else
    using HostTicks = std::chrono::duration<FileTime::rep, FileTicks::period>;
    const auto sys = FileTime::clock::to_sys(std::chrono::time_point_cast<HostTicks>(t));
    const auto ticks = sys.time_since_epoch().count();
    if (ticks < -kFileTimeUnixEpoch || ticks > std::numeric_limits<int64_t>::max() - kFileTimeUnixEpoch) return 0;
    return uint64_t(ticks + kFileTimeUnixEpoch);
#endif
}

std::optional<FileTime> host_filetime(int64_t stamp) {
#ifdef _MSVC_STL_VERSION
    return FileTime{FileTicks{stamp}};
#else
    const std::chrono::sys_time<FileTicks> sys{FileTicks{stamp - kFileTimeUnixEpoch}};
    const auto t = FileTime::clock::from_sys(sys);
    using NativeTicks = std::chrono::duration<long double, FileTime::period>;
    const NativeTicks native = t.time_since_epoch();
    if (native < NativeTicks{FileTime::duration::min()} || native > NativeTicks{FileTime::duration::max()}) return std::nullopt;
    return std::chrono::time_point_cast<FileTime::duration>(t);
#endif
}
// FileFacts by one question to the system on Windows, where
// a directory_entry keeps the whole answer (four were 80% of a frame of
// 21 ms); elsewhere it asks for the time and the size apart.
FileFacts ask_facts(const fs::path& p) {
    FileFacts f;
    std::error_code ec;
    if (disc_image::covers(p)) {
        const auto status = disc_image::status(p, ec);
        f.exists = fs::exists(status), f.directory = fs::is_directory(status);
        f.time = 126'000'000'000'000'000ull;  // the disc's files carry no times of their own: one day in 2000
        f.size = disc_image::size(p);
        return f;
    }
    const fs::directory_entry entry(p, ec);
    f.exists = entry.exists(ec);
    if (!f.exists) return f;
    f.directory = entry.is_directory(ec);
    const auto time = entry.last_write_time(ec);
    if (!ec) f.time = guest_time(time);
    if (f.directory) return f;
    const auto size = entry.file_size(ec);
    if (!ec) f.size = uint64_t(size);
    return f;
}
FileFacts file_facts(const fs::path& p) {
    const auto* entry = known(p);
    return entry ? entry->facts : ask_facts(p);
}
uint32_t attributes(const FileFacts& f, bool device_writable) {
    if (f.directory) return 0x10;          // FILE_ATTRIBUTE_DIRECTORY
    return device_writable ? 0x80 : 0x01;  // NORMAL, or READONLY on the disc
}
uint64_t host_size(const fs::path& p) { return file_facts(p).size; }
// Measure the open stream so a host rename cannot substitute the size of
// another file. A disc stream retains its initial size across later reads.
uint64_t open_size(Handle& h) {
    if (h.fixed_size) return *h.fixed_size;
    if (h.late) return h.whole->size();
    if (!h.file || h.kind != Handle::Kind::File) return host_size(h.host);
    const auto size = file_io::stream_size(*h.file);
    h.disc_stream_position = std::numeric_limits<uint64_t>::max();
    if (!size) return host_size(h.host);
    if (!h.device->writable) h.fixed_size = *size;
    return *size;
}
// FILE_NETWORK_OPEN_INFORMATION: Creation, LastAccess, LastWrite, Change
// times, AllocationSize, EndOfFile, FileAttributes (56 bytes).
void network_open_info(const rt::Context& c, uint32_t out, const FileFacts& f, bool writable) {
    for (uint32_t k = 0; k < 4; ++k) st64(c, out + 8 * k, f.time);
    st64(c, out + 32, (f.size + 0xFFF) & ~uint64_t(0xFFF));
    st64(c, out + 40, f.size);
    st(c, out + 48, attributes(f, writable));
    st(c, out + 52, 0);
}

void io_status(const rt::Context& c, uint32_t iosb, uint32_t status, uint32_t information) {
    if (!iosb) return;
    st(c, iosb, status);
    st(c, iosb + 4, information);
}

// ---------------------------------------------------------------- NtCreateFile / NtOpenFile
constexpr uint32_t kGenericWrite = 0x40000000, kGenericAll = 0x10000000, kFileReadData = 0x1, kFileWriteAttributes = 0x100,
                   kDelete = 0x10000;
constexpr uint32_t kSupersede = 0, kOpen = 1, kCreate = 2, kOpenIf = 3, kOverwrite = 4, kOverwriteIf = 5;
constexpr uint32_t kDirectoryFile = 0x1, kNonDirectoryFile = 0x40, kDeleteOnClose = 0x1000;

uint32_t file_access(uint32_t access) {
    uint32_t granted = access & 0x0FFFFFFF;
    if (access & 0x80000000) granted |= 0x120089;  // FILE_GENERIC_READ
    if (access & kGenericWrite) granted |= 0x120116;
    if (access & 0x20000000) granted |= 0x1200A0;  // FILE_GENERIC_EXECUTE
    if (access & kGenericAll) granted |= 0x1F01FF;
    return granted;
}

uint32_t create_file(const rt::Context& c, uint32_t phandle, uint32_t access, uint32_t oa, uint32_t iosb,
                     uint32_t disposition, uint32_t options) {
    if (disposition > kOverwriteIf || (options & (kDirectoryFile | kNonDirectoryFile)) == (kDirectoryFile | kNonDirectoryFile))
        return kInvalidParameter;
    if ((options & kDirectoryFile) && disposition != kOpen && disposition != kOpenIf && disposition != kCreate)
        return kInvalidParameter;
    uint32_t status = kSuccess;
    auto r = resolve_attributes(c, oa, &status);
    if (!r) return status;
    const uint32_t granted_access = file_access(access);
    const auto data_access = file_io::write_access(granted_access);
    const bool writable = data_access != file_io::WriteAccess::None;
    // FILE_OPEN_IF can open an existing object without changing the volume.
    const bool want_write = writable || (granted_access & kDelete) != 0 ||
                            (disposition != kOpen && disposition != kOpenIf);
    const bool write_attributes = (granted_access & kFileWriteAttributes) != 0;
    if ((options & kDeleteOnClose) && (!(granted_access & kDelete) || r->host.empty() || r->host == r->device->root))
        return kAccessDenied;
    if (!want_write && !write_attributes && disposition == kOpen && !(options & kDirectoryFile))
        if (auto twin = disc_twin(*r)) r = std::move(twin);
    if (r->host.empty()) {  // the device itself (\Device\CdRom0): raw volume access
        if (want_write && !r->device->writable) return kWriteProtected;
        Handle h{Handle::Kind::Device};
        h.device = r->device;
        h.object = r->object;
        h.writable = want_write;
        h.granted_access = granted_access;
        h.mode = options & 0x3E;
        st(c, phandle, new_handle(std::move(h)));
        io_status(c, iosb, kSuccess, 1);  // FILE_OPENED
        return kSuccess;
    }
    if (delete_pending(r->host)) return kDeletePending;
    if (want_write) closer().wait_closed(r->host);  // a close of it still under way (Closer)
    // A folder of the save partition opened to ask about its volume alone is
    // there with its drive gone too: the game asks for the sector size before
    // each save (0x14C201), and divides by it.
    constexpr uint32_t kForSpace = 0x800000;  // FILE_OPEN_FOR_FREE_SPACE_QUERY
    if (r->device->partition == 1 && disposition == kOpen && !writable && (options & (kForSpace | kDirectoryFile)) == (kForSpace | kDirectoryFile)) {
        Handle h{Handle::Kind::Directory};
        h.granted_access = granted_access;
        h.mode = options & 0x3E;
        h.device = r->device;
        h.host = r->host;
        h.object = r->object;
        h.write_attributes = write_attributes;
        st(c, phandle, new_handle(std::move(h)));
        io_status(c, iosb, kSuccess, 1);
        return kSuccess;
    }
    // The player's progress made anew, whatever the disk says; and read,
    // while what the game wrote last waits for the disk.
    const bool progress = is_progress(*r->device, r->host) && !(options & (kDirectoryFile | kDeleteOnClose));
    const bool remakes = progress && writable && (disposition == kSupersede || disposition == kOverwrite || disposition == kOverwriteIf);
    const auto in_memory = [&](std::string bytes) {
        Handle h{Handle::Kind::File};
        h.granted_access = granted_access;
        h.mode = options & 0x3E;
        h.device = r->device;
        h.host = r->host;
        h.object = r->object;
        h.write_attributes = write_attributes;
        if (remakes) {
            h.writable = h.late = true;
            h.whole.emplace();
            g_notice = Notice::SaveWaits;
        } else {
            h.fixed_size = bytes.size();
            h.file = kept_files::over(std::move(bytes));
        }
        st(c, phandle, new_handle(std::move(h)));
        io_status(c, iosb, kSuccess, remakes ? 3 : 1);
        return kSuccess;
    };
    if (progress && !want_write)
        if (auto kept = late_saves().bytes(r->host)) return in_memory(std::move(*kept));
    if (remakes) late_saves().drop(r->host);
    std::error_code ec;
    // (The disc's own folder, opened to ask for its sectors' size, has none to look for above it.)
    const bool disc_itself = !r->device->writable && r->host == r->device->root;
    const auto parent = look(*r->device, disc_itself ? r->host : r->host.parent_path(), ec);
    if (ec || !fs::exists(parent)) {
        if (!r->device->writable && !folder_there(*r->device)) {
            if (!when_disc_is_back(r->object, true, [&] { return folder_there(*r->device); })) return kPathNotFound;
            return create_file(c, phandle, access, oa, iosb, disposition, options);  // looked for anew, by its case there too
        }
        if (remakes && progress_seen().contains(r->host)) {
            note_save_failure(*r->device, r->object, "opening for writing", "its folder is gone (a drive no longer connected?)");
            return in_memory({});
        }
        note_missing(*r);
        return ec ? filesystem_status(ec) : kPathNotFound;
    }
    if (!fs::is_directory(parent)) return kNotADirectory;
    const auto object = look(*r->device, r->host, ec);
    if (ec && ec != std::errc::no_such_file_or_directory) return filesystem_status(ec, kNameNotFound);
    const bool exists = fs::exists(object), is_dir = fs::is_directory(object);
    if (!r->device->writable && (want_write || (disposition == kOpenIf && !exists))) return kWriteProtected;
    uint32_t info = 1;  // FILE_OPENED
    if (options & kDirectoryFile) {
        if (exists && !is_dir) return kNotADirectory;
        if (!exists) {
            if (disposition != kCreate && disposition != kOpenIf) return kNameNotFound;
            if (!fs::create_directory(r->host, ec)) {
                note_failure(r->object, "making the folder", ec.message());
                return filesystem_status(ec);  // a full disk said as one
            }
            info = 2;  // FILE_CREATED
        } else if (disposition == kCreate) {
            return kNameCollision;
        }
        Handle h{Handle::Kind::Directory};
        h.granted_access = granted_access;
        h.mode = options & 0x3E;
        h.device = r->device;
        h.host = r->host;
        h.object = r->object;
        h.write_attributes = write_attributes;
        h.delete_on_close = (options & kDeleteOnClose) != 0;
        st(c, phandle, new_handle(std::move(h)));
        io_status(c, iosb, kSuccess, info);
        return kSuccess;
    }
    if (is_dir) {
        if (options & kNonDirectoryFile) return kFileIsADirectory;
        if (disposition != kOpen && disposition != kOpenIf) return kFileIsADirectory;
        Handle h{Handle::Kind::Directory};
        h.granted_access = granted_access;
        h.mode = options & 0x3E;
        h.device = r->device;
        h.host = r->host;
        h.object = r->object;
        h.write_attributes = write_attributes;
        h.delete_on_close = (options & kDeleteOnClose) != 0;
        st(c, phandle, new_handle(std::move(h)));
        io_status(c, iosb, kSuccess, 1);
        return kSuccess;
    }
    bool truncate = false;
    switch (disposition) {
        case kOpen: if (!exists) { note_missing(*r); return kNameNotFound; } break;
        case kCreate: if (exists) return kNameCollision; info = 2; truncate = true; break;
        case kOpenIf: if (!exists) { info = 2; truncate = true; } break;
        case kOverwrite: if (!exists) return kNameNotFound; info = 3; truncate = true; break;
        case kOverwriteIf: info = exists ? 3 : 2; truncate = true; break;
        case kSupersede: info = exists ? 0 : 2; truncate = true; break;
        default: return kInvalidParameter;
    }
    auto mode = file_io::open_mode(data_access);
    bool had_content = false;
    if (truncate) {
        if (!preserve_save(*r->device, r->host)) {
            note_save_failure(*r->device, r->object, "keeping the save history's copy of", "the file is left unchanged");
            return remakes ? in_memory({}) : kAccessDenied;
        }
        had_content = exists && r->device->partition == 1 && host_size(r->host) > 0;
        // Open and truncate together. The guest handle's data rights remain
        // limited to its requested access even when the host creates the file.
        mode |= std::ios::out | std::ios::trunc;
    }
    // A save marked read-only (copied from a disc or by some backups) could never be saved again,
    // neither made anew nor opened to write in place.
    if ((truncate ? remakes : want_write && r->device->writable) && exists &&
        (object.permissions() & fs::perms::owner_write) == fs::perms::none) {
        fs::permissions(r->host, fs::perms::owner_write, fs::perm_options::add, ec);
        if (!ec) std::fprintf(stderr, "qilin: %s was marked read-only: it no longer is, so the game can save\n", r->object.c_str());
    }
    std::unique_ptr<std::fstream> f;
    int why = 0;
    // A disc file known to be there, with its size: opened by what reads it
    // first. Movies, sound banks and bundles are read by threads of their own
    // (MovieReader, StreamReader), and the game opens the others twice, to see
    // whether they are there and how large they are, before the time it reads.
    // Bundles too: the frame that asks for a scene opens each of its three or
    // four twice for waiting (FILE_SYNCHRONOUS_IO), as the disc's and as the
    // copy on Z:, only to compare their times.
    const auto* const entry = r->device->writable || disposition != kOpen || !quick_files() ? nullptr : known(r->host);
    const bool opens_later = entry && entry->facts.exists && !entry->facts.directory;
    if (disposition == kOpen && !want_write)
        if (const std::string* words = mended_words(*r->device, r->host)) {
            note_disc_open(*r->device, r->host);
            return in_memory(*words);
        }
    if (!opens_later) while_held(r->host, [&] {
        f = open_kept(*r->device, r->host);
        if (f) return true;
        if (!r->device->writable) as_slow_disc(&SlowDisc::ask);
        errno = 0;
        if (!r->device->writable) f = disc_image::open(r->host);
        if (!f) f = std::make_unique<std::fstream>(r->host, mode);
        why = *f ? 0 : errno;
        return *f || why != EACCES;
    });
    if (!opens_later && !*f) {
        // The drive gone since the names were asked for: as if it were found missing above.
        if (!r->device->writable && !folder_there(*r->device)) {
            if (!when_disc_is_back(r->object, true, [&] { return folder_there(*r->device); })) return kPathNotFound;
            return create_file(c, phandle, access, oa, iosb, disposition, options);
        }
        if (truncate || writable) note_save_failure(*r->device, r->object, "opening for writing", reason(why));
        if (truncate && r->device->partition == 1) {
            const fs::path folder = history_folder(*r->device, r->host);
            closer().later(folder, [folder, path = r->host] { save_notes().not_changed(folder, path); });
        }
        if (remakes) return in_memory({});
        if (!truncate && !writable) note_failure(r->object, "opening", reason(why));
        return why == ENOSPC ? kDiskFull : kAccessDenied;
    }
    Handle h{Handle::Kind::File};
    h.granted_access = granted_access;
    h.mode = options & 0x3E;
    h.device = r->device;
    h.host = r->host;
    h.object = r->object;
    h.file = std::move(f);
    h.opens_later = opens_later;
    if (opens_later) h.fixed_size = entry->facts.size;
    if (!r->device->writable) note_disc_open(*r->device, r->host);
    if (!r->device->writable && h.file) note_disc_there(r->host, *h.file);
    if (truncate && r->device->partition == 1) note_event("writing", r->object);
    if (!r->device->writable) h.archive_read_ahead.emplace();  // tiny reads of the disc's files served from 32 KB windows
    h.history_saved = truncate;  // kept just now, or nothing to keep
    h.had_content = had_content;
    if (truncate) begin_change(h);
    if (remakes) h.whole.emplace();
    if (progress) progress_seen().insert(r->host);
    h.writable = writable;
    h.write_attributes = write_attributes;
    h.delete_on_close = (options & kDeleteOnClose) != 0;
    st(c, phandle, new_handle(std::move(h)));
    io_status(c, iosb, kSuccess, info);
    return kSuccess;
}

// create_file, its time counted, and an open that took long logged as a
// slow read is (the first 100).
uint32_t timed_create_file(const rt::Context& c, uint32_t phandle, uint32_t access, uint32_t oa, uint32_t iosb, uint32_t disposition, uint32_t options) {
    const IoTime measured;
    const uint32_t status = create_file(c, phandle, access, oa, iosb, disposition, options);
    static uint32_t slow = 0;
    if (const double ms = measured.ms(); ms > 20 && slow < 100) {
        ++slow;
        const Handle* h = status == kSuccess ? find(ld(c, phandle)) : nullptr;
        std::fprintf(stderr, "qilin: opening %s took %.1f ms\n", h ? h->object.c_str() : "a file that isn't there", ms);
    }
    return status;
}

// NTSTATUS NtCreateFile(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES, PIO_STATUS_BLOCK,
//     PLARGE_INTEGER AllocationSize, ULONG FileAttributes, ULONG ShareAccess,
//     ULONG CreateDisposition, ULONG CreateOptions) (190)
void nt_create_file(rt::Context& c) {
    const uint32_t status = timed_create_file(c, arg(c, 0), arg(c, 1), arg(c, 2), arg(c, 3), arg(c, 7), arg(c, 8));
    if (status) io_status(c, arg(c, 3), status, 0);
    ret(c, status, 36);
}
// NTSTATUS NtOpenFile(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES, PIO_STATUS_BLOCK,
//     ULONG ShareAccess, ULONG OpenOptions) (202)
void nt_open_file(rt::Context& c) {
    const uint32_t status = timed_create_file(c, arg(c, 0), arg(c, 1), arg(c, 2), arg(c, 3), kOpen, arg(c, 5));
    if (status) io_status(c, arg(c, 3), status, 0);
    ret(c, status, 24);
}

// NTSTATUS NtClose(HANDLE) (187)
void nt_close(rt::Context& c) {
    if (sched::close_handle(arg(c, 0))) return ret(c, kSuccess, 4);  // a kernel object's (sched.cpp)
    auto it = handles().find(arg(c, 0));
    if (it == handles().end()) {
        ret(c, kInvalidHandle, 4);
        return;
    }
    // A write that failed before, or the close's own flush failing, is the
    // close's failure too; a deletion that can't keep the save's history,
    // or can't be done, leaves the file and says so.
    const IoTime measured;
    Handle& h = it->second;
    settle(h);
    end_stream(h);
    uint32_t status = h.write_failed ? kAccessDenied : kSuccess;
    if (h.file) {
        if (!h.write_failed && !h.file->bad()) h.file->clear();  // a read's EOF is no close failure
        if (h.writable && !h.delete_on_close) {
            // Its bytes to the system now, the close itself on the closer's thread.
            if (status == kSuccess && !file_io::flush(*h.file)) status = kAccessDenied;
            if (status != kSuccess && !h.write_failed) note_save_failure(*h.device, h.object, "writing", "its last bytes couldn't be written (a full disk?)");
            if (status != kSuccess && keep_late(h)) status = kSuccess;
            else if (status != kSuccess) h.file->close(), put_back_save(h);
            else {
                // (With another handle still changing it, the note from before stays for that one's close.)
                const bool whole = h.change && !changed_by_another(h);
                closer().close_later(h.host, std::move(h.file), h.device->partition == 1, whole ? history_folder(*h.device, h.host) : fs::path());
            }
        } else {
            h.file->close();
            if (h.device->writable && h.file->fail() && !kept_files::in_memory(*h.file)) status = kAccessDenied;  // (a file in the disc's image has nothing to close)
        }
        h.file.reset();
    }
    if (h.late && !h.delete_on_close) late_saves().keep(h.host, h.object, std::move(*h.whole));
    if (h.delete_on_close && is_progress(*h.device, h.host)) late_saves().drop(h.host);
    if (h.delete_on_close && status == kSuccess) {
        // Other guest handles keep the file alive until the last one closes.
        const auto next = std::ranges::find_if(handles(), [&](const auto& item) {
            return &item.second != &h && !item.second.host.empty() && same_host_path(item.second.host, h.host);
        });
        if (next != handles().end()) {
            next->second.delete_on_close = true;
            next->second.delete_requested = true;
            next->second.history_saved = next->second.history_saved || h.history_saved;
        } else if (h.kind == Handle::Kind::File && !preserve_save(h, true)) {
            status = kAccessDenied;
        } else {
            std::error_code ec;
            closer().wait_closed(h.host, true);  // another handle's close of it
            while_held(h.host, [&] {
                fs::remove(h.host, ec);
                return !held_error(ec);
            });
            if (ec) note_failure(h.object, "deleting", ec.message());
            if (ec) status = filesystem_status(ec, kNameNotFound);
            else if (h.kind == Handle::Kind::File) forget_note(*h.device, h.host);
        }
    }
    handles().erase(it);
    ret(c, status, 4);
}

// A call that itself returns an error (severity 3) has no completion: NT
// queues the APC only for a request that succeeded, warned or went pending.
// ReadFileEx then returns FALSE and its routine never runs; run as well, the
// caller counted the one request twice.
bool failed_at_once(uint32_t status) { return (status >> 30) == 3; }

// ---------------------------------------------------------------- read and write
// Raw sector access to a device handle. Partition0's configuration area is a
// host file, sparse: what was never written reads as zero. The other
// partitions are directories, so their sectors aren't there to read; the one
// raw write modelled is XAPI formatting a cache partition, which writes the
// FATX volume header to sector 0 and then the FAT and the root directory:
// the header empties the directory, as a format empties the volume, and the
// writes after it carry nothing a directory keeps.
void raw_transfer(rt::Context& c, Handle& h, bool write, const char* fn) {
    const uint32_t iosb = arg(c, 4), buf = arg(c, 5), len = arg(c, 6), poff = arg(c, 7);
    const Device& d = *h.device;
    if (!poff) {
        io_status(c, iosb, kInvalidParameter, 0);
        ret(c, kInvalidParameter, 32);
        return;
    }
    const uint64_t off = rt::ld64(mem(c), poff, 0);
    if (uint64_t(buf) + len > c.mem_size) {
        io_status(c, iosb, 0xC0000005, 0);
        ret(c, 0xC0000005, 32);
        return;
    }
    if (off > uint64_t(std::numeric_limits<std::streamoff>::max()) - len) {  // past what the host's streams can seek to
        io_status(c, iosb, kInvalidParameter, 0);
        ret(c, kInvalidParameter, 32);
        return;
    }
    if ((off | len) & 511) {  // sector-aligned, as the disk driver requires
        io_status(c, iosb, kInvalidParameter, 0);
        ret(c, kInvalidParameter, 32);
        return;
    }
    if ((write && !h.writable) || (!write && !(h.granted_access & kFileReadData))) {
        io_status(c, iosb, kAccessDenied, 0);
        ret(c, kAccessDenied, 32);
        return;
    }
    uint8_t* p = c.mem + buf;
    uint32_t status = kSuccess;
    if (d.partition == 0) {
        if (off > kConfigArea || len > kConfigArea - off)  // (off + len could wrap)
            unmodelled(fn, strf("raw access to the whole disk past its configuration area (offset %#llx)", (unsigned long long)off));
        std::error_code ec;
        if (write) {
            if (!fs::exists(d.root, ec)) std::ofstream(d.root, std::ios::binary);
            std::fstream f(d.root, std::ios::binary | std::ios::in | std::ios::out);
            f.seekp(std::streamoff(off));
            f.write(reinterpret_cast<const char*>(p), len);
            f.flush();
            if (!f) status = kAccessDenied;
            f.close();
            if (f.fail()) status = kAccessDenied;
        } else {
            std::memset(p, 0, len);
            std::ifstream f(d.root, std::ios::binary);
            if (f) {
                f.seekg(std::streamoff(off));
                f.read(reinterpret_cast<char*>(p), len);
                if (f.bad() || (f.fail() && !f.eof())) status = kAccessDenied;
            } else if (fs::exists(d.root, ec) || ec) {
                status = kAccessDenied;  // there (or can't tell), but can't be read: not "never written"
            }
        }
    } else if (d.partition > 0 && write) {
        if (off == 0 && len >= 4 && std::memcmp(p, "FATX", 4) == 0) {
            std::error_code ec;
            closer().wait_closed({});  // nothing of the volume still being closed
            for (fs::directory_iterator it(d.root, ec), end; !ec && it != end; it.increment(ec)) fs::remove_all(it->path(), ec);
            // Keep the header (its cluster size is the volume's from now on),
            // only once the format has emptied the partition.
            if (ec || !platform::atomic_write(d.header, {reinterpret_cast<const char*>(p), std::min<uint32_t>(len, 4096)}))
                status = kAccessDenied;
            else
                h.formatting = true;
        } else if (!h.formatting) {
            unmodelled(fn, strf("a raw write to %s that isn't part of a format", d.name.c_str()));
        }
    } else {
        unmodelled(fn, strf("raw reads from %s", d.name.c_str()));
    }
    io_status(c, iosb, status, status == kSuccess ? len : 0);
    ret(c, status, 32);
}

// The KEVENT an I/O's Event handle names, or 0 with the status the kernel
// answers: STATUS_INVALID_HANDLE for no object, STATUS_OBJECT_TYPE_MISMATCH
// for one that isn't an event (a semaphore's count was set to 1 by the
// completion, a timer marked signalled).
uint32_t completion_event(uint32_t handle, uint32_t* status) {
    const uint32_t event = sched::event_object(handle, false);  // set within the call
    if (!event) *status = sched::handle_object(handle, false) ? kObjectTypeMismatch : kInvalidHandle;
    return event;
}

// Movies the game reads whole into memory (0x107030), on a thread of their
// own. A page of the book opens eight at once: 2 MB, 5.5 ms in one frame from
// an SSD, and a seek for each on a hard disk. The read is pending to the
// game, as it was on the console: it looks once a frame (0xE9FB0, the
// status in its OVERLAPPED) and plays a movie once it's there; before it
// frees one it waits for its read, going round and round (0xEA850). A page
// left as soon as it opened thus stood still until the disk had given all
// eight: so a movie being freed is let go of first (drop, loading.cpp).
//
// The bytes are read into the reader's own memory and copied to the game's
// once they are all there, unless the movie was dropped meanwhile: nothing is
// written to what the game has freed. The status, which says they are there,
// is written by a guest thread (sched::run_soon). Whatever else is done with
// the handle, its close above all, waits for the read (settle).
// One the disk won't give is told as read, and is blank: the game would go to
// its disc-error screen for good at a read that failed (0x106FE0), but ends a
// movie it can't make sense of (0x107420), so the movie is left out.
struct MovieRead {
    std::unique_ptr<std::fstream> file;
    fs::path host;
    std::string object;
    const Device* device = nullptr;
    rt::Mem memory{};
    uint32_t to = 0, size = 0, iosb = 0;
    bool read = false, told = false;
    bool copying = false;              // its bytes are on their way to the game's memory
    std::atomic<bool> dropped{false};  // the game frees it: the reader alone has the job, and its file
};
// The reading threads' room for a file: none (false) is as a read that
// failed, where the exception would have ended the run (nothing catches it there).
template <class Bytes>
bool make_room(Bytes& bytes, size_t size) {
    try {
        bytes.resize(size);
        return true;
    } catch (const std::bad_alloc&) {
        return false;
    }
}
class MovieReader;
MovieReader& movie_reader();
void tell_finished_reads();
class MovieReader {
public:
    void start(Handle& h, const rt::Mem& m, uint32_t to, uint32_t size, uint32_t iosb) {
        auto job = std::make_shared<MovieRead>();
        job->file = std::move(h.file);
        job->host = h.host, job->object = h.object, job->device = h.device;
        job->memory = m, job->to = to, job->size = size, job->iosb = iosb;
        rt::st32(m, iosb, kPending, 0);
        rt::st32(m, iosb + 4, 0, 0);
        h.reading = job;
        const std::lock_guard lock(mutex_);
        if (!started_) needed_thread([this] { run(); }).detach(), started_ = true;
        queue_.push_back(std::move(job));
        wake_.notify_one();
    }
    // The read done, its status told, and the file the handle's again.
    void settle(Handle& h) {
        std::unique_lock lock(mutex_);
        read_.wait(lock, [&] { return h.reading->read; });
        tell(*h.reading);
        h.file = std::move(h.reading->file);
        h.disc_stream_position = file_io::kAppendOffset;  // (nowhere: the next read seeks)
        h.reading.reset();
    }
    // The game frees the movie, whose bytes it has not looked at: its read is
    // told as done, and left out, or if it is under way ends for nobody, its
    // file closed by the reader's thread. The handle is without a file then,
    // and its close, the next thing the game does with it, waits for nothing.
    // (A copy under way is waited for: a millisecond at most.)
    void drop(Handle& h) {
        std::unique_lock lock(mutex_);
        read_.wait(lock, [&] { return !h.reading->copying; });
        // Done meanwhile, or as this waited for its copy: after tell_all looked, so its status may not be told, which
        // the game would go round and round for until a guest thread had its turn.
        if (h.reading->read) return tell(*h.reading);
        h.reading->dropped = true;
        std::erase(queue_, h.reading);
        tell(*h.reading);
        h.reading.reset();
        read_.notify_all();  // (wait_all: the queue may be empty now)
    }
    // None under way: the process may end (guest memory goes with it).
    void wait_all() {
        std::unique_lock lock(mutex_);
        read_.wait(lock, [&] { return queue_.empty() && !reading_; });
    }
    void tell_all() {
        const std::lock_guard lock(mutex_);
        for (const auto& job : finished_) tell(*job);
        finished_.clear();
    }

private:
    static void tell(MovieRead& job) {
        if (std::exchange(job.told, true)) return;
        rt::st32(job.memory, job.iosb + 4, job.size, 0);
        rt::st32(job.memory, job.iosb, kSuccess, 0);
    }
    static bool read(MovieRead& job, std::vector<char>& bytes) {
        if (!job.file && !(job.file = open_disc_file(job.host, job.size))) return false;
        as_slow_disc(&SlowDisc::read);
        job.file->clear();
        job.file->seekg(0);
        if (!make_room(bytes, job.size)) return false;
        job.file->read(bytes.data(), job.size);
        return uint64_t(job.file->gcount()) == job.size;
    }
    void run() {
        name_thread("movie reader");
        std::vector<char> bytes;  // one movie's (4.4 MB the largest), kept while others wait
        std::unique_lock lock(mutex_);
        for (;;) {
            if (queue_.empty()) std::vector<char>().swap(bytes);
            wake_.wait(lock, [&] { return !queue_.empty(); });
            const std::shared_ptr<MovieRead> job = std::move(queue_.front());
            queue_.pop_front();
            reading_ = true;
            lock.unlock();
            const auto began = std::chrono::steady_clock::now();
            g_game_reads.fetch_add(1, std::memory_order_relaxed);
            const bool whole = read(*job, bytes) || when_disc_is_back(job->object, !folder_there(*job->device), [&] {
                if (job->dropped) return true;  // nobody waits for it any more
                job->file.reset();
                return read(*job, bytes);
            });
            if (!whole) {
                note_failure(job->object, "reading", "the disk gave an error (is the drive or this copy of the file damaged?)");
            }
            game_read_done(uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - began).count()), job->size);
            lock.lock();
            if (job->dropped) {
                reading_ = false;
                read_.notify_all();
                lock.unlock();
                job->file.reset();
                lock.lock();
                continue;
            }
            job->copying = true;
            lock.unlock();
            if (whole) std::memcpy(job->memory.base + job->to, bytes.data(), job->size);
            else std::memset(job->memory.base + job->to, 0, job->size);
            lock.lock();
            job->copying = false;
            job->read = true;
            reading_ = false;
            finished_.push_back(job);
            read_.notify_all();
            // (The scheduler's lock is taken without this one: tell_all runs under it.)
            lock.unlock();
            sched::run_soon(tell_finished_reads);
            lock.lock();
        }
    }
    std::mutex mutex_;
    std::condition_variable wake_, read_;
    std::deque<std::shared_ptr<MovieRead>> queue_, finished_;
    bool started_ = false, reading_ = false;
};
MovieReader& movie_reader() {
    static MovieReader* r = new MovieReader;  // never destroyed: its thread runs to the process's end
    return *r;
}

// The sound banks, which XACT streams from: 256 KB at a time, a piece of music
// or speech every two seconds or so, by overlapped reads whose status it looks
// at once a frame (0x1BD1B9), as the console's disc drive needed. Read as they
// were asked for, on the game's thread, each was a wait of whatever the disk
// took: 57 to 380 ms beside other programs. Read by a thread of their own, a
// slow one is at most a sound that starts late.
//
// A scene's bundle the same: 128 KB at a time, the next once the last is seen to
// be there (0xE9E60, loading.cpp's read_on), and in play too, where the room
// after this one is read.
//
// The piece after one read in order is read before it is asked for, and then
// given at once, without a wait or a pending read. A piece ahead for each of
// the four places a file was read last (several sounds play from one bank), 4 MB
// in all. Reads are done, and told as done, in the order they were asked for.
//
// Bundles have a reader of their own: with one for both, a scene's file stood
// behind every sound asked for before it, up to seconds on a busy disk. And as
// the game reads a bundle to its end, two pieces of eight reads each are
// read ahead of it (1 MB, so 4 MB more at most): one wait on the disk for eight.
//
// The same as with movies: the status is written by a guest thread, whatever
// waits for the file waits for its reads (wait_for_file, its close), and
// where the disk gives nothing the read has the error, and silence.
struct StreamFile {
    fs::path host;
    std::string object;
    const Device* device = nullptr;
    uint64_t size = 0;
    bool bundle = false;                 // not a sound bank
    std::unique_ptr<std::fstream> file;  // the reader's thread's alone
    int untold = 0;                      // the game's reads whose status isn't written yet
    bool closed = false;
    struct Piece {
        uint64_t at = 0;
        uint32_t size = 0;
        bool reading = false, ready = false;
        std::vector<char> data;
        bool holds(uint64_t from, uint32_t n) const { return ready && from >= at && from + n <= at + size; }
    };
    std::deque<std::shared_ptr<Piece>> ahead;  // the oldest first
    std::array<uint64_t, 4> ends{};            // where the last reads ended, the oldest first; 0: none
};
class StreamReader {
public:
    explicit StreamReader(bool bundles) : bundles_(bundles) {}
    static constexpr uint32_t kLeast = 512;  // (a sound's last piece may be one sector; a header's reader waits for it: wait_for_file)
    // True: the bytes are there. False: they will be, and the status is pending.
    bool read(Handle& h, uint64_t size, const rt::Mem& m, uint32_t to, uint64_t at, uint32_t n, uint32_t iosb) {
        const std::lock_guard lock(mutex_);
        if (!h.stream) {
            h.stream = std::make_shared<StreamFile>();
            h.stream->host = h.host, h.stream->object = h.object, h.stream->device = h.device, h.stream->size = size;
            h.stream->bundle = bundles_;
        }
        StreamFile& f = *h.stream;
        const auto end = std::ranges::find(f.ends, at);
        const bool in_order = at && end != f.ends.end();
        std::rotate(in_order ? end : f.ends.begin(), (in_order ? end : f.ends.begin()) + 1, f.ends.end());
        f.ends.back() = at + n;
        const bool there = !f.untold && take(f, at, n, reinterpret_cast<char*>(m.base + to));
        if (!there) {
            // A piece the thread hasn't come to: this read is it. (A bundle's
            // is larger, and read whole before the read that wants it: run.)
            for (size_t k = bundles_ ? 0 : f.ahead.size(); k-- > 0;)
                if (const auto& p = *f.ahead[k]; !p.reading && at >= p.at && at < p.at + p.size) drop(f, k);
            auto job = std::make_shared<Job>();
            job->of = h.stream, job->memory = m, job->to = to, job->at = at, job->size = n, job->iosb = iosb;
            rt::st32(m, iosb, kPending, 0);
            rt::st32(m, iosb + 4, 0, 0);
            ++f.untold;
            jobs_.push_back(std::move(job));
        }
        if (in_order && !bundles_) {
            read_ahead(h.stream, at + n, n);
        } else if (in_order) {
            uint64_t next = at + n;
            for (int k = 0; k < 2; ++k) next = read_ahead(h.stream, next, std::min(n, kLargest / 8) * 8);
        }
        if (!started_) needed_thread([this] { run(); }).detach(), started_ = true;
        wake_.notify_one();
        return there;
    }
    // The file's reads done and told. `block` false: whether they are.
    bool wait(StreamFile& f, bool block) {
        std::unique_lock lock(mutex_);
        const auto done = [&] { return std::ranges::none_of(jobs_, [&](const auto& j) { return j->of.get() == &f; }) && !(now_ && now_->of.get() == &f); };
        if (block) done_.wait(lock, done);
        else if (!done()) return false;
        for (const auto& job : finished_)
            if (job->of.get() == &f) tell(*job);
        return true;
    }
    // Its handle is closed: nothing more is read ahead, and the thread closes the file.
    void close(std::shared_ptr<StreamFile> f) {
        wait(*f, true);
        const std::lock_guard lock(mutex_);
        f->closed = true;
        while (!f->ahead.empty()) drop(*f);
        closing_.push_back(std::move(f));
        wake_.notify_one();
    }
    void wait_all() {
        std::unique_lock lock(mutex_);
        done_.wait(lock, [&] { return jobs_.empty() && !now_; });
    }
    void tell_all() {
        const std::lock_guard lock(mutex_);
        for (const auto& job : finished_) tell(*job);
        finished_.clear();
    }

private:
    static constexpr size_t kPieces = 4, kMostAhead = size_t(4) << 20;
    static constexpr uint32_t kLargest = 1u << 20;
    struct Job {
        std::shared_ptr<StreamFile> of;
        rt::Mem memory{};
        uint32_t to = 0, size = 0, iosb = 0, status = kSuccess;
        uint64_t at = 0;
        bool told = false;
    };
    static void tell(Job& job) {
        if (std::exchange(job.told, true)) return;
        --job.of->untold;
        rt::st32(job.memory, job.iosb + 4, job.status == kSuccess ? job.size : 0, 0);
        rt::st32(job.memory, job.iosb, job.status, 0);
    }
    // (The rest under the lock.)
    void drop(StreamFile& f, size_t which = 0) {
        ahead_bytes_ -= f.ahead[which]->size;
        f.ahead.erase(f.ahead.begin() + std::ptrdiff_t(which));
    }
    // Those bytes out of a piece read ahead, which is done with once its end is given.
    bool take(StreamFile& f, uint64_t at, uint32_t n, char* to) {
        for (size_t k = 0; k < f.ahead.size(); ++k) {
            const StreamFile::Piece& p = *f.ahead[k];
            if (!p.holds(at, n)) continue;
            std::memcpy(to, p.data.data() + size_t(at - p.at), n);
            if (at + n == p.at + p.size) drop(f, k);
            return true;
        }
        return false;
    }
    // Where the piece from `at` on ends, asked for now if it wasn't yet.
    uint64_t read_ahead(const std::shared_ptr<StreamFile>& f, uint64_t at, uint32_t n) {
        if (at >= f->size) return at;
        for (const auto& p : f->ahead)
            if (at >= p->at && at < p->at + p->size) return p->at + p->size;
        n = uint32_t(std::min<uint64_t>(std::min(n, kLargest), f->size - at));
        while (f->ahead.size() >= kPieces) drop(*f);
        if (ahead_bytes_ + n > kMostAhead) return at;
        auto piece = std::make_shared<StreamFile::Piece>();
        piece->at = at, piece->size = n;
        ahead_bytes_ += n;
        f->ahead.push_back(piece);
        wanted_.emplace_back(f, std::move(piece));
        return at + n;
    }
    static bool read_file(StreamFile& f, uint64_t at, char* to, uint32_t n) {
        if (!f.file && !(f.file = open_disc_file(f.host, f.size))) return false;
        as_slow_disc(&SlowDisc::read);
        f.file->clear();
        f.file->seekg(std::streamoff(at));
        f.file->read(to, n);
        if (uint64_t(f.file->gcount()) == n) return true;
        f.file.reset();
        return false;
    }
    // A piece read by the reader's thread, without the lock meanwhile.
    void read_piece(std::unique_lock<std::mutex>& lock, const std::shared_ptr<StreamFile> file, const std::shared_ptr<StreamFile::Piece> piece) {
        piece->reading = true;
        lock.unlock();
        std::vector<char> data;
        const bool room = make_room(data, piece->size);
        g_game_reads.fetch_add(1, std::memory_order_relaxed);
        const auto began = std::chrono::steady_clock::now();
        const bool whole = room && read_file(*file, piece->at, data.data(), piece->size);
        game_read_done(uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - began).count()), piece->size);
        lock.lock();
        // One that failed says nothing: the game's own read of it will, if it comes.
        if (whole) piece->data = std::move(data), piece->ready = true;
        else if (const auto it = std::ranges::find(file->ahead, piece); it != file->ahead.end()) drop(*file, size_t(it - file->ahead.begin()));
    }
    void run() {
        name_thread(bundles_ ? "bundle reader" : "stream reader");
        std::unique_lock lock(mutex_);
        for (;;) {
            wake_.wait(lock, [&] { return !jobs_.empty() || !wanted_.empty() || !closing_.empty(); });
            if (!jobs_.empty()) {
                now_ = std::move(jobs_.front());
                jobs_.pop_front();
                Job& job = *now_;
                char* const to = reinterpret_cast<char*>(job.memory.base + job.to);
                const auto within = std::ranges::find_if(job.of->ahead, [&](const auto& p) { return !p->ready && job.at >= p->at && job.at + job.size <= p->at + p->size; });
                if (within != job.of->ahead.end()) read_piece(lock, job.of, *within);
                if (!take(*job.of, job.at, job.size, to)) {
                    lock.unlock();
                    read_for_game(job, to);
                    lock.lock();
                }
                finished_.push_back(std::move(now_));
                now_.reset();
                done_.notify_all();
                // (The scheduler's lock is taken without this one: tell_all runs under it.)
                lock.unlock();
                sched::run_soon(tell_finished_reads);
                lock.lock();
            } else if (!wanted_.empty()) {
                const auto [file, piece] = std::move(wanted_.front());
                wanted_.pop_front();
                if (piece->ready || file->closed || std::ranges::find(file->ahead, piece) == file->ahead.end()) continue;
                read_piece(lock, file, piece);
            } else {
                const auto gone = std::move(closing_);
                closing_.clear();
                lock.unlock();
                for (const auto& f : gone) f->file.reset();
                lock.lock();
            }
        }
    }
    static void read_for_game(Job& job, char* to) {
        StreamFile& f = *job.of;
        const auto began = std::chrono::steady_clock::now();
        g_game_reads.fetch_add(1, std::memory_order_relaxed);
        const auto read = [&] { return read_file(f, job.at, to, job.size); };
        if (!read() && !when_disc_is_back(f.object, !folder_there(*f.device), read)) {
            std::memset(to, 0, job.size);
            job.status = kAccessDenied;
            note_failure(f.object, "reading", "the disk gave an error (is the drive or this copy of the file damaged?)");
        }
        const uint64_t ns = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - began).count());
        game_read_done(ns, job.size);
        static thread_local uint32_t slow = 0;
        if (ns > 20'000'000 + uint64_t(job.size) * 20 && slow++ < 100)
            std::fprintf(stderr, "qilin: reading %u bytes at %llu of %s took %.1f ms, while the game went on\n", job.size,
                         static_cast<unsigned long long>(job.at), utf8_path(f.host.filename()).c_str(), double(ns) / 1e6);
    }
    std::mutex mutex_;
    std::condition_variable wake_, done_;
    std::deque<std::shared_ptr<Job>> jobs_, finished_;
    std::shared_ptr<Job> now_;  // the one being read
    std::deque<std::pair<std::shared_ptr<StreamFile>, std::shared_ptr<StreamFile::Piece>>> wanted_;
    std::vector<std::shared_ptr<StreamFile>> closing_;
    size_t ahead_bytes_ = 0;
    const bool bundles_;
    bool started_ = false;
};
StreamReader& stream_reader(bool bundles) {
    static StreamReader* const sounds = new StreamReader(false);  // never destroyed: their threads run to the process's end
    static StreamReader* const scenes = new StreamReader(true);
    return bundles ? *scenes : *sounds;
}
void end_stream(Handle& h) {
    if (h.stream) stream_reader(h.stream->bundle).close(std::move(h.stream));
}

void tell_finished_reads() {
    movie_reader().tell_all();
    stream_reader(false).tell_all();
    stream_reader(true).tell_all();
}
void settle(Handle& h) {
    if (h.reading) movie_reader().settle(h);
}
bool whole_movie(const Handle& h) {
    constexpr uint32_t kSynchronous = 0x30;  // FILE_SYNCHRONOUS_IO_ALERT, _NONALERT: such a read may not be pending
    return !h.device->writable && !(h.mode & kSynchronous) && (h.file || h.opens_later) && quick_files() &&
           disc_name(h.host, h.device->root).starts_with("movie/");
}
bool streamed(const Handle& h) {
    if (h.device->writable || (h.mode & 0x30) || !disc_ahead() || !quick_files()) return false;
    const std::string name = disc_name(h.host, h.device->root);
    return name.starts_with("xwavebank/") || name.starts_with("bundles/");
}

// The large files of \demand (kept_files.hpp) the scenes at hand can need, read
// before the game asks: it reads them whole, 0.3 to 1.2 MB in pieces of 128 KB,
// on the thread that draws, in the frame a screen between scenes comes up or
// the pause menu opens. Which ones, the game's own tables say (scene_files.hpp),
// for the last two bundles begun: the scene in play and the one after it, whose
// bundle the game reads in play.
//
// The game's thread alone says what is wanted, as a bundle's first read is
// asked for. A thread, there only while something is missing, reads each file
// whole, after the scene's own reads but two seconds later at the latest, and
// gives it to kept_files, under whose lock it lies from then on. A file that
// comes too late, or can't be read, is read by the game as before, and only
// that says anything of an error; one not wanted any more by then, or of an
// earlier start's disc, is thrown away. The thread holds nothing of the
// guest's, so the run may end while it reads.
class SceneFiles {
public:
    void start(const fs::path& disc) {
        stop();
        {
            const std::lock_guard lock(mutex_);
            disc_ = disc;
        }
        on_ = true;
        want();
    }
    void stop() {
        on_ = false;
        now_.clear(), files_.clear(), before_.clear();
        kept_files::want_of_scene({});
        const std::lock_guard lock(mutex_);
        ++start_, queue_.clear(), reading_.clear();
    }
    void scene(const rt::Mem& m, const std::string& bundle) {
        if (!on_ || !bundle.starts_with("bundles/aid_script/") || bundle == now_) return;
        now_ = bundle;
        before_ = std::exchange(files_, files_of_scene(m, bundle));
        want();
    }

private:
    void want() {
        std::vector<std::string> names = files_of_any_scene();
        for (const auto* more : {&files_, &before_})
            for (const std::string& name : *more)
                if (std::ranges::find(names, name) == names.end()) names.push_back(name);
        kept_files::want_of_scene(names);
        const std::lock_guard lock(mutex_);
        queue_.clear();
        for (std::string& name : names)
            if (name != reading_ && !kept_files::has(name)) queue_.push_back(std::move(name));
        if (queue_.empty() || running_) return;
        try {
            std::thread([this] { run(); }).detach();
            running_ = true;
        } catch (const std::system_error&) {  // no thread to be had: the game reads them itself, as it did
        }
    }
    void run() {
        name_thread("scenes' files");
        std::unique_lock lock(mutex_);
        while (!queue_.empty()) {
            const std::string name = std::move(queue_.front());
            queue_.pop_front();
            reading_ = name;
            const uint32_t start = start_;
            const fs::path disc = disc_;
            lock.unlock();
            const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            while (game_reading() && std::chrono::steady_clock::now() < until) std::this_thread::sleep_for(std::chrono::milliseconds(2));
            std::string bytes = read(disc, name);
            lock.lock();
            if (start != start_) continue;
            reading_.clear();
            if (!bytes.empty()) kept_files::keep_of_scene(name, std::move(bytes));
        }
        running_ = false;
    }
    static std::string read(const fs::path& disc, const std::string& name) {
        if (mods::has(name)) return {};  // (the game reads a mod's itself: it may be changed meanwhile)
        const size_t folder = name.find('/');
        const fs::path host = child(child(disc, name.substr(0, folder)), name.substr(folder + 1));
        const uint64_t size = host_size(host);
        std::string bytes;
        if (!size || size > kept_files::kLargestOfScene) return bytes;
        const auto file = open_disc_file(host, size);
        if (!file) return bytes;
        as_slow_disc(&SlowDisc::read);
        {
            const MayFail ahead;
            if (!make_room(bytes, size_t(size))) return bytes;
        }
        file->seekg(0);  // (its size was asked for at its end)
        file->read(bytes.data(), std::streamsize(size));
        if (uint64_t(file->gcount()) != size) bytes.clear();
        return bytes;
    }
    // The game's thread's alone.
    bool on_ = false;
    std::string now_;                          // the bundle begun last
    std::vector<std::string> files_, before_;  // its files, and those of the one before it
    std::mutex mutex_;                         // over the rest; kept_files' lock is taken within it
    fs::path disc_;
    std::deque<std::string> queue_;
    std::string reading_;
    uint32_t start_ = 0;
    bool running_ = false;
};
SceneFiles& scene_files_ahead() {
    static SceneFiles* const s = new SceneFiles;  // never destroyed: its thread may outlast the statics
    return *s;
}

// NtReadFile / NtWriteFile(HANDLE, HANDLE Event, PIO_APC_ROUTINE, PVOID ApcContext,
//     PIO_STATUS_BLOCK, PVOID Buffer, ULONG Length, PLARGE_INTEGER ByteOffset) (219, 236)
void transfer(rt::Context& c, bool write, const char* fn) {
    Handle* h = find(arg(c, 0));
    const uint32_t event = arg(c, 1), apc = arg(c, 2), apc_context = arg(c, 3),
                   iosb = arg(c, 4), buf = arg(c, 5), len = arg(c, 6), poff = arg(c, 7);
    // The transfer completes before the call returns; the event (reset as it
    // starts, set when it ends) and the completion APC (ApcRoutine(ApcContext,
    // IoStatusBlock, 0), run at the thread's next alertable wait) follow it.
    uint32_t event_object = 0;
    if (event) {
        uint32_t status = kSuccess;
        event_object = completion_event(event, &status);
        if (!event_object) {
            ret(c, status, 32);
            return;
        }
    }
    if (h && h->kind == Handle::Kind::Device) {
        if (event_object) st(c, event_object + 4, 0);  // KEVENT SignalState
        raw_transfer(c, *h, write, fn);
        if (event_object) sched::set_event(event_object, 1);  // the disc's and the hard disk's increment
        // raw_transfer has already popped the syscall arguments.
        if (apc && !failed_at_once(c.eax)) sched::queue_apc_self(apc, apc_context, iosb, 0);
        return;
    }
    if (!h || h->kind != Handle::Kind::File) {
        io_status(c, iosb, h ? kInvalidDeviceRequest : kInvalidHandle, 0);
        ret(c, h ? kInvalidDeviceRequest : kInvalidHandle, 32);
        return;
    }
    if ((write && !h->writable) || (!write && !(h->granted_access & kFileReadData))) {
        io_status(c, iosb, kAccessDenied, 0);
        ret(c, kAccessDenied, 32);
        return;
    }
    uint64_t off = h->position;
    if (poff) {
        const uint64_t o = rt::ld64(mem(c), poff, 0);
        if (o != 0xFFFFFFFFFFFFFFFEull) off = o;  // FILE_USE_FILE_POINTER_POSITION
    }
    if (write) off = file_io::write_offset(file_io::write_access(h->granted_access), off);
    // A negative offset, or one the host's streams can't seek to, is refused
    // (a write's all-ones is FILE_WRITE_TO_END_OF_FILE, which file_io::write resolves).
    const bool append = write && off == file_io::kAppendOffset;
    if (!append && off > uint64_t(std::numeric_limits<std::streamoff>::max()) - len) {
        io_status(c, iosb, kInvalidParameter, 0);
        ret(c, kInvalidParameter, 32);
        return;
    }
    if (uint64_t(buf) + len > c.mem_size) {  // the host side is never unchecked
        io_status(c, iosb, 0xC0000005, 0);     // STATUS_ACCESS_VIOLATION
        ret(c, 0xC0000005, 32);
        return;
    }
    // Into nothing: the game asked for memory for the file (0xF72D0) and got none.
    // The console has nothing at address 0; here it is memory like any other,
    // and the file went over what lies there.
    if (!write && !buf && len) {
        static uint32_t said = 0;
        if (said++ < 20) std::fprintf(stderr, "qilin: the game has no memory left for %u bytes of %s\n", len, h->object.c_str());
        io_status(c, iosb, 0xC0000005, 0);
        ret(c, 0xC0000005, 32);
        return;
    }
    if (event_object) st(c, event_object + 4, 0);  // Record acceptance only after validating the file request.
    uint32_t done = 0, status = kSuccess;
    if (write) {
        const IoTime measured;
        const bool in_whole = h->whole && len <= kMostWhole && (append || off <= kMostWhole);
        size_t at = 0;
        if (in_whole) {
            std::string& whole = *h->whole;
            at = append ? whole.size() : size_t(off);
            if (whole.size() < at + len) whole.resize(at + len);
            std::memcpy(whole.data() + at, c.mem + buf, len);
        } else if (!h->late) {
            h->whole.reset();
        }
        // After a failed write the handle's writes fail on (the file is in a
        // state the guest doesn't know); before its first, a save's history.
        if (h->late) {
            done = in_whole ? len : 0;
            status = in_whole ? kSuccess : kDiskFull;
            off = in_whole ? at : h->position;
        } else if (h->write_failed || (len && !preserve_save(*h))) {
            if (!h->write_failed) note_save_failure(*h->device, h->object, "keeping the save history's copy of", "the file is left unchanged");
            status = kAccessDenied;
        } else if (file_io::write(*h->file, off, reinterpret_cast<const char*>(c.mem + buf), len)) {
            done = len;
        } else {
            // A stream doesn't say why; a disk without room for the bytes is
            // the game's "disk full" (XAPI's ERROR_DISK_FULL).
            std::error_code space_error;
            const fs::space_info space = fs::space(h->host.parent_path(), space_error);
            status = !space_error && space.available < len ? kDiskFull : kAccessDenied;
            note_save_failure(*h->device, h->object, "writing", status == kDiskFull ? "the disk is full" : "the system refused the bytes");
            h->write_failed = true;
            if (keep_late(*h)) done = len, status = kSuccess, off = at;
        }
    } else {
        const uint64_t size = open_size(*h);
        if (off >= size && len) {
            status = kEndOfFile;
        } else if (h->late) {
            done = uint32_t(std::min<uint64_t>(len, size - off));
            std::memcpy(c.mem + buf, h->whole->data() + off, done);
        } else if (off == 0 && len >= size && size && iosb && !event && !apc && whole_movie(*h)) {
            movie_reader().start(*h, mem(c), buf, uint32_t(size), iosb);
            h->position = size;
            ret(c, kPending, 32);
            return;
        } else if (len >= StreamReader::kLeast && iosb && !event && !apc && streamed(*h)) {
            const IoTime measured;
            const uint32_t wanted = uint32_t(std::min<uint64_t>(len, size - off));
            const std::string name = disc_name(h->host, h->device->root);
            if (!h->stream) scene_files_ahead().scene(mem(c), name);
            if (!stream_reader(!name.starts_with("xwavebank/")).read(*h, size, mem(c), buf, off, wanted, iosb)) {
                h->position = off + wanted;
                ret(c, kPending, 32);
                return;
            }
            done = wanted;
        } else {
            const auto io0 = std::chrono::steady_clock::now();
            g_game_reads.fetch_add(1, std::memory_order_relaxed);  // the warm-up stands aside
            char* const data = reinterpret_cast<char*>(c.mem + buf);
            const uint32_t wanted = uint32_t(std::min<uint64_t>(len, size - off));
            if (!h->file) {  // (opens_later)
                h->file = open_kept(*h->device, h->host, size);
                if (!h->file) h->file = open_disc_file(h->host, size);
                h->disc_stream_position = file_io::kAppendOffset;
            }
            const auto read = [&] {
                done = 0;
                if (!h->file) return false;
                if (h->archive_read_ahead) done = h->archive_read_ahead->read(*h->file, h->disc_stream_position, off, size, data, len);
                const uint64_t tail = off + done;
                if (done < len && tail < size) {
                    if (!h->device->writable && !kept_files::in_memory(*h->file)) as_slow_disc(&SlowDisc::read);
                    // Keep buffered input across consecutive disc reads. A writable
                    // stream can also be repositioned by a write or flush. A
                    // payload that spans a read-ahead window resumes at its end.
                    if (h->device->writable || h->disc_stream_position != tail || !h->file->good()) {
                        h->file->clear();
                        h->file->seekg(std::streamoff(tail));
                    }
                    h->file->read(data + done, len - done);
                    done += uint32_t(h->file->gcount());
                    h->disc_stream_position = off + done;
                }
                // All there is of it, up to the size it has. Fewer bytes are an
                // error whatever the stream says: the C runtime under it ends the
                // stream (eof, not bad) at a drive that went away or a sector it
                // can't read, and the game took the part it got for the whole.
                return done >= wanted;
            };
            bool whole = read();
            if (!whole && !h->device->writable)
                whole = when_disc_is_back(h->object, !folder_there(*h->device), [&] {
                    // The handle doesn't outlive the drive's absence: the file anew, if it's the same.
                    auto again = open_disc_file(h->host, size);
                    if (!again) return false;
                    h->file = std::move(again);
                    h->disc_stream_position = file_io::kAppendOffset;  // (nowhere: the next read seeks)
                    return read();
                });
            if (!whole) {
                note_failure(h->object, "reading", "the disk gave an error (is the drive or this copy of the file damaged?)");
                status = kAccessDenied, done = 0;
            }
            if (status == kSuccess && !done && len) status = kEndOfFile;
            const auto io1 = std::chrono::steady_clock::now();
            const uint64_t ns = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(io1 - io0).count());
            game_read_done(ns, done);
            g_io_ns += ns;
            // Slow reads are logged (the first 300): a stutter while a scene
            // loads is often the disk. Slow is over 3 ms plus the time the
            // bytes take at 50 MB/s, so a large read at an ordinary disk's
            // speed (256 KB in 4 ms) doesn't fill the error log.
            static uint32_t slow = 0;
            if (ns > 3'000'000 + uint64_t(len) * 20 && slow < 300)
                ++slow, std::fprintf(stderr, "qilin: reading %u bytes at %llu of %s took %.1f ms\n", len, static_cast<unsigned long long>(off),
                                     utf8_path(h->host.filename()).c_str(), double(ns) / 1e6);
        }
    }
    if (status == kSuccess) h->position = off + done;
    io_status(c, iosb, status, done);
    if (event_object) sched::set_event(event_object, 1);  // the disc's and the hard disk's increment
    if (apc && !failed_at_once(status)) sched::queue_apc_self(apc, arg(c, 3), iosb, 0);
    ret(c, status, 32);
}
void nt_read_file(rt::Context& c) { transfer(c, false, "NtReadFile"); }
void nt_write_file(rt::Context& c) { transfer(c, true, "NtWriteFile"); }

// NTSTATUS NtFlushBuffersFile(HANDLE, PIO_STATUS_BLOCK) (198)
void nt_flush_buffers_file(rt::Context& c) {
    Handle* h = find(arg(c, 0));
    const uint32_t status = !h ? kInvalidHandle : h->file && (h->write_failed || !file_io::flush(*h->file)) && !keep_late(*h) ? kAccessDenied : kSuccess;
    if (status == kAccessDenied) h->write_failed = true;
    io_status(c, arg(c, 1), status, 0);
    ret(c, status, 8);
}

// ---------------------------------------------------------------- information
// NTSTATUS NtQueryInformationFile(HANDLE, PIO_STATUS_BLOCK, PVOID, ULONG Length,
//     FILE_INFORMATION_CLASS) (211)
void nt_query_information_file(rt::Context& c) {
    Handle* h = find(arg(c, 0));
    const uint32_t iosb = arg(c, 1), out = arg(c, 2), len = arg(c, 3), cls = arg(c, 4);
    if (!h || h->kind == Handle::Kind::Device || h->kind == Handle::Kind::Link) {
        const uint32_t status = h ? kInvalidParameter : kInvalidHandle;
        io_status(c, iosb, status, 0);
        ret(c, status, 20);
        return;
    }
    uint32_t need = 0;
    switch (cls) {
        case 4: need = 40; break;   // FileBasicInformation
        case 5: need = 24; break;   // FileStandardInformation
        case 6: need = 8; break;    // FileInternalInformation
        case 7: case 8: case 16: case 17: need = 4; break;
        case 14: need = 8; break;   // FilePositionInformation
        case 34: need = 56; break;  // FileNetworkOpenInformation
        default: unmodelled("NtQueryInformationFile", strf("information class %u", cls));
    }
    if (len < need) {
        io_status(c, iosb, kInfoLengthMismatch, 0);
        ret(c, kInfoLengthMismatch, 20);
        return;
    }
    const bool dir = h->kind == Handle::Kind::Directory;
    switch (cls) {
        case 4: {  // Creation, LastAccess, LastWrite, Change times; FileAttributes
            const FileFacts f = file_facts(h->host);
            for (uint32_t k = 0; k < 4; ++k) st64(c, out + 8 * k, f.time);
            st(c, out + 32, attributes(f, h->device->writable));
            st(c, out + 36, 0);
            break;
        }
        case 5: {  // AllocationSize, EndOfFile, NumberOfLinks, DeletePending, Directory
            const uint64_t n = dir ? 0 : open_size(*h);
            st64(c, out, (n + 0xFFF) & ~uint64_t(0xFFF));
            st64(c, out + 8, n);
            st(c, out + 16, 1);
            rt::st8(mem(c), out + 20, delete_pending(h->host) ? 1 : 0, 0);
            rt::st8(mem(c), out + 21, dir ? 1 : 0, 0);
            rt::st16(mem(c), out + 22, 0, 0);
            break;
        }
        case 6: {  // IndexNumber: XAPI's GetFileInformationByHandle makes it nFileIndexHigh/Low.
                   // A game may ask for it with the times when it checks a file cache on the utility
                   // drive. A FATX file's number is where its directory entry lies; here it is the same for the same
                   // file every run, wherever the data folder is: a hash of its device and its name
                   // there, lower-case.
            const std::u8string name = h->host.lexically_relative(h->device->root).generic_u8string();
            uint64_t n = 0xCBF29CE484222325ull;
            for (const char ch : h->device->name) n = (n ^ uint8_t(ch)) * 0x100000001B3ull;
            for (const char8_t ch : name) n = (n ^ uint8_t(std::tolower(uint8_t(ch)))) * 0x100000001B3ull;
            st64(c, out, n);
            break;
        }
        case 7: st(c, out, 0); break;  // FATX/XDVDFS have no extended attributes.
        case 8: st(c, out, h->granted_access); break;
        case 14: st64(c, out, h->position); break;
        case 16: st(c, out, h->mode | (h->delete_on_close ? kDeleteOnClose : 0)); break;
        case 17: st(c, out, 0); break;  // Folder-backed transfers accept byte alignment.
        case 34: {
            FileFacts f = file_facts(h->host);
            if (h->fixed_size) f.size = *h->fixed_size;  // (mended_words)
            network_open_info(c, out, f, h->device->writable);
            break;
        }
    }
    io_status(c, iosb, kSuccess, need);
    ret(c, kSuccess, 20);
}

// NTSTATUS NtSetInformationFile(HANDLE, PIO_STATUS_BLOCK, PVOID, ULONG Length,
//     FILE_INFORMATION_CLASS) (226)
void nt_set_information_file(rt::Context& c) {
    Handle* h = find(arg(c, 0));
    const uint32_t iosb = arg(c, 1), in = arg(c, 2), cls = arg(c, 4);
    if (!h || h->kind == Handle::Kind::Device || h->kind == Handle::Kind::Link) {
        const uint32_t status = h ? kInvalidParameter : kInvalidHandle;
        io_status(c, iosb, status, 0);
        ret(c, status, 20);
        return;
    }
    // The structure must be all there, and a position or size one the host's
    // streams can reach (not negative).
    const uint32_t length = arg(c, 3);
    const uint32_t needed = cls == 4 ? 40 : cls == 13 ? 1 : (cls == 14 || cls == 19 || cls == 20) ? 8 : 0;
    if (length < needed) {
        io_status(c, iosb, kInfoLengthMismatch, 0);
        ret(c, kInfoLengthMismatch, 20);
        return;
    }
    if ((cls == 14 || cls == 19 || cls == 20) && rt::ld64(mem(c), in, 0) > uint64_t(std::numeric_limits<std::streamoff>::max())) {
        io_status(c, iosb, kInvalidParameter, 0);
        ret(c, kInvalidParameter, 20);
        return;
    }
    uint32_t status = kSuccess;
    std::error_code ec;
    switch (cls) {
        case 14:  // FilePositionInformation
            h->position = rt::ld64(mem(c), in, 0);
            break;
        case 20: case 19: {  // FileEndOfFileInformation, FileAllocationInformation
            if (h->whole && cls == 20 && rt::ld64(mem(c), in, 0) <= kMostWhole) h->whole->resize(size_t(rt::ld64(mem(c), in, 0)));
            if (h->late) break;
            if (!h->file) { status = kInvalidParameter; break; }
            if (file_io::write_access(h->granted_access) != file_io::WriteAccess::Positional) { status = kAccessDenied; break; }
            const uint64_t n = rt::ld64(mem(c), in, 0);
            if (cls == 20 || n < open_size(*h)) {
                // A save's history first; the stream's own writes flushed
                // (and checked) before the host file changes size under it.
                if (h->write_failed || !preserve_save(*h)) { status = kAccessDenied; break; }
                if (!file_io::flush(*h->file)) { h->write_failed = true, status = kAccessDenied; break; }
                fs::resize_file(h->host, n, ec);
                if (ec) {
                    note_failure(h->object, "resizing", ec.message());
                    status = filesystem_status(ec);  // a full disk said as one
                }
            }
            break;
        }
        case 13:  // FileDispositionInformation: DeleteFile
            if (!h->device->writable) { status = kWriteProtected; break; }
            if (!(h->granted_access & kDelete)) { status = kAccessDenied; break; }
            if (!rt::ld8(mem(c), in, 0)) { h->delete_on_close = h->delete_requested = false; break; }
            if (h->host == h->device->root) { status = kAccessDenied; break; }
            if (h->kind == Handle::Kind::Directory) {
                const bool empty = fs::is_empty(h->host, ec);
                if (ec) { status = filesystem_status(ec, kNameNotFound); break; }
                if (!empty) { status = kDirectoryNotEmpty; break; }
            }
            h->delete_on_close = h->delete_requested = true;
            break;
        case 4: {  // FileBasicInformation: the timestamp callers compare when copying and caching a file
            if (!h->write_attributes) { status = kAccessDenied; break; }
            const int64_t stamp = std::bit_cast<int64_t>(rt::ld64(mem(c), in + 16, 0));
            if (stamp == 0 || stamp == -1 || stamp == -2) break;
            if (stamp < 0) { status = kInvalidParameter; break; }
            if (!h->device->writable) { status = kWriteProtected; break; }
            if (h->late) break;  // (its time will be the one it is written at)
            const auto time = host_filetime(stamp);
            if (!time) { status = kInvalidParameter; break; }
            // Write buffers must reach the file before applying the caller's timestamp.
            if (h->file && h->writable && (h->write_failed || !file_io::flush(*h->file))) {
                h->write_failed = true;
                status = kAccessDenied;
                break;
            }
            fs::last_write_time(h->host, *time, ec);
            if (ec) status = kAccessDenied;
            break;
        }
        default:
            unmodelled("NtSetInformationFile", strf("information class %u", cls));
    }
    io_status(c, iosb, status, 0);
    ret(c, status, 20);
}

// The list of the disc's demos, D:\cdxmedia\cdx.inx. The game looks for it only
// to offer "Play Demos" among its features (0xD85A0), which starts another
// program of the disc's (cdx.xbe). There is no console to start it on here: a
// player who chose it saw the game end. Told the list isn't there, as on a disc
// without demos, the game leaves the choice out by itself.
bool demo_launcher_list(const fs::path& host) {
    const auto is = [](const fs::path& part, std::string_view name) {
        return std::ranges::equal(qilin::utf8_path(part), name, [](char a, char b) { return (a >= 'A' && a <= 'Z' ? char(a - 'A' + 'a') : a) == b; });
    };
    return is(host.filename(), "cdx.inx") && is(host.parent_path().filename(), "cdxmedia");
}

// NTSTATUS NtQueryFullAttributesFile(POBJECT_ATTRIBUTES, PFILE_NETWORK_OPEN_INFORMATION) (210)
void nt_query_full_attributes_file(rt::Context& c) {
    const IoTime measured;
    uint32_t status = kSuccess;
    auto r = resolve_attributes(c, arg(c, 0), &status);
    if (r)
        if (auto twin = disc_twin(*r)) r = std::move(twin);
    FileFacts facts = r && !r->host.empty() ? file_facts(r->host) : FileFacts{};
    // The game looks for the save's folder before each save (0xEAD00) and
    // makes no save without it: with the drive gone it is there all the same.
    if (r && !facts.exists && r->device->partition == 1 && !folder_there(*r->device) &&
        std::ranges::any_of(progress_seen(), [&](const fs::path& p) { return same_host_path(p.parent_path(), r->host); }))
        facts.exists = facts.directory = true;
    // A name the disc is known not to have (a scene asks for several in a frame: note_missing) is answered
    // without the drive, as one it has is; if that is gone, the next read finds out.
    const auto* const entry = r && !r->device->writable && !r->host.empty() ? known(r->host) : nullptr;
    const bool known_missing = entry && !entry->facts.exists;
    if (r && !r->device->writable && !r->host.empty() && !facts.exists && !known_missing && !folder_there(*r->device) &&
        when_disc_is_back(r->object, true, [&] { return folder_there(*r->device); }))
        return nt_query_full_attributes_file(c);
    const bool kept_back = r && !r->device->writable && demo_launcher_list(r->host);
    if (kept_back) facts = {};
    if (r && !facts.exists) {
        // As NtCreateFile answers it: a folder on the way that isn't there
        // is the path not found (XAPI's GetFileAttributes: ERROR_PATH_NOT_FOUND),
        // or not a folder; only a missing last name is the name not found.
        std::error_code parent_ec;
        const auto parent = r->host.empty() ? fs::file_status{} : look(*r->device, r->host.parent_path(), parent_ec);
        status = r->host.empty()             ? kInvalidParameter
                 : !fs::exists(parent)       ? kPathNotFound
                 : !fs::is_directory(parent) ? kNotADirectory
                                             : kNameNotFound;
        // (With the folder gone, extracting the disc again isn't the answer; nor is it for what is there.)
        if (!r->host.empty() && !kept_back && (known_missing || folder_there(*r->device))) note_missing(*r);
    }
    if (r && !status && !facts.directory)
        if (const std::string* words = mended_words(*r->device, r->host)) facts.size = words->size();
    if (r && !status) network_open_info(c, arg(c, 1), facts, r->device->writable);
    ret(c, status, 8);
}

// A volume's cluster size: the disc's 2 KB sectors; on the hard disk, what
// the FATX header the last format wrote says (SectorsPerCluster, +8), or the
// retail format's 16 KB.
uint64_t cluster_bytes(const Device& d) {
    if (d.partition < 0) return kDiscSector;
    uint32_t spc = 32;
    if (std::ifstream f{d.header, std::ios::binary}) {
        char hdr[12] = {};
        if (f.read(hdr, sizeof hdr) && std::memcmp(hdr, "FATX", 4) == 0) {
            uint32_t v;
            std::memcpy(&v, hdr + 8, 4);  // little-endian on every supported host
            if (v && (v & (v - 1)) == 0 && v <= 1024) spc = v;
        }
    }
    return uint64_t(spc) * 512;
}
// A partition's serial number: the volume ID (+4) of the FATX header the last
// format wrote; 0 for the disc or a partition never formatted.
uint32_t volume_id(const Device& d) {
    uint32_t v = 0;
    if (d.partition < 0) return v;
    if (std::ifstream f{d.header, std::ios::binary}) {
        char hdr[8] = {};
        if (f.read(hdr, sizeof hdr) && std::memcmp(hdr, "FATX", 4) == 0) std::memcpy(&v, hdr + 4, 4);
    }
    return v;
}
// The bytes a directory tree takes, each file rounded up to whole clusters
// and each directory taking one, as FATX allocates them.
// (The sizes the listing itself gives on Windows, where asking for each
// file's took 50 ms for the disc's 560; the saves' are asked for, as a file
// still open is listed at the size it had.)
uint64_t tree_bytes(const fs::path& root, uint64_t cluster, bool exact) {
    uint64_t n = 0;
    std::error_code ec;
    if (disc_image::covers(root)) {
        for (const fs::path& file : disc_image::files()) n += (disc_image::size(file) + cluster - 1) / cluster * cluster;
        return n;
    }
    for (auto it = fs::recursive_directory_iterator(root, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        if (it->is_directory(ec)) n += cluster;
        else {
            std::error_code gone;
            const uint64_t size = exact ? host_size(it->path()) : uint64_t(it->file_size(gone));
            if (!gone) n += (size + cluster - 1) / cluster * cluster;
        }
    }
    return n;
}
// The disc's, counted once: it doesn't change.
std::optional<uint64_t>& disc_bytes() {
    static std::optional<uint64_t> n;
    return n;
}

// NTSTATUS NtQueryVolumeInformationFile(HANDLE, PIO_STATUS_BLOCK, PVOID, ULONG Length,
//     FS_INFORMATION_CLASS) (218)
void nt_query_volume_information_file(rt::Context& c) {
    Handle* h = find(arg(c, 0));
    const uint32_t iosb = arg(c, 1), out = arg(c, 2), len = arg(c, 3), cls = arg(c, 4);
    if (!h || !h->device) {
        const uint32_t status = h ? kInvalidParameter : kInvalidHandle;
        io_status(c, iosb, status, 0);
        ret(c, status, 20);
        return;
    }
    const IoTime measured;
    const Device& d = *h->device;
    if (cls == 1) {  // FileFsVolumeInformation: VolumeCreationTime, VolumeSerialNumber, VolumeLabelLength,
                     // SupportsObjects, then the label in ANSI (+0x11). XAPI's GetVolumeInformation
                     // asks it for the label and GetFileInformationByHandle for the serial number. Neither the disc nor a
                     // FATX volume has a label; a partition's serial number is its FATX header's volume ID.
        if (len < 0x18) {
            ret(c, kInfoLengthMismatch, 20);
            return;
        }
        st64(c, out, 0);
        st(c, out + 8, volume_id(d));
        st(c, out + 12, 0u);
        rt::st8(mem(c), out + 16, 0, 0);
        io_status(c, iosb, kSuccess, 0x11);
        ret(c, kSuccess, 20);
        return;
    }
    const uint64_t cluster = cluster_bytes(d), sector = d.partition < 0 ? 2048 : 512;
    uint64_t total, avail = 0;
    if (d.partition < 0) {  // the disc: its files, in 2 KB sectors
        if (!disc_bytes()) {
            const DiscKnown* const disc = g_disc_known.load(std::memory_order_acquire);
            const uint64_t counted = disc ? disc->bytes.load(std::memory_order_relaxed) : 0;
            disc_bytes() = counted ? counted : tree_bytes(d.root, cluster, false);
        }
        total = (*disc_bytes() + cluster - 1) / cluster;
    } else {  // a partition: its size, less what its directory holds, within what the host has free
        total = kPartitions[d.partition].size / cluster;
        const uint64_t used = d.partition == 0 ? total : (tree_bytes(d.root, cluster, d.partition < 3 || !g_disc_for_copies) + cluster - 1) / cluster;
        std::error_code ec;
        const auto space = fs::space(d.partition == 0 ? d.root.parent_path() : d.root, ec);
        avail = std::min<uint64_t>(total - std::min(used, total), ec ? 0 : space.available / cluster);
    }
    uint32_t need;
    switch (cls) {
        case 3:  // FileFsSizeInformation: TotalAllocationUnits, AvailableAllocationUnits, SectorsPerAllocationUnit, BytesPerSector
            need = 24;
            if (len < need) break;
            st64(c, out, total);
            st64(c, out + 8, avail);
            st(c, out + 16, uint32_t(cluster / sector));
            st(c, out + 20, uint32_t(sector));
            break;
        case 7:  // FileFsFullSizeInformation: Total, CallerAvailable, ActualAvailable, SectorsPerAllocationUnit, BytesPerSector
            need = 32;
            if (len < need) break;
            st64(c, out, total);
            st64(c, out + 8, avail);
            st64(c, out + 16, avail);
            st(c, out + 24, uint32_t(cluster / sector));
            st(c, out + 28, uint32_t(sector));
            break;
        default:
            unmodelled("NtQueryVolumeInformationFile", strf("information class %u", cls));
    }
    if (len < need) {
        ret(c, kInfoLengthMismatch, 20);
        return;
    }
    io_status(c, iosb, kSuccess, need);
    ret(c, kSuccess, 20);
}

// ---------------------------------------------------------------- directories
bool wildcard(std::string_view mask, std::string_view name) {  // * and ?, case-insensitive
    if (mask.empty()) return true;
    size_t m = 0, n = 0, star = std::string_view::npos, back = 0;
    while (n < name.size()) {
        if (m < mask.size() && (mask[m] == '?' || std::tolower(static_cast<unsigned char>(mask[m])) ==
                                                      std::tolower(static_cast<unsigned char>(name[n])))) {
            ++m;
            ++n;
        } else if (m < mask.size() && mask[m] == '*') {
            star = m++;
            back = n;
        } else if (star != std::string_view::npos) {
            m = star + 1;
            n = ++back;
        } else {
            return false;
        }
    }
    while (m < mask.size() && mask[m] == '*') ++m;
    return m == mask.size();
}

// Synchronous I/O still completes an optional event and queues the user's APC
// for the scheduler's next alertable wait, like NtReadFile and NtWriteFile.
bool begin_io_completion(rt::Context& c, uint32_t& event_object) {
    const uint32_t event = arg(c, 1);
    uint32_t status = kSuccess;
    event_object = event ? completion_event(event, &status) : 0;
    if (event && !event_object) {
        ret(c, status, 40);
        return false;
    }
    if (event_object) st(c, event_object + 4, 0);
    return true;
}

void complete_io(rt::Context& c, uint32_t event_object, uint32_t status, uint32_t information) {
    const uint32_t iosb = arg(c, 4);
    io_status(c, iosb, status, information);
    if (event_object) sched::set_event(event_object, 1);
    if (const uint32_t apc = arg(c, 2); apc && !failed_at_once(status)) sched::queue_apc_self(apc, arg(c, 3), iosb, 0);
    ret(c, status, 40);
}

// NTSTATUS NtQueryDirectoryFile(HANDLE, HANDLE Event, PIO_APC_ROUTINE, PVOID ApcContext,
//     PIO_STATUS_BLOCK, PVOID FileInformation, ULONG Length, FILE_INFORMATION_CLASS,
//     POBJECT_STRING FileMask, BOOLEAN RestartScan) (207)
// FILE_DIRECTORY_INFORMATION (class 1): NextEntryOffset, FileIndex, four
// times, EndOfFile, AllocationSize, FileAttributes, FileNameLength, then the
// name in ANSI (the Xbox's form). One entry per call, as XAPI asks.
void nt_query_directory_file(rt::Context& c) {
    Handle* h = find(arg(c, 0));
    const uint32_t out = arg(c, 5), len = arg(c, 6), cls = arg(c, 7),
                   mask = arg(c, 8);
    const bool restart = (arg(c, 9) & 0xFF) != 0;
    if (cls != 1) unmodelled("NtQueryDirectoryFile", strf("information class %u", cls));
    if (!h || h->kind != Handle::Kind::Directory) {
        ret(c, h ? kInvalidParameter : kInvalidHandle, 40);
        return;
    }
    // Too small for an entry's fixed part: refused as the call's parameters
    // are checked (NT's), before its event is reset or an APC queued.
    if (len < 64) {
        ret(c, kInfoLengthMismatch, 40);
        return;
    }
    uint32_t event_object;
    if (!begin_io_completion(c, event_object)) return;
    if (!h->scanned || restart) {
        h->entries.clear();
        std::error_code ec;
        if (disc_image::covers(h->host)) h->entries = disc_image::list(h->host);
        else
            for (fs::directory_iterator it(h->host, ec), end; !ec && it != end; it.increment(ec)) h->entries.push_back(it->path());
        if (ec) {
            h->scanned = false;
            complete_io(c, event_object, filesystem_status(ec), 0);
            return;
        }
        std::ranges::sort(h->entries, {}, [](const fs::path& e) { return lower(qilin::utf8_path(e.filename())); });
        h->cursor = 0;
        h->returned = false;
        if (mask || !h->scanned) h->mask = ansi(c, mask);
        h->scanned = true;
    }
    while (h->cursor < h->entries.size() && !wildcard(h->mask, qilin::utf8_path(h->entries[h->cursor].filename()))) ++h->cursor;
    if (h->cursor >= h->entries.size()) {
        // Nothing matched since the scan began (or restarted): no such file,
        // as for an empty directory, which XAPI's FindFirstFile turns into
        // ERROR_FILE_NOT_FOUND. A mask that skipped every entry used to
        // leave the cursor at the end and read as "no more files".
        const uint32_t status = h->returned ? kNoMoreFiles : kNoSuchFile;
        complete_io(c, event_object, status, 0);
        return;
    }
    const fs::path p = h->entries[h->cursor];
    const std::string name = qilin::utf8_path(p.filename());
    const uint32_t need = 64 + uint32_t(name.size());
    const FileFacts facts = file_facts(p);
    st(c, out, 0);
    st(c, out + 4, uint32_t(h->cursor));
    for (uint32_t k = 0; k < 4; ++k) st64(c, out + 8 + 8 * k, facts.time);
    st64(c, out + 40, facts.size);
    st64(c, out + 48, (facts.size + 0xFFF) & ~uint64_t(0xFFF));
    st(c, out + 56, attributes(facts, h->device->writable));
    // The name's length as written: on a short buffer, what fitted (FastFat's),
    // so a caller reading FileNameLength bytes stays within what it was given.
    const uint32_t fit = std::min<uint32_t>(uint32_t(name.size()), len - 64);
    st(c, out + 60, fit);
    for (uint32_t k = 0; k < fit; ++k) rt::st8(mem(c), out + 64 + k, uint8_t(name[k]), 0);
    ++h->cursor;
    h->returned = true;
    const uint32_t status = fit < name.size() ? kBufferOverflow : kSuccess;
    complete_io(c, event_object, status, std::min(need, len));
}

// ---------------------------------------------------------------- device control
// NTSTATUS NtDeviceIoControlFile / NtFsControlFile(HANDLE, HANDLE Event,
//     PIO_APC_ROUTINE, PVOID ApcContext, PIO_STATUS_BLOCK, ULONG IoControlCode,
//     PVOID InputBuffer, ULONG InputBufferLength, PVOID OutputBuffer,
//     ULONG OutputBufferLength) (196, 200)
// There's no drive behind the disc: SCSI pass-through (XAPI's DVD
// authentication check at start-up, whose result it ignores) and other
// device requests fail as an empty drive would.
// The hard disk's partitions answer the two disk queries XAPI's formatter
// makes, from the retail partition table.
void nt_device_io_control_file(rt::Context& c) {
    Handle* h = find(arg(c, 0));
    const uint32_t code = arg(c, 5), out = arg(c, 8), out_len = arg(c, 9);
    if (!h) {
        ret(c, kInvalidHandle, 40);
        return;
    }
    uint32_t event_object;
    if (!begin_io_completion(c, event_object)) return;
    uint32_t status = kInvalidDeviceRequest, info = 0;
    const int part = h->kind == Handle::Kind::Device ? h->device->partition : -1;
    if (part >= 0 && code == 0x70000) {  // IOCTL_DISK_GET_DRIVE_GEOMETRY: the whole disk, one sector per "cylinder"
        if (out_len < 24) {
            status = kBufferTooSmall;
        } else {
            st64(c, out, kDiskBytes / 512);  // Cylinders
            st(c, out + 8, 12);              // MediaType: FixedMedia
            st(c, out + 12, 1);              // TracksPerCylinder
            st(c, out + 16, 1);              // SectorsPerTrack
            st(c, out + 20, 512);            // BytesPerSector
            status = kSuccess;
            info = 24;
        }
    } else if (part >= 0 && code == 0x74004) {  // IOCTL_DISK_GET_PARTITION_INFO
        if (out_len < 32) {
            status = kBufferTooSmall;
        } else {
            const PartitionGeometry g = kPartitions[part];
            st64(c, out, g.offset);                   // StartingOffset
            st64(c, out + 8, g.size);                 // PartitionLength
            st(c, out + 16, uint32_t(g.offset / 512)); // HiddenSectors
            st(c, out + 20, uint32_t(part));          // PartitionNumber
            rt::st8(mem(c), out + 24, 0, 0);          // PartitionType
            rt::st8(mem(c), out + 25, 0, 0);          // BootIndicator
            rt::st8(mem(c), out + 26, 1, 0);          // RecognizedPartition
            rt::st8(mem(c), out + 27, 0, 0);          // RewritePartition
            status = kSuccess;
            info = 32;
        }
    } else if (part >= 0) {
        unmodelled("NtDeviceIoControlFile", strf("control code %#x on %s", code, h->device->name.c_str()));
    }
    // The disc: no drive behind it, so SCSI pass-through (XAPI's DVD
    // authentication check, whose result it ignores) fails as on an empty drive.
    complete_io(c, event_object, status, info);
}

// FSCTL_DISMOUNT_VOLUME, which XAPI's formatter sends when it's done: there's
// no cached volume state to drop.
void nt_fs_control_file(rt::Context& c) {
    Handle* h = find(arg(c, 0));
    const uint32_t code = arg(c, 5);
    if (!h) {
        ret(c, kInvalidHandle, 40);
        return;
    }
    uint32_t event_object;
    if (!begin_io_completion(c, event_object)) return;
    if (code != 0x90020) unmodelled("NtFsControlFile", strf("control code %#x", code));
    complete_io(c, event_object, kSuccess, 0);
}

// ---------------------------------------------------------------- symbolic links
// NTSTATUS IoCreateSymbolicLink(POBJECT_STRING SymbolicLinkName, POBJECT_STRING DeviceName) (67)
void io_create_symbolic_link(rt::Context& c) {
    const std::string link = lower(ansi(c, arg(c, 0))), target = ansi(c, arg(c, 1));
    uint32_t status = kSuccess;
    if (link.empty()) status = kObjectNameInvalid;
    else if (links().contains(link)) status = kNameCollision;
    else links()[link] = target.ends_with('\\') ? target.substr(0, target.size() - 1) : target;
    ret(c, status, 8);
}
// NTSTATUS IoDeleteSymbolicLink(POBJECT_STRING) (69)
void io_delete_symbolic_link(rt::Context& c) {
    ret(c, links().erase(lower(ansi(c, arg(c, 0)))) ? kSuccess : kNameNotFound, 4);
}
// NTSTATUS NtOpenSymbolicLinkObject(PHANDLE, POBJECT_ATTRIBUTES) (203)
void nt_open_symbolic_link_object(rt::Context& c) {
    // OBJECT_ATTRIBUTES: RootDirectory, ObjectName. A name under
    // ObDosDevicesDirectory() ("D:" with the root 0xFFFFFFFD) is \??\D:.
    const uint32_t oa = arg(c, 1), root = ld(c, oa);
    std::string name = lower(ansi(c, ld(c, oa + 4)));
    if (root == 0xFFFFFFFDu && !name.starts_with('\\')) name = "\\??\\" + name;
    const auto it = links().find(name);
    if (it == links().end()) {
        ret(c, kNameNotFound, 8);
        return;
    }
    Handle h{Handle::Kind::Link};
    h.object = it->second;
    st(c, arg(c, 0), new_handle(std::move(h)));
    ret(c, kSuccess, 8);
}
// NTSTATUS NtQuerySymbolicLinkObject(HANDLE, POBJECT_STRING LinkTarget, PULONG ReturnedLength) (215)
void nt_query_symbolic_link_object(rt::Context& c) {
    Handle* h = find(arg(c, 0));
    const uint32_t target = arg(c, 1), plen = arg(c, 2);
    if (!h || h->kind != Handle::Kind::Link) {
        ret(c, kInvalidHandle, 12);
        return;
    }
    const uint32_t max = rt::ld16(mem(c), target + 2, 0), buf = ld(c, target + 4);
    const uint32_t n = uint32_t(h->object.size());
    if (plen) st(c, plen, n);
    if (n > max) {
        // An error, as the kernel's (STATUS_BUFFER_TOO_SMALL): nothing was
        // copied. BUFFER_OVERFLOW is a warning, which a caller testing
        // NT_SUCCESS-style for "not an error" takes as a target it was given.
        ret(c, kBufferTooSmall, 12);
        return;
    }
    for (uint32_t k = 0; k < n; ++k) rt::st8(mem(c), buf + k, uint8_t(h->object[k]), 0);
    rt::st16(mem(c), target, uint16_t(n), 0);
    ret(c, kSuccess, 12);
}

// NTSTATUS FscSetCacheSize(ULONG NumberOfCachePages) (37): the size of the
// kernel's file cache, which the title takes out of its 64 MB. The host
// caches files itself, so the pages aren't taken from guest RAM.
void fsc_set_cache_size(rt::Context& c) { ret(c, kSuccess, 4); }

struct IoFn {
    const char* name;
    uint16_t arg_bytes;
    HleFn fn;
};
constexpr IoFn kIo[] = {
    {"FscSetCacheSize", 4, fsc_set_cache_size},
    {"NtCreateFile", 36, nt_create_file},
    {"NtOpenFile", 24, nt_open_file},
    {"NtClose", 4, nt_close},
    {"NtReadFile", 32, nt_read_file},
    {"NtWriteFile", 32, nt_write_file},
    {"NtFlushBuffersFile", 8, nt_flush_buffers_file},
    {"NtQueryInformationFile", 20, nt_query_information_file},
    {"NtSetInformationFile", 20, nt_set_information_file},
    {"NtQueryFullAttributesFile", 8, nt_query_full_attributes_file},
    {"NtQueryVolumeInformationFile", 20, nt_query_volume_information_file},
    {"NtQueryDirectoryFile", 40, nt_query_directory_file},
    {"NtDeviceIoControlFile", 40, nt_device_io_control_file},
    {"NtFsControlFile", 40, nt_fs_control_file},
    {"IoCreateSymbolicLink", 8, io_create_symbolic_link},
    {"IoDeleteSymbolicLink", 4, io_delete_symbolic_link},
    {"NtOpenSymbolicLinkObject", 8, nt_open_symbolic_link_object},
    {"NtQuerySymbolicLinkObject", 12, nt_query_symbolic_link_object},
};

}  // namespace

// Whether the warm-up reads a file of the disc folder (`relative` to it):
// only the game's own folders. The disc's bonus launcher (cdx.xbe, cdxmedia,
// Videos, Other PNGs: 390 MB the game never opens) and whatever else the
// player keeps in the folder are left alone.
bool warm_disc_wanted(const fs::path& relative) {
    if (relative.empty() || ++relative.begin() == relative.end()) return false;  // a file at the top
    // (Not path::string(): a folder the player keeps there, named outside the
    // system's code page, made it throw on Windows, and in the warm-up's
    // thread that ended the game as it started.)
    std::string top = qilin::utf8_path(*relative.begin());
    for (char& ch : top)
        if (ch >= 'A' && ch <= 'Z') ch = char(ch - 'A' + 'a');
    for (const char* folder : {"bundles", "demand", "xwavebank", "movie", "font", "loctext"})
        if (top == folder) return true;
    return false;
}

bool warm_disc_wanted_name(const std::string& name) {
    std::string relative = name.substr(std::min(name.find_first_not_of('\\'), name.size()));
    std::ranges::replace(relative, '\\', '/');
    return warm_disc_wanted(native_path(relative));
}

// The copies earlier runs made of the disc's files on the cache partitions,
// of no use since they're read from the disc itself (disc_twin): up to 130 MB
// given back to the player. Only a file the disc has too, by the same name.
void remove_disc_copies(const fs::path& disc, const fs::path& data) {
    if (!g_disc_for_copies) return;
    std::vector<fs::path> roots;
    std::error_code ec;
    for (int p = 3; p <= 5; ++p)
        for (const char* folder : {"bundles", "demand", "xwavebank", "font", "loctext"})
            // (By any case, as the game named it: elsewhere than on Windows "Bundles" isn't "bundles".)
            if (const fs::path root = child(data / strf("partition%d", p), folder); fs::is_directory(root, ec) && !fs::is_empty(root, ec)) roots.push_back(root);
    if (roots.empty()) return;
    closer().later({}, [roots, disc] {
        uint64_t bytes = 0;
        std::error_code error;
        for (const fs::path& root : roots) {
            std::vector<fs::path> copies;
            for (fs::recursive_directory_iterator it(root, error), end; !error && it != end; it.increment(error))
                if (std::error_code entry; it->is_regular_file(entry)) copies.push_back(it->path());
            for (const fs::path& copy : copies) {
                std::error_code entry;
                fs::path own = disc;
                for (const fs::path& part : copy.lexically_relative(root.parent_path())) own = child(own, qilin::utf8_path(part));
                if (!fs::is_regular_file(disc_image::status(own, entry))) continue;
                const uint64_t size = fs::file_size(copy, entry);
                if (fs::remove(copy, entry) && !entry) bytes += size;
            }
        }
        if (bytes >= 1'000'000) std::printf("qilin_run: removed %.0f MB of copies of the disc's files from the data folder: the disc's own are used\n", double(bytes) / 1e6);
    });
}

bool game_reading() {
    using Clock = std::chrono::steady_clock;
    return g_game_reads.load(std::memory_order_relaxed) > 0 ||
           Clock::now().time_since_epoch().count() - g_last_game_read.load(std::memory_order_relaxed) <
               std::chrono::duration_cast<Clock::duration>(std::chrono::milliseconds(50)).count();
}

// The disc's files read through once, in the background, as the game
// starts: the system then has them in memory, and the game's own reads
// (which it makes on the thread that draws) don't wait for the disk. On a
// hard disk that wait is 15-20 ms a read (measured in the
// mansion): three dropped frames at 144 Hz.
//
// In the order the game opened them in earlier runs (`order`, a file
// keep_disc_order wrote), so what it wants first is there first; the rest by
// name. No more than `limit` bytes: on a computer with little memory more
// would only push out what was read first, and the other programs'.
void warm_disc(fs::path disc, fs::path order, uint64_t limit) {
    try { std::thread([disc = std::move(disc), order = std::move(order), limit] {
        name_thread("disc warm-up");
        background_thread();
        const auto t0 = std::chrono::steady_clock::now();
        // A quarter megabyte at a time, and none while the game is reading
        // or has read in the last 50 ms: on a hard disk the two would
        // otherwise take turns seeking, and the game's reads (bunched as a
        // scene loads) waited 60-150 ms behind this one's.
        std::vector<char> block(1 << 18);
        auto stand_aside = [] {
            while (game_reading()) std::this_thread::sleep_for(std::chrono::milliseconds(2));
        };
        uint64_t total = 0;
        std::error_code ec;
        std::vector<fs::path> files;
        const bool image = disc_image::covers(disc);
        if (image)
            for (fs::path& file : disc_image::files())
                if (warm_disc_wanted(file.lexically_relative(disc))) files.push_back(std::move(file));
        for (auto it = image ? fs::recursive_directory_iterator() : fs::recursive_directory_iterator(disc, fs::directory_options::skip_permission_denied, ec); !ec && it != fs::recursive_directory_iterator();
             it.increment(ec)) {
            if (it.depth() == 0 && it->is_directory(ec) && !warm_disc_wanted(it->path().filename() / "x")) {
                it.disable_recursion_pending();  // not the game's: not even listed
                continue;
            }
            if (it->is_regular_file(ec) && warm_disc_wanted(it->path().lexically_relative(disc))) files.push_back(it->path());
        }
        if (mods::active()) std::erase_if(files, [&](const fs::path& f) { return mods::has(disc_name(f, disc)); });  // (never asked for)
        std::ranges::sort(files);
        std::map<std::string, size_t> rank;
        for (const std::string& name : read_disc_order(order)) rank.emplace(name, rank.size());
        const auto place = [&](const fs::path& f) {
            const auto it = rank.find(disc_name(f, disc));
            return it == rank.end() ? rank.size() : it->second;
        };
        std::vector<std::pair<size_t, fs::path>> ranked;
        for (fs::path& f : files) ranked.emplace_back(place(f), std::move(f));
        std::ranges::stable_sort(ranked, {}, &std::pair<size_t, fs::path>::first);
        // The small ones first, and kept (kept_files.hpp): the game waits for
        // each of them, where another thread reads the bundles and sounds
        // ahead of it.
        const auto small = [&](const fs::path& f) {
            const std::string name = disc_name(f, disc);
            return (name.starts_with("loctext/") || name.starts_with("demand/")) && host_size(f) <= kept_files::kLargest;
        };
        const size_t small_ones = disc_ahead() ? size_t(std::ranges::stable_partition(ranked, small, &std::pair<size_t, fs::path>::second).begin() - ranked.begin()) : 0;
        // From the top, but on from a file as the game opens it: a player who
        // loads a save far into the game wants the files after that scene's,
        // not those of the rooms before it, which come after.
        std::map<size_t, size_t> at_name;  // a name's hash: its place, for those opened before
        for (size_t k = 0; k < ranked.size(); ++k)
            if (ranked[k].first < rank.size()) at_name.emplace(std::hash<std::string>{}(disc_name(ranked[k].second, disc)), k);
        std::vector<bool> read(ranked.size());
        size_t damaged = 0, count = 0, next = 0, followed = g_opened_now.load(std::memory_order_relaxed);
        while (total < limit) {
            if (const size_t opened = g_opened_now.load(std::memory_order_relaxed); opened != followed) {
                followed = opened;
                if (const auto it = at_name.find(opened); it != at_name.end()) next = it->second + 1;
            }
            size_t one = count;  // (the small ones: each in its turn)
            if (count >= small_ones) {
                while (next < ranked.size() && read[next]) ++next;
                if (next == ranked.size()) next = size_t(std::ranges::find(read, false) - read.begin());
                one = next;
            }
            if (one == ranked.size()) break;
            read[one] = true;
            ++count;
            const fs::path& file = ranked[one].second;
            std::unique_ptr<std::istream> opened = disc_image::open(file);
            if (!opened) opened = std::make_unique<std::ifstream>(file, std::ios::binary);
            std::istream& in = *opened;
            uint64_t got = 0, whole = host_size(file);
            std::string all;  // a small one's bytes
            for (;;) {
                stand_aside();
                if (!in.read(block.data(), std::streamsize(block.size())) && in.gcount() <= 0) break;
                // A Bink movie says how long it is, less 8 bytes, after its four letters.
                if (!got && in.gcount() >= 8 && std::string_view(block.data(), 3) == "BIK") {
                    uint32_t said = 0;
                    std::memcpy(&said, block.data() + 4, 4);
                    whole = std::max(whole, uint64_t(said) + 8);
                }
                if (count <= small_ones) all.append(block.data(), size_t(in.gcount()));
                got += uint64_t(in.gcount());
            }
            // (Not one of no bytes: neither its size nor a byte could be had, the drive being away.)
            if (count <= small_ones && got && got == whole) kept_files::keep(disc_name(file, disc), std::move(all));
            total += got;
            if (got < whole && damaged++ < 20)
                note_failure(disc_name(file, disc), "reading ahead", strf("only %llu of its %llu bytes can be read (a disc extracted in part?)",
                                                                          static_cast<unsigned long long>(got), static_cast<unsigned long long>(whole)));
        }
        std::fprintf(stderr, "qilin: %zu of the disc's %zu files (%.0f MB) read into the system's memory in %.1f s\n", count, ranked.size(), double(total) / 1e6,
                     std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
    }).detach(); } catch (const std::system_error&) {  // no thread to be had: the game waits for the disk, as it did
    }
}

uint64_t take_file_read_ns() { return g_io_ns.exchange(0); }
bool save_being_written() {
    return std::ranges::any_of(handles(), [](const auto& item) {
        const Handle& h = item.second;  // (history_saved: made anew, or written to)
        return (h.late || (h.file && h.writable && h.history_saved)) && h.device && h.device->partition == 1;
    });
}
bool save_waits_for_disk() { return late_saves().waiting(); }
std::optional<bool> wait_for_file(uint32_t handle, bool block) {
    Handle* h = find(handle);  // (a movie's read is waited for there)
    if (!h) return std::nullopt;
    return !h->stream || stream_reader(h->stream->bundle).wait(*h->stream, block);
}
void tell_finished_file_reads() { tell_finished_reads(); }
void drop_movie_read(uint32_t handle) {
    const auto it = handles().find(handle);  // (not find(): it waits for the read)
    if (it != handles().end() && it->second.reading) movie_reader().drop(it->second);
}
bool disc_names_known() { return g_disc_known.load() != nullptr; }
void finish_file_work() {
    movie_reader().wait_all();
    stream_reader(false).wait_all();
    stream_reader(true).wait_all();
    late_saves().finish();
    closer().wait_closed({});
    keep_disc_order();
}
const char* last_disc_file() { return g_last_disc_file; }
void settle_file_work() {
    // (A save that waits for the disk was lost here though the disk would take it by now: its next try can be five seconds off.)
    LateSaves::hurry(true);
    // (By the clock: a sleep of 5 ms can take 15 on Windows, and 400 of them were six seconds.)
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while ((LateSaves::waiting() || g_file_work.load() > 0 || !platform::file_writes().looks_idle()) && std::chrono::steady_clock::now() < until)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    LateSaves::hurry(false);
}

void register_kernel_io(const IoConfig& cfg) {
    movie_reader().wait_all();  // (one dropped may still be read, from a device that goes below)
    disc_order() = {};
    kept_files::clear();
    mended() = {};
    if (cfg.warm_disc) {
        disc_order().file = cfg.data / "disc-order.txt";
        warm_disc(cfg.disc, disc_order().file, cfg.warm_limit);
    }
    devices().clear();
    made_roots().clear();
    disc_names().clear();
    links().clear();
    for (auto& [value, h] : handles()) settle(h), end_stream(h);
    handles().clear();
    save_notes().new_run();
    know_disc(cfg.know_disc ? cfg.disc : fs::path());
    // (Behind the line above, which forgets an earlier disc's names.)
    if (cfg.warm_disc && disc_ahead() && quick_files()) scene_files_ahead().start(cfg.disc);
    else scene_files_ahead().stop();
    disc_bytes().reset();
    g_disc_for_copies = d3d_config().settings && !clock::is_virtual_console();
    remove_disc_copies(cfg.disc, cfg.data);
    devices().push_back({"\\device\\cdrom0", cfg.disc, false, -1, {}});
    devices().push_back({"\\device\\harddisk0\\partition0", cfg.data / "partition0.bin", true, 0, {}});
    for (int p = 1; p <= 6; ++p)
        devices().push_back({strf("\\device\\harddisk0\\partition%d", p), cfg.data / strf("partition%d", p), true, p,
                             cfg.data / strf("partition%d.fatx", p)});
    for (const IoFn& k : kIo) {
        const KernelExport* e = kernel_export(k.name);
        if (!e || e->data || e->arg_bytes != k.arg_bytes) {
            std::fprintf(stderr, "qilin: kernel replacement %s doesn't match the export table\n", k.name);
            std::abort();
        }
        register_hle(kernel_addr(e->ordinal), e->name, k.fn);
    }
}


}  // namespace qilin::host

