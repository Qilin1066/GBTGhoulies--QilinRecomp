// See kept_report.hpp.
#include "kept_report.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstring>
#include <mutex>
#include <system_error>

#include "build_line.hpp"
#include "fatal.hpp"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

namespace qilin::host::kept_report {
namespace {

#if defined(_WIN32)
using File = HANDLE;
const File kNone = INVALID_HANDLE_VALUE;
File make(const std::filesystem::path::value_type* name) {
    return CreateFileW(name, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
}
void put(File f, std::string_view text) {
    DWORD written = 0;
    WriteFile(f, text.data(), DWORD(text.size()), &written, nullptr);
}
void shut(File f) { CloseHandle(f); }
#else
using File = int;
constexpr File kNone = -1;
File make(const std::filesystem::path::value_type* name) { return open(name, O_WRONLY | O_CREAT | O_TRUNC | O_APPEND | O_CLOEXEC, 0644); }
void put(File f, std::string_view text) { [[maybe_unused]] const ssize_t written = write(f, text.data(), text.size()); }
void shut(File f) { close(f); }
#endif

std::atomic<const std::filesystem::path*> g_name{nullptr};  // never freed: a handler reads it
std::atomic<bool> g_crashed{false};
std::atomic<File> g_file{kNone};

struct Line {
    char text[4000];
    std::atomic<size_t> size{0};
};
Line g_facts[size_t(Fact::Count)];

std::mutex g_freeze_mutex;
bool g_frozen = false;

bool begin_file(const std::filesystem::path* name) {
    if (!name) return false;
    const File f = make(name->c_str());
    if (f == kNone) return false;
    if (const File before = g_file.exchange(f); before != kNone) shut(before);
    add({g_build_line, g_build_line_size});
    add("\n");
    for (const Line& l : g_facts)
        if (const size_t n = l.size.load()) add({l.text, n}), add("\n");
    return true;
}

}  // namespace

void keep_in(const std::filesystem::path& file) { g_name = new std::filesystem::path(file); }

void fact(Fact which, std::string_view line) {
    Line& l = g_facts[size_t(which)];
    const size_t n = std::min(line.size(), sizeof l.text);
    l.size = 0;
    std::memcpy(l.text, line.data(), n);
    l.size = n;
}

void begin() {
    if (g_leaving.load() >= 0 || g_crashed.exchange(true)) return;
    begin_file(g_name.load());
}

void add(std::string_view text) {
    if (const File f = g_file.load(); f != kNone && !text.empty()) put(f, text);
}

void begin_freeze() {
    const std::lock_guard lock(g_freeze_mutex);
    if (g_leaving.load() >= 0 || g_crashed.load() || (!g_name.load() && !g_keep_stop_hook)) return;
    g_frozen = true;
    if (g_name.load()) begin_file(g_name.load());
    else keep_stop(kFroze.data(), kFroze.size());  // (iPadOS: its log is kept, a word that it froze is all the next start needs)
}

void end_freeze() {
    const std::lock_guard lock(g_freeze_mutex);
    if (!g_frozen || g_crashed.load()) return;
    g_frozen = false;
    if (!g_name.load()) return keep_stop("", 0);
    if (const File f = g_file.exchange(kNone); f != kNone) shut(f);
    std::error_code ec;
    std::filesystem::remove(*g_name.load(), ec);
}

bool stopped(const std::filesystem::path& to, std::string_view report) {
    const std::lock_guard lock(g_freeze_mutex);
    if (g_leaving.load() >= 0 || g_crashed.exchange(true)) return false;
    // (A freeze's, or an earlier run's not told of yet: this is the newer end.)
    if (const File f = g_file.exchange(kNone); f != kNone) shut(f);
    std::error_code ec;
    if (g_name.load()) std::filesystem::remove(*g_name.load(), ec);
    if (!begin_file(&to)) return false;
    add(report);
    if (const File f = g_file.exchange(kNone); f != kNone) shut(f);
    return true;
}

std::optional<int64_t> take(const std::filesystem::path& file, const std::filesystem::path& to) {
    using std::chrono::duration_cast, std::chrono::seconds;
    std::error_code ec;
    const auto written = std::filesystem::last_write_time(file, ec);
    if (ec) return std::nullopt;
    // (By the distance from now: the file clock's epoch differs between the libraries.)
    const auto ago = duration_cast<seconds>(std::filesystem::file_time_type::clock::now() - written);
    std::filesystem::rename(file, to, ec);
    if (ec) return std::nullopt;
    return duration_cast<seconds>(std::chrono::system_clock::now().time_since_epoch()).count() - ago.count();
}

}  // namespace qilin::host::kept_report
