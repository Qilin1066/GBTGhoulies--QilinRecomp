// What qilin_run does around the game itself (see start_up.hpp).
//
// Runtime code: no std::format.
#include "start_up.hpp"

#include <SDL3/SDL_cpuinfo.h>
#include <SDL3/SDL_init.h>
#include <SDL3/SDL_locale.h>
#include <SDL3/SDL_messagebox.h>
#include <SDL3/SDL_power.h>
#include <SDL3/SDL_stdinc.h>
#include <SDL3/SDL_video.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <map>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include "../../../tools/player-kit/launcher/bring_forward.hpp"
#include "../../../tools/player-kit/launcher/profile_redaction.hpp"
#include "build_line.hpp"
#include "crypto.hpp"
#include "disc_image.hpp"
#include "fatal.hpp"
#include "file_store.hpp"
#include "gfx/vulkan_layers.hpp"
#include "host.hpp"
#include "kept_report.hpp"
#include "menu_text.hpp"
#include "path.hpp"
#include "saves.hpp"
#include "sched.hpp"
#include "session_end.hpp"
#include "strf.hpp"
#include "trouble.hpp"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <sys/sysctl.h>
#else
#include <sys/utsname.h>
#endif
#endif

namespace qilin::host {
namespace fs = std::filesystem;
namespace saves = platform::saves;
namespace {

constexpr const char* kTitle = "Grabbed by the Ghoulies";

ui::Lang g_box_lang = ui::Lang::English;
bool g_box_lang_known = false;  // set_box_language was called

constexpr const char* kNewReport = "crash-new.txt";
constexpr const char* kReport = "crash-report.txt";

// The start being watched (watch_start).
bool g_start_box = false;
fs::path& start_data() {
    static fs::path* p = new fs::path;  // (a stop can come as the process ends)
    return *p;
}

// Whether the log goes to a file, as the launcher has it, which shows its end
// itself; and whether the program was double-clicked, nobody seeing the log.
[[maybe_unused]] bool log_in_file() {  // (not asked on phones)
#if defined(_WIN32)
    return GetFileType(GetStdHandle(STD_ERROR_HANDLE)) == FILE_TYPE_DISK;
#else
    struct stat s{};
    return fstat(2, &s) == 0 && S_ISREG(s.st_mode);
#endif
}
bool double_clicked() {
#if defined(_WIN32)
    DWORD both[2];  // (a console made for this program alone goes with it)
    return GetFileType(GetStdHandle(STD_ERROR_HANDLE)) == FILE_TYPE_CHAR && GetConsoleProcessList(both, 2) == 1;
#else
    struct stat s{};
    return !isatty(0) && !isatty(2) && !(fstat(2, &s) == 0 && (S_ISREG(s.st_mode) || S_ISFIFO(s.st_mode)));
#endif
}

// `english` is a phrase of ui/menu_phrases.inc, {0}, {1} ... its values: the
// log has it in English, the box in the player's language.
void tell(bool box, const char* english, std::initializer_list<std::string_view> values) {
    std::fprintf(stderr, "qilin_run: %s\n", log_text(ui::fill(english, values)).c_str());
    if (box) SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_WARNING, kTitle, ui::fill(ui::translated(g_box_lang, english), values).c_str(), nullptr);
}

std::string date(int64_t time) {
    const std::time_t t = std::time_t(time);
    std::tm when{};
#if defined(_WIN32)
    const bool dated = localtime_s(&when, &t) == 0;
#else
    const bool dated = localtime_r(&t, &when) != nullptr;
#endif
    // (Windows has no local time before 1970, a file's time some copiers
    // leave, and its strftime ends the program given what comes back.)
    if (!dated) return "(no date)";
    char text[32];
    std::strftime(text, sizeof text, "%Y-%m-%d %H:%M", &when);
    return text;
}

// The saves that are in `data` copied to the backups, then `files` put in
// their place. The first failure stops it, the saves as they were.
// `from`, the backup they came from, stays however many there are.
bool put_back(const fs::path& data, const fs::path& folder, const std::vector<saves::File>& files, const fs::path& from, std::string* why) {
    std::vector<saves::File> now;
    if (!saves::collect(data / "partition1", now, why)) return false;
    fs::path made;
    if (!saves::back_up(folder, now, saves::kKeepBackups, &made, why, from)) return false;
    if (!made.empty()) std::printf("qilin_run: the saves as they were are kept in %s\n", log_path(made).c_str());
    return saves::restore(data / "partition1", files, why);
}

// The folders of the saves in `files` the game would call damaged for their
// signature: the console signs progress.xsv with a key of its own (its last 20
// bytes: HMAC-SHA1 of the rest), every copy of the runtime with zeros
// (kernel_crypto.cpp). One that's empty or full of zeros isn't of these.
std::vector<std::string> signed_elsewhere(const std::vector<saves::File>& files) {
    std::vector<std::string> folders;
    for (const saves::File& f : files) {
        const std::string_view name = f.name;
        constexpr std::string_view kProgress = "/progress.xsv";
        if (!name.ends_with(kProgress) || f.bytes.size() <= 20 || f.bytes.find_first_not_of('\0') == std::string::npos) continue;
        const std::string_view folder = name.substr(0, name.size() - kProgress.size());
        const auto* bytes = reinterpret_cast<const uint8_t*>(f.bytes.data());
        const size_t body = f.bytes.size() - 20;
        constexpr std::array<uint8_t, 16> kKey{};
        const std::array<uint8_t, 20> ours = hmac_sha1(kKey.data(), kKey.size(), bytes, body);
        if (!std::equal(ours.begin(), ours.end(), bytes + body)) folders.emplace_back(folder.substr(folder.find_last_of('/') + 1));
    }
    return folders;
}
constexpr const char* kSignedElsewhere = "signed by a console or an emulator, or changed since: the game calls it damaged";

#if defined(__linux__)
// The value after `key` and its ':' or '=' in a system's text file, unquoted.
std::string line_of(const char* file, std::string_view key) {
    std::ifstream in(file);
    for (std::string line; std::getline(in, line);) {
        if (!line.starts_with(key)) continue;
        const size_t at = line.find_first_of(":=");
        if (at == std::string::npos) continue;
        std::string value = line.substr(at + 1);
        std::erase(value, '"');
        const size_t first = value.find_first_not_of(" \t");
        return first == std::string::npos ? std::string() : value.substr(first);
    }
    return {};
}
#elif defined(__APPLE__)
std::string sysctl_text(const char* name) {
    char text[256];
    size_t size = sizeof text;
    return sysctlbyname(name, text, &size, nullptr, 0) == 0 && size ? std::string(text, size - 1) : std::string();
}
#endif

std::string system_name() {
#if defined(_WIN32)
    const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    const auto entry = [&](const char* name) { return ntdll ? reinterpret_cast<void*>(GetProcAddress(ntdll, name)) : nullptr; };
    using GetVersion = LONG(WINAPI*)(OSVERSIONINFOW*);
    using WineVersion = const char*(__cdecl*)();
    OSVERSIONINFOW v{};
    v.dwOSVersionInfoSize = sizeof v;
    std::string name = "Windows";
    // (Not GetVersionEx, which answers Windows 8 to a program with no manifest for a later one.)
    if (const auto get = reinterpret_cast<GetVersion>(entry("RtlGetVersion")); get && get(&v) == 0)
        name = strf("Windows %lu.%lu.%lu", v.dwMajorVersion, v.dwMinorVersion, v.dwBuildNumber);
    if (const auto wine = reinterpret_cast<WineVersion>(entry("wine_get_version"))) name += strf(" (Wine %s)", wine());
    return name;
#elif defined(__APPLE__)
    return std::string(kBuildSystem) + " " + sysctl_text("kern.osproductversion");
#else
    utsname u{};
    const std::string kernel = uname(&u) == 0 ? std::string(u.sysname) + " " + u.release : std::string("Linux");
    const std::string name = line_of("/etc/os-release", "PRETTY_NAME=");
    return name.empty() ? kernel : name + " (" + kernel + ")";
#endif
}

std::string processor_name() {
#if defined(_WIN32)
    wchar_t text[128] = L"";
    DWORD size = sizeof text;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", L"ProcessorNameString", RRF_RT_REG_SZ, nullptr, text,
                     &size) != ERROR_SUCCESS)
        return "unknown processor";
    std::string name;
    for (const wchar_t* p = text; *p; ++p) name += *p < 0x80 ? char(*p) : '?';
    return name;
#elif defined(__APPLE__)
    const std::string name = sysctl_text("machdep.cpu.brand_string");
    return name.empty() ? "unknown processor" : name;
#else
    std::string name = line_of("/proc/cpuinfo", "model name");
    if (name.empty()) name = line_of("/proc/cpuinfo", "Hardware");
    return name.empty() ? "unknown processor" : name;
#endif
}

// ---- The start under way: "starting.txt", with how many starts before it
// never came to a picture. Gone with kStartedFrames shown, or as the run ends in order.
fs::path& start_mark() {
    static fs::path* p = new fs::path;  // (read as the process ends)
    return *p;
}
std::atomic<bool> g_start_marked{false};
void start_done() {
    if (!g_start_marked.exchange(false)) return;
    std::error_code ec;
    fs::remove(start_mark(), ec);
}

const std::chrono::steady_clock::time_point g_started = std::chrono::steady_clock::now();
void run_ended() {
    start_done();
    kept_report::end_freeze();
    const long long s = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - g_started).count();
    std::printf("qilin_run: ended after %lld:%02lld:%02lld, %llu frames\n", s / 3600, s / 60 % 60, s % 60,
                static_cast<unsigned long long>(frames_shown()));
}

}  // namespace

std::string_view nearest_option(std::string_view given, std::span<const char* const> known) {
    std::string_view best;
    size_t least = 3;  // two slips at most
    for (const std::string_view name : known) {
        std::vector<size_t> row(name.size() + 1);
        for (size_t k = 0; k < row.size(); ++k) row[k] = k;
        for (size_t i = 0; i < given.size(); ++i) {
            size_t diagonal = row[0];
            row[0] = i + 1;
            for (size_t k = 0; k < name.size(); ++k) {
                const size_t above = row[k + 1];
                row[k + 1] = std::min({above + 1, row[k] + 1, diagonal + (given[i] == name[k] ? 0 : 1)});
                diagonal = above;
            }
        }
        if (row.back() < least) least = row.back(), best = name;
    }
    return best;
}

std::string log_text(std::string text) {
    static const ProfileRedaction& redaction = *new ProfileRedaction;  // (the backup's thread may log as the process ends)
    redaction.redact(text);
    return text;
}
std::string log_path(const fs::path& path) { return log_text(utf8_path(path)); }

int run_saves_command(const SavesCommand& command, const fs::path& data) {
    using What = SavesCommand::What;
    const auto fail = [](const std::string& why) {
        std::fprintf(stderr, "qilin_run: %s\n", why.c_str());
        return 1;
    };
    std::error_code ec;
    const bool writes = command.what == What::Import || command.what == What::Restore;
    if (!fs::is_directory(data, ec)) {
        if (!writes) return fail("there are no saves: the data folder " + utf8_path(data) + " isn't there");
        fs::create_directories(data, ec);
        if (ec) return fail("the data folder " + utf8_path(data) + " can't be made: " + ec.message());
    }
    // (The settings only for the backups' folder: none written where there are none.)
    std::string text;
    std::vector<std::string> warnings;
    platform::read_file(platform::settings_file(data), text);
    const fs::path folder = saves::backup_folder(data, platform::parse_settings(text, warnings).backup_folder);
    std::string why;
    std::vector<saves::File> files;
    if (!writes && !saves::collect(data / "partition1", files, &why)) return fail("the saves can't be read: " + why);
    if (command.what == What::List) {
        const auto show = [](const std::vector<saves::File>& of, const char* indent) {
            const std::vector<std::string> foreign = signed_elsewhere(of);
            for (const saves::Save& s : saves::list(of)) {
                const std::string trouble = !s.trouble.empty() ? "  - damaged: " + s.trouble
                                            : std::ranges::count(foreign, s.folder) ? std::string("  - ") + kSignedElsewhere : std::string();
                std::printf("%s%s  %s  %s%s\n", indent, s.folder.c_str(), date(s.time).c_str(), s.name.empty() ? "(no name)" : s.name.c_str(), trouble.c_str());
            }
        };
        std::printf("Saves in %s:\n", utf8_path(data).c_str());
        show(files, "  ");
        if (saves::list(files).empty()) std::printf("  none\n");
        const std::vector<saves::Backup> backups = saves::backups(folder);
        std::printf("Backups in %s (--restore-saves N puts one back):\n", utf8_path(folder).c_str());
        for (size_t k = 0; k < backups.size(); ++k) {
            const auto held = saves::open(backups[k].file, &why);
            std::printf("  %zu: %s%s%s\n", k + 1, backups[k].when.c_str(), held ? "" : "  - can't be used: ", held ? "" : why.c_str());
            if (held) show(*held, "       ");
        }
        if (backups.empty()) std::printf("  none\n");
        return 0;
    }
    if (command.what == What::Export) {
        if (saves::list(files).empty()) return fail("there are no saves in " + utf8_path(data));
        fs::path to = native_path(command.value);
        if (fs::is_directory(to, ec)) to /= "ghoulies-saves.zip";
        if (fs::exists(to, ec)) return fail(utf8_path(to) + " is there already: give another name");
        if (!platform::atomic_create(to, saves::pack(files))) return fail(utf8_path(to) + " can't be written");
        std::printf("%zu saves written to %s (--import-saves takes it on another computer)\n", saves::list(files).size(), utf8_path(to).c_str());
        return 0;
    }
    fs::path from = native_path(command.value);
    if (command.what == What::Restore) {
        size_t n = 0;
        const std::string& v = command.value;
        if (const auto [end, error] = std::from_chars(v.data(), v.data() + v.size(), n); error == std::errc{} && end == v.data() + v.size()) {
            const std::vector<saves::Backup> backups = saves::backups(folder);
            if (!n || n > backups.size()) return fail(strf("there's no backup %zu: --list-saves shows them", n));
            from = backups[n - 1].file;
        }
    }
    const auto put = saves::open(from, &why);
    if (!put) return fail(utf8_path(from) + " can't be used: " + why);
    // A console's saves went in without a word, and the game then showed each as damaged.
    const std::vector<std::string> foreign = signed_elsewhere(*put);
    const std::vector<saves::Save> given = saves::list(*put);
    if (command.what == What::Import && !given.empty() && std::ranges::all_of(given, [&](const saves::Save& s) { return std::ranges::count(foreign, s.folder) > 0; }))
        return fail("the saves in " + utf8_path(from) + " are from a console or an emulator, which sign them with a key of their own, or were changed: "
                    "the game would call them damaged. Your saves are left as they were");
    if (!platform::lock_folder(data, "qilin_run.lock", 0)) return fail("the game is running: close it first");
    if (!put_back(data, folder, *put, from, &why)) return fail("the saves are left as they were: " + why);
    // One asked for earlier in the menu, for the next start, would undo this one there; and one begun.
    saves::cancel_restore(data);
    saves::end_restore(data);
    std::printf("Put in place from %s:\n", utf8_path(from).c_str());
    for (const saves::Save& s : given)
        std::printf("  %s  %s%s%s\n", s.folder.c_str(), s.name.c_str(), std::ranges::count(foreign, s.folder) ? "  - " : "",
                    std::ranges::count(foreign, s.folder) ? kSignedElsewhere : "");
    return 0;
}

bool bring_running_game_forward() {
#if defined(_WIN32)
    std::wstring own(32768, L'\0');
    const DWORD size = GetModuleFileNameW(nullptr, own.data(), DWORD(own.size()));
    if (!size || size >= own.size()) return false;
    own.resize(size);
    return bring_forward(own);
#else
    return bring_forward("/proc/self/exe");
#endif
}

#if defined(_WIN32)
// Ctrl+C, the console window closed: the game ends as with its own window's
// close button, the settings and saves written and the controller's motors at
// rest. Both ended the process where it stood.
static void ask_to_quit() {
    SDL_Event quit{};
    quit.type = SDL_EVENT_QUIT;
    SDL_PushEvent(&quit);
}
constexpr std::chrono::milliseconds kLastSeconds{4800};  // of the 5 s the system gives
static BOOL WINAPI on_console_event(DWORD event) {
    const bool key = event == CTRL_C_EVENT || event == CTRL_BREAK_EVENT;
    if (!key) session_ends();
    ask_to_quit();
    // As this returns Windows ends the process, but for the two keys.
    if (!key) Sleep(DWORD(kLastSeconds.count()));
    return TRUE;
}
#endif

void come_forward_when_asked() {
    close_with_the_terminal();
#if defined(_WIN32)
    SetConsoleCtrlHandler(on_console_event, TRUE);
    watch_session_end(ask_to_quit, kLastSeconds);
#endif
    raise_when_asked([] {
        // (On the main thread, as it next looks at its events.)
        SDL_RunOnMainThread([](void*) {
            int count = 0;
            SDL_Window** const windows = SDL_GetWindows(&count);
            for (int k = 0; windows && k < count; ++k) {
                const SDL_WindowFlags flags = SDL_GetWindowFlags(windows[k]);
                if (flags & SDL_WINDOW_HIDDEN) continue;
                if (flags & SDL_WINDOW_MINIMIZED) SDL_RestoreWindow(windows[k]);
                SDL_RaiseWindow(windows[k]);
            }
            SDL_free(windows);
        }, nullptr, false);
    });
}

uint32_t computers_language(const platform::Settings& settings) {
    int count = 0;
    SDL_Locale** const locales = SDL_GetPreferredLocales(&count);
    uint32_t spoken = 0;
    for (int i = 0; locales && i < count && !spoken; ++i)
        if (const uint32_t one = locales[i]->language ? platform::console_language(locales[i]->language) : 0; settings.supports_language(one)) spoken = one;
    SDL_free(locales);
    return spoken;
}

void set_box_language(const platform::Settings& settings, bool first_start) {
    const uint32_t computers = first_start ? computers_language(settings) : 0;
    g_box_lang = ui::menu_lang(settings.menu_language, computers ? computers : settings.language);
    g_box_lang_known = true;
}

// Before the start has come to its settings: they are only read.
static void read_box_language(const fs::path& data) {
    std::string text;
    std::vector<std::string> warnings;
    const bool there = platform::read_file(platform::settings_file(data), text);
    set_box_language(platform::parse_settings(text, warnings), !there);
}

void watch_start([[maybe_unused]] const fs::path& data, [[maybe_unused]] bool box) {
#if !defined(QILIN_IOS) && !defined(__ANDROID__)
    g_start_box = box && !log_in_file();  // (asked now: later the log goes through a thread's pipe)
    start_data() = data;
    if (!g_start_box) return;
    kept_report::keep_in(data / kNewReport);
    qilin::g_fatal_hook = [](const char* message) {
        if (qilin::g_leaving.load() >= 0) return;  // (the game is closing: nothing is lost)
        if (frames_shown() >= kStartedFrames) return say_no_start(NoStart::InPlay, message);
        constexpr std::string_view kRenderer = "Can't start the renderer: ";  // (d3d.cpp)
        const std::string_view text = message;
        if (text.starts_with(kRenderer)) say_no_start(NoStart::Picture, text.substr(kRenderer.size()));
        else say_no_start(NoStart::Stopped, text);
    };
#endif
}

void say_no_start(NoStart what, std::string_view why) {
    if (!g_start_box || (what == NoStart::NoGame && !double_clicked())) return;
    // As the log has it, which goes with the console.
    const auto report = [&] {
        return (g_stop_details.empty() ? "qilin: " + log_text(std::string(why)) + "\n" : std::string(g_stop_details)) + std::string(trouble_report());
    };
#if defined(__APPLE__)
    if (!sched::on_main_thread()) {  // (a box is the main thread's there, which may wait for this one: said at the next start)
        kept_report::begin();
        kept_report::add(report());
        return;
    }
#endif
    if (!std::exchange(g_start_box, false)) return;  // one is enough
    if (!g_box_lang_known) read_box_language(start_data());
    const auto say = [](const char* english) { return ui::translated(g_box_lang, english); };
    const char* text = nullptr;
    switch (what) {
        case NoStart::NoGame:
            text = say("This program plays the game from its disc, and none was given. Start the game with the launcher, or drop the disc's image or folder on this program.");
            break;
        case NoStart::Disc:
            // (xiso.cpp's words for a file past the image's end: it is there and connected, only not whole.)
            text = why.ends_with("is outside the image")
                       ? say("The game's disc can't be used ({0}). The image is damaged or cut short: copy it again, or make a new one of your disc.")
                       : say("The game's disc can't be used ({0}). Is the drive it is on connected, and was the disc's image or folder moved or renamed?");
            break;
        case NoStart::Release:
            text = say("This disc isn't the release the game was made from ({0}). Use that release's disc, or build the game again from this one.");
            break;
        case NoStart::Picture:
            text = say("The game can't show its picture ({0}). It needs Vulkan 1.3: update the graphics driver.");
            break;
        case NoStart::Stopped: text = say("The game stopped before it showed a picture: {0}"); break;
        case NoStart::InPlay: text = say("The game had to stop: {0}. Start it again: it goes on from your last save."); break;
    }
    std::string shown = ui::fill(text, {why});
    // (What is wrong with the disc, the box says whole.)
    if (const fs::path kept = start_data() / kReport;
        (what == NoStart::Picture || what == NoStart::Stopped || what == NoStart::InPlay) && kept_report::stopped(kept, report())) {
        std::error_code ec;
        const fs::path whole = fs::absolute(kept, ec);
        shown += "\n\n" + ui::fill(say("What happened is written in {0}: send it with a problem report."), {utf8_path(ec ? kept : whole)});
    }
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, kTitle, shown.c_str(), nullptr);
    kept_report::end_freeze();  // (no frames while it was read, which is no freeze: the next start said this stop again as one)
}

static fs::path& last_end() {
    static fs::path* p = new fs::path;
    return *p;
}
void look_for_last_end(const fs::path& data) {
    std::error_code ec;
    if (fs::is_regular_file(data / kNewReport, ec)) last_end() = data;
}
std::string take_last_end() {
    if (last_end().empty()) return {};
    const fs::path data = std::exchange(last_end(), {});
    const auto time = kept_report::take(data / kNewReport, data / kReport);
    if (!time) return {};
    const std::string when = date(*time);
    std::printf("qilin_run: the run before crashed or froze (%s): its report is %s\n", when.c_str(), kReport);
    return ui::fill("The game crashed or froze the last time ({0}). It goes on from your last save. For a report: crash-report.txt in the data folder.", {when});
}

void say_running_already(const fs::path& data, bool box) {
    read_box_language(data);
    std::error_code ec;
    tell(box, "Grabbed by the Ghoulies is already running with the data folder {0}. Close it first: two copies would write over each other's saves and settings.",
         {utf8_path(fs::absolute(data, ec))});
}

void look_after_saves(const fs::path& data, const platform::Settings& settings, bool box) {
    const fs::path folder = saves::backup_folder(data, settings.backup_folder);
    if (const size_t n = saves::remove_unfinished(data, folder))
        std::printf("qilin_run: removed %zu unfinished file%s an earlier run left among the saves\n", n, n == 1 ? "" : "s");
    // (Its files, the history's above all, pass Windows' 260 characters in a long data folder.)
    std::error_code ec;
    const fs::path whole = fs::absolute(data, ec), disk = ec ? data : long_folder(whole);
    for (const std::string& name : saves::mend_cut_off(disk))
        std::printf("qilin_run: %s was cut off (the game was stopped as it saved): its last whole state is back, from the save history\n", name.c_str());
    if (const auto asked = saves::begin_restore(data)) {
        std::string why;
        const auto files = saves::open(*asked, &why);
        if (files && put_back(data, folder, *files, *asked, &why)) std::printf("qilin_run: the saves are back as in %s\n", log_path(*asked).c_str());
        else tell(box, "The saves can't be put back from {0} ({1}). They are left as they were.",
                  {utf8_path(*asked), box ? ui::translated_message(g_box_lang, why) : why});
        saves::end_restore(data);
    }
    if (!settings.backup_saves) return;
    std::vector<saves::File> files;
    std::string why;
    if (!saves::collect(disk / "partition1", files, &why)) {
        std::fprintf(stderr, "qilin_run: no backup of the saves: %s\n", why.c_str());
        return;
    }
    if (saves::list(files).empty()) return;
    // Read here, before the game can change them; written on a thread, as the
    // folder can be a network's or a cloud's, slow to answer.
    const auto write = [folder, taken = std::move(files)] {
        std::string error;
        fs::path made;
        if (!saves::back_up(folder, taken, saves::kKeepBackups, &made, &error))
            std::fprintf(stderr, "qilin_run: no backup of the saves: %s\n", log_text(error).c_str());
        else if (!made.empty())
            std::printf("qilin_run: the saves are backed up in %s\n", log_path(made).c_str());
    };
    try {
        std::thread(write).detach();
    } catch (const std::system_error&) {  // no thread to be had: here, then
        write();
    }
}

void check_data_folder(const fs::path& data, bool box) {
    std::error_code ec;
    if (!fs::is_directory(data, ec)) {  // (the log has why)
        if (box) tell(box, "The data folder {0} can't be written to (a read-only folder or a full disk): the game can't save.", {utf8_path(data)});
        return;
    }
    const fs::path probe = data / "write-test.tmp";
    std::FILE* f = open_file(probe, "wb");
    const bool written = f && std::fputc('x', f) != EOF && std::fflush(f) == 0;
    if (f) std::fclose(f);
    fs::remove(probe, ec);
    if (!written) {
        tell(box, "The data folder {0} can't be written to (a read-only folder or a full disk): the game can't save.", {utf8_path(data)});
        return;
    }
    const fs::space_info space = fs::space(data, ec);
    if (!ec && space.available < (uint64_t(32) << 20))
        tell(box, "Only {0} MB are free on the disk with the game's saves ({1}). It may not be able to save.",
             {std::to_string(space.available >> 20), utf8_path(data)});
}

void check_disc_folder(const fs::path& disc, bool box) {
    std::string missing;
    for (const char* folder : {"bundles", "demand", "xwavebank", "movie", "font", "loctext"}) {
        std::error_code ec;
        if (!(disc_image::covers(disc) ? disc_image::is_directory(disc / folder, ec) : fs::is_directory(existing_any_case(disc / folder), ec))) missing += (missing.empty() ? "" : ", ") + std::string(folder);
    }
    if (!missing.empty())
        tell(box, disc_image::covers(disc)
                      ? "The game's disc image {0} isn't the whole disc (missing: {1}). The game will stop at a disc error or miss its movies. Make the disc image again."
                      : "The game's folder {0} isn't the whole disc (missing: {1}). The game will stop at a disc error or miss its movies. Extract the whole disc again: every file and folder.",
             {utf8_path(disc), missing});
}

bool reset_settings(const fs::path& data) {
    std::error_code ec;
    fs::rename(data / "vulkan_pipelines.cache", data / "vulkan_pipelines.cache-before-reset", ec);  // (none is as good)
    std::vector<fs::path> others;  // (other graphics cards', gfx/renderer.cpp's load_pipeline_cache: only a copy of what is made again)
    for (fs::directory_iterator it(data, ec), end; !ec && it != end; it.increment(ec))
        if (const std::string name = utf8_path(it->path().filename()); name.starts_with("vulkan_pipelines-") && name.ends_with(".cache")) others.push_back(it->path());
    for (const fs::path& p : others) fs::remove(p, ec);
    const fs::path file = platform::settings_file(data);
    if (!fs::exists(file, ec)) return true;
    // A name of its own each time: a second reset would write the defaults over the player's.
    fs::path aside;
    for (int n = 1; n == 1 || (n < 100 && fs::exists(aside, ec)); ++n) {
        aside = file;
        aside += n == 1 ? "-before-reset" : strf("-before-reset-%d", n);
    }
    fs::rename(file, aside, ec);
    if (ec) {
        std::fprintf(stderr, "qilin_run: the settings can't be put aside: %s\n", ec.message().c_str());
        return false;
    }
    std::printf("qilin_run: starting with the default settings; the earlier ones are in %s\n", utf8_path(aside.filename()).c_str());
    return true;
}

bool note_start(const fs::path& data, bool ask) {
    start_mark() = data / "starting.txt";
    std::string text;
    unsigned failed = 0;
    if (platform::read_file(start_mark(), text)) {
        std::from_chars(text.data(), text.data() + text.size(), failed);
        ++failed;
        // Another program's overlay or recorder can keep a window black with nothing said: this start goes without them.
        if (const char* const asked = std::getenv("QILIN_VULKAN_LAYERS"); !asked) {
            gfx::leave_out_overlays();
            std::printf("qilin_run: the last start showed no picture: this one leaves other programs' Vulkan overlays out (QILIN_VULKAN_LAYERS=on keeps them)\n");
        }
    }
    bool reset = false;
    if (failed >= 2 && ask) {
        const auto say = [](const char* english) { return ui::translated(g_box_lang, english); };
        const SDL_MessageBoxButtonData buttons[] = {{SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT | SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 0, say("Keep my settings")},
                                                    {0, 1, say("Use the defaults")}};
        const std::string question = std::string(say("The game stopped before showing a picture the last times it was started.")) + "\n\n" +
                                     say("Start with the default settings? Yours are kept beside them, in ghoulies.ini-before-reset. Your saves aren't touched.");
        const SDL_MessageBoxData box{SDL_MESSAGEBOX_WARNING, nullptr, kTitle,
                                     question.c_str(),
                                     2, buttons, nullptr};
        int pressed = 0;
        if (SDL_ShowMessageBox(&box, &pressed) && pressed == 1) reset = reset_settings(data);
        failed = 0;  // asked again only after two more
    }
    std::FILE* f = open_file(start_mark(), "wb");
    if (f) {
        std::fprintf(f, "%u\n", failed);
        std::fclose(f);
        g_start_marked = true;
        g_start_over = start_done;
    }
    return reset;
}

// The two lines a report needs of the run, kept for those who ask (run_facts).
static std::string& computer_line() {
    static std::string* s = new std::string;
    return *s;
}
static std::string& settings_line() {
    static std::string* s = new std::string;
    return *s;
}

std::string run_facts() { return computer_line() + "\n" + settings_line() + "\n"; }

void log_computer() {
    int percent = -1;
    const SDL_PowerState power = SDL_GetPowerInfo(nullptr, &percent);
    computer_line() = strf("%s, %s, %d threads, %d MB of memory%s", system_name().c_str(), processor_name().c_str(), SDL_GetNumLogicalCPUCores(),
                           SDL_GetSystemRAM(), power == SDL_POWERSTATE_ON_BATTERY ? ", on battery" : "");
    std::printf("qilin_run: %s\n", computer_line().c_str());
    kept_report::fact(kept_report::Fact::Computer, computer_line());
}

void log_settings(const platform::Settings& settings) {
    // The settings file's own lines, those that aren't the defaults'. (The
    // sound device and the backups' folder can hold a name: only that they're set.)
    const platform::SettingLines& defaults = platform::default_lines();
    std::string changed;
    for (const auto& [key, value] : platform::setting_lines(settings)) {
        const auto it = defaults.find(key);
        if (it == defaults.end() || it->second == value) continue;
        changed += (changed.empty() ? "" : ", ") + key + " = " + (key == "sound.device" || key == "saves.folder" ? "(set)" : value);
    }
    const std::string line = "settings changed from the defaults: " + (changed.empty() ? "none" : changed);
    if (line == settings_line()) return;
    const bool again = !std::exchange(settings_line(), line).empty();
    kept_report::fact(kept_report::Fact::Settings, line);
    if (again) note_event("the settings were changed");
    std::printf("qilin_run: %s%s\n", again ? "now, " : "", line.c_str());
}

void log_run() {
    std::printf("qilin_run: started %s\n",
                date(std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count()).c_str());
    note_event("the run began");
    std::atexit(run_ended);
}

}  // namespace qilin::host
