// What the launcher needs from Linux and macOS (platform.hpp, and kit.hpp's
// own_path, show, claim_folder and cpu_identity). HTTPS goes through the
// system's curl (or wget): every desktop Linux and every Mac has one, so no
// TLS library is bundled.
#include "platform.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/file.h>
#include <sys/utsname.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/syscall.h>
#include <sys/vfs.h>
#endif
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#include <sys/mount.h>
#include <sys/param.h>
#include <sys/sysctl.h>
#include <time.h>
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <span>
#include <thread>

#include "bring_forward.hpp"
#include "desktop_text.hpp"
#include "download_tries.hpp"
#include "kit.hpp"
#include "kit_text.hpp"
#include "process.hpp"
#include "hash.hpp"

namespace qilin::launcher {

namespace fs = std::filesystem;

fs::path from_utf8(std::string_view utf8) { return fs::path(std::string(utf8)); }

std::string show(const fs::path& path) { return path.string(); }

fs::path long_path(const fs::path& path) { return path; }  // no such limit here
fs::path path_for_tools(const fs::path& path, std::size_t) { return path; }
void remove_tree(const fs::path& path, std::error_code& ec) { fs::remove_all(path, ec); }  // (a link is only a link here)
fs::path plain_path(const fs::path& path) { return path; }

std::optional<FileStamp> file_stamp(const fs::path& path) {
    struct stat st{};
    if (::stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) return std::nullopt;
#if defined(__APPLE__)
    const struct timespec& written = st.st_mtimespec;
    const struct timespec& changed = st.st_ctimespec;
#else
    const struct timespec& written = st.st_mtim;
    const struct timespec& changed = st.st_ctim;
#endif
    FileStamp out;
    out.key = std::to_string(static_cast<unsigned long long>(st.st_dev)) + ":" + std::to_string(static_cast<unsigned long long>(st.st_ino)) +
              ":" + std::to_string(static_cast<long long>(st.st_size)) + ":" + std::to_string(static_cast<long long>(written.tv_sec)) + "." +
              std::to_string(static_cast<long>(written.tv_nsec)) + ":" + std::to_string(static_cast<long long>(changed.tv_sec)) + "." +
              std::to_string(static_cast<long>(changed.tv_nsec));
    out.newest = std::max<std::int64_t>(written.tv_sec, changed.tv_sec);
    return out;
}

std::string environment(const char* name) {
    const char* v = std::getenv(name);
    return v ? std::string(v) : std::string();
}

fs::path user_data_base() {
    const std::string home = environment("HOME");
#if defined(__APPLE__)
    return home.empty() ? fs::path() : fs::path(home) / "Library" / "Application Support";
#else
    // A relative XDG_DATA_HOME is invalid and ignored (XDG Base Directory spec), as the game's
    // own data folder (host/src/paths.cpp, settings.cpp) does: the saves stay put.
    if (const std::string xdg = environment("XDG_DATA_HOME"); !xdg.empty() && xdg.front() == '/') return xdg;
    return home.empty() ? fs::path() : fs::path(home) / ".local" / "share";
#endif
}

int system_text_percent() { return 100; }
bool smart_app_control_on() { return false; }
#if defined(__APPLE__)
bool system_high_contrast() { return false; }
#endif  // (Linux's is below: a program has to be asked)

fs::path system_fonts_folder() { return {}; }

fs::path own_path() {
#if defined(__APPLE__)
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::string buffer(size, '\0');
    if (_NSGetExecutablePath(buffer.data(), &size) != 0) return {};
    buffer.resize(std::strlen(buffer.c_str()));
    std::error_code ec;
    const fs::path real = fs::canonical(buffer, ec);
    return ec ? fs::path(buffer) : real;
#else
    std::error_code ec;
    const fs::path p = fs::read_symlink("/proc/self/exe", ec);
    return ec ? fs::path() : p;
#endif
}

std::expected<void, std::string> rename_over(const fs::path& from, const fs::path& to) {
    if (std::rename(from.c_str(), to.c_str()) == 0) return {};
    return std::unexpected(std::string(std::strerror(errno)));
}

std::expected<bool, std::string> publish_new_file(const fs::path& from, const fs::path& to) {
#if defined(__linux__) && defined(SYS_renameat2)
    constexpr unsigned rename_noreplace = 1;
    if (syscall(SYS_renameat2, AT_FDCWD, from.c_str(), AT_FDCWD, to.c_str(), rename_noreplace) == 0) return true;
    if (errno == EEXIST) return false;
    if (errno != ENOSYS && errno != EINVAL && errno != EOPNOTSUPP) return std::unexpected(system_message(errno));
#elif defined(__APPLE__) && defined(RENAME_EXCL)
    if (renamex_np(from.c_str(), to.c_str(), RENAME_EXCL) == 0) return true;
    if (errno == EEXIST) return false;
    if (errno != EINVAL && errno != EOPNOTSUPP && errno != ENOTSUP) return std::unexpected(system_message(errno));
#endif
    if (link(from.c_str(), to.c_str()) == 0) return true;  // caller removes the private staging directory
    if (errno == EEXIST) return false;
    return std::unexpected(system_message(errno));
}

std::expected<void, std::string> swap_in(const fs::path& target, const fs::path& staged, const fs::path& previous) {
    std::error_code ec;
    const bool had = fs::exists(target, ec);
    if (ec) return std::unexpected(ec.message());
    if (had) {
        // Keep the installed executable in place until the new one can replace
        // it in a single rename. SD cards may not support hard links.
        fs::path backup = previous;
        backup += ".tmp." + std::to_string(getpid());
        fs::create_hard_link(target, backup, ec);
        if (ec) {
            if (ec == std::errc::file_exists) return std::unexpected(ec.message());
            fs::copy_file(target, backup, ec);
            if (ec) {
                const auto why = ec.message();
                if (ec != std::errc::file_exists) fs::remove(backup, ec);
                return std::unexpected(why);
            }
        }
        if (auto kept = rename_over(backup, previous); !kept) {
            fs::remove(backup, ec);
            return kept;
        }
        // POSIX rename can succeed without removing the source when both names
        // already refer to the same inode, for example after an interrupted update.
        fs::remove(backup, ec);
    }
    return rename_over(staged, target);
}

std::string release_asset_suffix() {
#if defined(__APPLE__)
    return "macos.dmg";  // one for Apple silicon and Intel Macs
#elif defined(__aarch64__)
    return "linux-arm64.tar.gz";
#else
    return "linux-x86_64.tar.gz";
#endif
}

std::string_view executable_suffix() { return ""; }

std::string host_architecture() {
#if defined(__APPLE__)
    // The Mac's, not this process's (which may be Intel code under Rosetta).
    int arm64 = 0;
    size_t size = sizeof arm64;
    if (sysctlbyname("hw.optional.arm64", &arm64, &size, nullptr, 0) == 0 && arm64) return "arm64";
    return "x86_64";
#else
    struct utsname u{};
    const std::string machine = uname(&u) == 0 ? std::string(u.machine) : std::string();
    return machine == "aarch64" || machine == "arm64" ? "arm64" : machine;
#endif
}

bool claim_folder(const Kit& kit) {
    std::error_code ec;
    auto root = fs::canonical(kit.top, ec);
    if (ec) root = kit.top.lexically_normal();
    const std::string key = root.string();
    const std::string name = "launcher-" + sha256_hex(std::span(reinterpret_cast<const uint8_t*>(key.data()), key.size())).substr(0, 16) + ".lock";
    // Kept open (and locked) until the launcher ends.
    const std::string lock = (kit.user / name).string();
    int fd = open(lock.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0) fd = open(lock.c_str(), O_RDONLY | O_CLOEXEC);  // (root's, from a start with sudo: read is enough for a lock)
    // Only a lock held means a launcher open: a data folder on a drive that knows no locks (some network
    // drives), or one with no room for the file, had every start end with "already open".
    if (fd < 0 || flock(fd, LOCK_EX | LOCK_NB) == 0) return true;
    const bool held = errno == EWOULDBLOCK;
    close(fd);
    return !held;
}

bool on_network(const fs::path& path) {
#if defined(__APPLE__)
    struct statfs s{};
    return ::statfs(path.c_str(), &s) == 0 && !(s.f_flags & MNT_LOCAL);
#else
    struct statfs s{};
    if (::statfs(path.c_str(), &s) != 0) return false;
    // NFS, SMB, CIFS, SMB2, Ceph, AFS and 9P. (Not FUSE: a USB stick's NTFS is one too.)
    switch (static_cast<unsigned long>(s.f_type) & 0xFFFFFFFFul) {
        case 0x6969ul: case 0x517Bul: case 0xFF534D42ul: case 0xFE534D42ul: case 0x00C36400ul: case 0x5346414Ful: case 0x01021997ul: return true;
        default: return false;
    }
#endif
}

bool same_drive(const fs::path& a, const fs::path& b) {
    struct stat first{}, second{};
    return ::stat(a.c_str(), &first) == 0 && ::stat(b.c_str(), &second) == 0 && first.st_dev == second.st_dev;
}

std::int64_t awake_ms() {
#if defined(__APPLE__)
    return static_cast<std::int64_t>(clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1'000'000);  // (its steady clock counts the sleep)
#else
    // (Linux's steady clock stands still while the computer sleeps.)
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
#endif
}

#if defined(__APPLE__)
// caffeinate, macOS's own: it ends with this process (-w) if nothing ends it before.
StayAwake::StayAwake() {
    Command c;
    c.exe = "/usr/bin/caffeinate";
    c.args = {"-i", "-w", std::to_string(getpid())};
    c.build_tool = false;
    static_assert(sizeof(Process*) <= sizeof before_);
    if (auto started = Process::start(c)) before_ = reinterpret_cast<std::uintptr_t>(new Process(std::move(*started)));
}
StayAwake::~StayAwake() {
    if (!before_) return;
    Process* const process = reinterpret_cast<Process*>(static_cast<std::uintptr_t>(before_));
    process->terminate();
    process->wait();
    delete process;
}
#else
StayAwake::StayAwake() = default;
StayAwake::~StayAwake() = default;
#endif

bool bring_window_forward(const fs::path& exe) { return bring_forward(exe); }

std::string cpu_identity() {
    // The model and the instruction set extensions: -march=native follows them.
    struct utsname u{};
    std::string id = uname(&u) == 0 ? std::string(u.machine) : std::string("unknown");
#if defined(__APPLE__)
    char brand[256] = {};
    size_t size = sizeof brand - 1;
    if (sysctlbyname("machdep.cpu.brand_string", brand, &size, nullptr, 0) == 0) id += std::string(" ") + brand;
#else
    std::ifstream info("/proc/cpuinfo");
    std::string features;
    for (std::string line; std::getline(info, line);) {
        const auto value = [&] { return std::string(trim(std::string_view(line).substr(line.find(':') + 1))); };
        if (line.find(':') == std::string::npos) {
            if (!features.empty()) break;  // the first processor's block is enough
            continue;
        }
        if (line.starts_with("model name") || line.starts_with("CPU part") || line.starts_with("CPU implementer")) id += " " + value();
        if (line.starts_with("flags") || line.starts_with("Features")) features = value();
    }
    // (Only what a compiler writes instructions for: compiled_features says why.)
    features = compiled_features(features);
    if (!features.empty())
        id += " " + sha256_hex(std::span(reinterpret_cast<const uint8_t*>(features.data()), features.size())).substr(0, 16);
#endif
    return id;
}

// For a program of the system's own (curl, tar, xdg-open), started from Steam: Steam's older libraries,
// which its games get first, make some of them fail ("version `OPENSSL_3' not found"), and its overlay
// adds lines about itself to what they print. The libraries as they were before Steam, then.
Command for_system(Command c) {
#if defined(__linux__)
    if (steam_libraries(environment("LD_LIBRARY_PATH"))) c.environment.emplace_back("LD_LIBRARY_PATH", environment("SYSTEM_LD_LIBRARY_PATH"));
    if (environment("LD_PRELOAD").find("gameoverlayrenderer") != std::string::npos) c.environment.emplace_back("LD_PRELOAD", "");
#endif
    return c;
}

namespace {

// A program on PATH (or in the usual places), if any.
fs::path find_program(std::string_view name) {
    std::string path = environment("PATH");
    path += ":/usr/bin:/bin:/usr/local/bin";
    for (std::string_view rest = path; !rest.empty();) {
        const size_t end = std::min(rest.find(':'), rest.size());
        const std::string_view dir = rest.substr(0, end);
        rest.remove_prefix(std::min(end + 1, rest.size()));
        if (dir.empty()) continue;
        // A snap's curl can't write into the shared temporary folder or a hidden one: it ends well, and the
        // download isn't there. Its wget and tar are shut in the same way.
        if (dir.starts_with("/snap/") || dir.starts_with("/var/lib/snapd/")) continue;
        const fs::path p = fs::path(std::string(dir)) / std::string(name);
        if (access(p.c_str(), X_OK) == 0) return p;
    }
    return {};
}

// A folder of this process's own (mkdtemp: a new name, mode 0700), removed
// when the launcher ends. Files named after the process id in the shared
// temporary folder could be made first by another user of the computer, and
// curl writes into a file that is already there (the releases list, which
// names what to download, among them).
struct ScratchFolder {
    fs::path path;
    ScratchFolder() {
        std::error_code ec;
        std::string pattern = (fs::temp_directory_path(ec) / "qilin-launcher-XXXXXX").string();
        if (!ec && mkdtemp(pattern.data())) path = pattern;
    }
    ~ScratchFolder() {
        std::error_code ec;
        if (!path.empty()) fs::remove_all(path, ec);
    }
};

// Empty when no private folder can be made: transfer() then refuses to run.
fs::path scratch_file(std::string_view what) {
    static ScratchFolder folder;
    static std::atomic<unsigned> n{0};
    if (folder.path.empty()) return {};
    return folder.path / (std::to_string(n++) + "-" + std::string(what));
}

// curl (or wget) fetching `url` to `to`; `received` follows the file's size.
// `resume`: go on from what `to` already holds. `lost`: set where the connection failed
// (another try may get further), not the server's or the drive's no. `waiting`: cleared once more has come.
std::expected<void, std::string> transfer(const std::string& url, const std::vector<std::string>& headers, const fs::path& to,
                                          std::atomic<std::uint64_t>* received, const std::atomic<bool>* cancel, bool resume = false,
                                          bool* lost = nullptr, std::atomic<bool>* waiting = nullptr) {
    if (cancel && cancel->load()) return std::unexpected("stopped");
    if (!url.starts_with("https://")) return std::unexpected("not an https address: " + url);
    const fs::path errors = scratch_file("errors.txt");
    if (errors.empty() || to.empty()) return std::unexpected(std::string("can't make a private temporary folder to download into"));
    bool by_wget = false;
    Command c;
    c.build_tool = false;
    c.out = errors;
    if (const fs::path curl = find_program("curl"); !curl.empty()) {
        c.exe = curl;
        c.args = {"--fail", "--silent", "--show-error", "--location", "--proto", "=https", "--proto-redir", "=https",
                  "--connect-timeout", "15",
                  // (A download's tries are download()'s: curl's own first cut off what this one has brought.)
                  "--retry", received ? "0" : "2",
                  // A connection that stalls (Wi-Fi gone, a half-open proxy) ends after a minute with no
                  // data, as wget's --timeout and WinHTTP's receive timeout do: curl itself waits forever.
                  "--speed-limit", "1", "--speed-time", "60", "--user-agent", "QilinRecomp-launcher", "--output", to.string()};
        for (const std::string& h : headers) c.args.insert(c.args.end(), {"--header", h});
        if (resume) c.args.insert(c.args.end(), {"--continue-at", "-"});
    } else if (const fs::path wget = find_program("wget"); !wget.empty()) {
        // wget's --https-only holds only for recursive downloads: it follows a redirect to
        // http. With --server-response it writes each answer's headers (two spaces in), and
        // a Location that isn't https refuses the result below, as curl's --proto-redir does.
        by_wget = true;
        c.exe = wget;
        c.args = {"--no-verbose", "--server-response", "--timeout=30", "--tries=3", "--user-agent=QilinRecomp-launcher",
                  "--output-document=" + to.string()};
        for (const std::string& h : headers) c.args.push_back("--header=" + h);
        if (resume) c.args.emplace_back("--continue");
    } else {
        return std::unexpected(std::string("this system has neither curl nor wget to download with (install curl)"));
    }
    c.args.push_back(url);
    std::error_code there;
    const auto before = resume ? fs::file_size(to, there) : 0;
    auto p = Process::start(for_system(c));
    if (!p) return std::unexpected(p.error());
    while (p->running()) {
        if (cancel && *cancel) {
            p->terminate();
            p->wait();
            std::error_code ec;
            fs::remove(errors, ec);
            return std::unexpected(std::string("stopped"));
        }
        if (received) {
            std::error_code ec;
            const auto size = fs::file_size(to, ec);
            if (!ec) *received = size;
            if (!ec && waiting && size > before) *waiting = false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    const unsigned long code = p->wait();
    std::string said = std::string(trim(read_file(errors).value_or("")));
    std::error_code ec;
    fs::remove(errors, ec);
    if (by_wget) {
        // The headers out of what is said; any redirect that left https refuses the download.
        std::string kept;
        bool insecure = false;
        for (std::string_view rest = said; !rest.empty();) {
            const size_t end = std::min(rest.find('\n'), rest.size());
            const std::string_view line = rest.substr(0, end);
            rest.remove_prefix(std::min(end + 1, rest.size()));
            if (!line.starts_with("  ")) {
                kept += std::string(line) + "\n";
                continue;
            }
            const std::string_view header = trim(line);
            if (header.size() > 9 && std::equal(header.begin(), header.begin() + 9, "location:", [](char a, char b) {
                    return (a >= 'A' && a <= 'Z' ? char(a - 'A' + 'a') : a) == b;
                })) {
                const std::string_view where = trim(header.substr(9));
                if (!where.starts_with("https://") && !where.starts_with("/")) insecure = true;
            }
        }
        said = std::string(trim(kept));
        if (insecure) {
            fs::remove(to, ec);
            return std::unexpected(std::string("the server sent the download to an address that isn't https: refused"));
        }
    }
    if (code == 0) {
        if (received) {
            const auto size = fs::file_size(to, ec);  // (uintmax_t)-1 on an error: never a count
            if (ec) return std::unexpected("the download can't be found after it finished (" + ec.message() + ")");
            *received = size;
        }
        return {};
    }
    // The HTTP status as curl (--fail: "returned error: 403") and wget ("ERROR 403: Forbidden")
    // say it: any other number in the text (a port, milliseconds, bytes left) said "too many
    // requests" for a dropped connection.
    const auto status = [&](std::string_view number) {
        return said.find("error: " + std::string(number)) != std::string::npos || said.find("ERROR " + std::string(number)) != std::string::npos;
    };
    if (lost) {
        const bool trouble = said.find("error: 5") != std::string::npos || said.find("ERROR 5") != std::string::npos;
        if (by_wget) *lost = code == 4 || (code == 8 && trouble);  // (4: a network failure; 8: the server's answer)
        // curl's numbers for no name, no connection, a part, a timeout, a failed handshake, nothing or a broken line; 22: the server's answer.
        else *lost = code == 22 ? trouble
                                : std::ranges::any_of(std::array<unsigned long, 11>{5, 6, 7, 16, 18, 28, 33, 35, 52, 55, 56},
                                                      [&](unsigned long one) { return one == code; });
        if (!by_wget && code == 33) fs::remove(to, ec);  // (a server that can't go on in the middle: from its start)
    }
    if (code == (by_wget ? 3ul : 23ul)) return std::unexpected(std::string("can't write the download (is the drive full?)"));
    if (status("403") || status("429")) {
        // GitHub's limit for addresses that ask too often; another server (Dolphin's) refusing is its own.
        const std::string_view host = std::string_view(url).substr(8, std::string_view(url).find_first_of("/:?#", 8) - 8);
        if (host == "github.com" || host.ends_with(".github.com") || host.ends_with(".githubusercontent.com"))
            return std::unexpected(std::string("GitHub is turning away too many requests just now: try again in an hour"));
        return std::unexpected(std::string("the server turned the request away (") + (status("403") ? "403" : "429") + "): try again later");
    }
    std::string lower_said = said;
    for (char& ch : lower_said)
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    // curl's "Could not resolve host", "Failed to connect", "Connection timed out"; wget's "unable to resolve",
    // "failed: Connection refused". Not every word "connect": curl's "SSL_connect" and "Connection reset by
    // peer" are a secure connection or a server failing, not this computer being offline.
    for (const char* offline : {"could not resolve", "couldn't resolve", "unable to resolve", "failed to connect", "connection timed out",
                                "connection refused", "network is unreachable", "temporary failure in name resolution"})
        if (lower_said.find(offline) != std::string::npos)
            return std::unexpected(std::string("can't reach the server (is this computer online?)"));
    return std::unexpected(said.empty() ? describe_exit(code) : said);
}

// Starts a program that hands something over and ends: waited for on a thread
// of its own, so it doesn't stay behind as a zombie until the launcher ends.
std::expected<void, std::string> start_and_leave(const Command& c) {
    auto started = Process::start(for_system(c));
    if (!started) return std::unexpected(started.error());
    std::thread([process = std::move(*started)]() mutable { (void)process.wait(); }).detach();
    return {};
}

}  // namespace

std::expected<std::string, std::string> fetch_text(const std::string& url, const std::vector<std::string>& headers, const std::atomic<bool>* cancel) {
    const fs::path file = scratch_file("answer.txt");
    auto got = transfer(url, headers, file, nullptr, cancel);
    auto text = got ? read_file(file, kMaxFetchedTextBytes) : std::expected<std::string, std::string>(std::unexpected(got.error()));
    std::error_code ec;
    fs::remove(file, ec);
    return text;
}

std::expected<void, std::string> download(const std::string& url, const fs::path& to, std::atomic<std::uint64_t>& received,
                                          const std::atomic<bool>& cancel, std::atomic<bool>* waiting) {
    const auto size = [&]() -> std::uint64_t {
        std::error_code ec;
        const auto bytes = fs::file_size(to, ec);
        return ec ? 0 : bytes;
    };
    DownloadTries tries;
    for (bool resume = false;; resume = size() > 0) {
        bool lost = false;
        auto got = transfer(url, {}, to, &received, &cancel, resume, &lost, waiting);
        if (got || cancel || !lost) return got;
        // A connection broken on the way: the rest is asked for.
        const auto wait = tries.again(size(), awake_ms());
        if (!wait) return got;
        if (waiting) *waiting = true;
        for (std::int64_t passed = 0; passed < *wait && !cancel; passed += 100) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
}

std::expected<void, std::string> unpack(const fs::path& archive, const fs::path& into, const fs::path& log,
                                        const std::atomic<bool>* cancel) {
    if (cancel && cancel->load()) return std::unexpected("stopped");
    const std::string name = archive.filename().string();
    std::error_code ec;
    fs::create_directories(into, ec);
    if (name.ends_with(".dmg")) {
#if defined(__APPLE__)
        // Mounted read-only and out of sight, its contents copied, unmounted. Its
        // mount point is made for it alone (mkdtemp), mounted-XXXXXX beside
        // `into`: never a folder already there, or a volume an earlier try left
        // mounted (update.cpp keeps a staging folder holding one).
        std::string pattern = (into.parent_path() / "mounted-XXXXXX").string();
        if (!mkdtemp(pattern.data())) return std::unexpected("can't make a mount point for the disk image (" + std::string(std::strerror(errno)) + ")");
        const fs::path mount = pattern;
        auto attached = run(tool("/usr/bin/hdiutil", {"attach", "-nobrowse", "-readonly", "-noautoopen", "-mountpoint", mount.string(), archive.string()},
                                 into, log));
        if (!attached || *attached != 0) {
            // A partially successful attach may still occupy the mount point.
            // Remove it only if it is an empty, unmounted directory.
            fs::remove(mount, ec);
            return std::unexpected("the disk image can't be opened (" + (attached ? describe_exit(*attached) : attached.error()) + ")");
        }
        std::expected<void, std::string> result;
        int apps = 0;
        for (fs::directory_iterator it(mount, ec), end; !ec && it != end; it.increment(ec)) {
            if (it->path().extension() != ".app") continue;
            ++apps;
            Command copy = tool("/usr/bin/ditto", {it->path().string(), (into / it->path().filename()).string()}, into, log);
            copy.append = true;
            const auto copied = run(copy, cancel);
            if (!copied || *copied != 0) {
                result = std::unexpected(copied ? std::string("copying from the disk image failed") : copied.error());
                break;
            }
        }
        if (ec) result = std::unexpected("the disk image can't be read (" + ec.message() + ")");
        else if (result && apps == 0) result = std::unexpected(std::string("the disk image holds no app"));
        // Not a build tool: a Stop (stop_build_tools) must not cut the detach short.
        Command detach = tool("/usr/bin/hdiutil", {"detach", mount.string(), "-force"}, into, log);
        detach.append = true;
        detach.build_tool = false;
        const auto detached = run(detach);
        if (!detached || *detached != 0)
            return std::unexpected("the disk image can't be detached (" + (detached ? describe_exit(*detached) : detached.error()) + ")");
        fs::remove(mount, ec);
        if (ec) return std::unexpected("the disk image mount folder can't be removed (" + ec.message() + ")");
        if (cancel && cancel->load()) return std::unexpected("stopped");
        return result;
#else
        return std::unexpected(std::string("a .dmg is a macOS download"));
#endif
    }
    const fs::path tar = find_program("tar");
    if (tar.empty()) return std::unexpected(std::string("this system has no tar to unpack it"));
    const auto code = run(for_system(tool(tar, {name.ends_with(".tar") ? "-xf" : "-xzf", archive.string(), "-C", into.string()}, into, log)), cancel);
    if (!code) return std::unexpected(code.error());
    if (*code != 0) return std::unexpected(describe_exit(*code));
    return {};
}

std::expected<void, std::string> pack_staged(const fs::path& archive, const fs::path& from) {
    const fs::path tar = find_program("tar");
    if (tar.empty()) return std::unexpected(std::string("This system has no tar."));
    // The account's name stays out of it: a crash report is sent to others.
    const auto code = run(for_system(tool(tar, {"--numeric-owner", archive.extension() == ".tar" ? "-cf" : "-czf",
                                                show(archive.lexically_relative(from)), "."}, from, {})));
    if (!code) return std::unexpected(code.error());
    if (*code != 0) return std::unexpected(describe_exit(*code));
    return {};
}

std::uint64_t available_memory() {
#if defined(__APPLE__)
    // macOS keeps free memory low on purpose (its cache gives it back): half
    // of what the Mac has is what a build can count on.
    uint64_t total = 0;
    size_t size = sizeof total;
    return sysctlbyname("hw.memsize", &total, &size, nullptr, 0) == 0 ? total / 2 : 0;
#else
    std::ifstream info("/proc/meminfo");
    for (std::string line; std::getline(info, line);)
        if (line.starts_with("MemAvailable:")) return std::strtoull(line.c_str() + 13, nullptr, 10) * 1024;  // kB
    return 0;
#endif
}

std::expected<void, std::string> open_with_system(const fs::path& path) {
    std::error_code ec;
    if (!fs::exists(path, ec)) return std::unexpected("there is no " + show(path) + " yet");
    Command c;
    c.build_tool = false;
#if defined(__APPLE__)
    c.exe = "/usr/bin/open";
#else
    c.exe = find_program("xdg-open");
    if (c.exe.empty()) return std::unexpected("this desktop has no xdg-open to open " + show(path) + " with (it is in " + show(path.parent_path()) + ")");
#endif
    c.args = {path.string()};
    return start_and_leave(c);
}

#if defined(__linux__)
bool system_high_contrast() {
    // GNOME's setting and that of the desktops made from it. Asked once: it is a program to run.
    static const bool on = [] {
        const std::string desktop = environment("XDG_CURRENT_DESKTOP");
        if (std::ranges::none_of(std::array<std::string_view, 4>{"GNOME", "Unity", "Cinnamon", "Budgie"},
                                 [&](std::string_view name) { return desktop.find(name) != std::string::npos; }))
            return false;
        const fs::path gsettings = find_program("gsettings"), said = scratch_file("contrast.txt");
        if (gsettings.empty() || said.empty()) return false;
        Command c = tool(gsettings, {"get", "org.gnome.desktop.a11y.interface", "high-contrast"}, {}, said);
        c.build_tool = false;
        const auto code = run(for_system(c));
        return code && *code == 0 && trim(read_file(said).value_or("")) == "true";
    }();
    return on;
}

fs::path system_interface_font() {
    const fs::path match = find_program("fc-match"), said = scratch_file("font.txt");
    if (match.empty() || said.empty()) return {};
    Command c = tool(match, {"--format=%{file}", "sans-serif:lang=en"}, {}, said);
    c.build_tool = false;
    if (const auto code = run(for_system(c)); !code || *code != 0) return {};
    const fs::path font{std::string(trim(read_file(said).value_or("")))};
    std::error_code ec;
    // (What Dear ImGui's reader takes; a Type 1 or bitmap font isn't.)
    const std::string kind = font.extension().string();
    return (kind == ".ttf" || kind == ".ttc") && fs::is_regular_file(font, ec) ? font : fs::path();
}

bool steam_adds_games() { return !find_program("steamos-add-to-steam").empty(); }

std::expected<void, std::string> add_to_steam(const fs::path& entry) {
    Command c;
    c.build_tool = false;
    c.exe = find_program("steamos-add-to-steam");
    if (c.exe.empty()) return std::unexpected(std::string("this system has no steamos-add-to-steam"));
    c.args = {entry.string()};
    return start_and_leave(c);
}
#endif

}  // namespace qilin::launcher
