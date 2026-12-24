// What the launcher needs from Windows (platform.hpp, and kit.hpp's own_path,
// show, claim_folder and cpu_identity).
#include "platform.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#include <winhttp.h>

#include <algorithm>
#include <cwchar>
#include <cwctype>
#include <fstream>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>

#include "bring_forward.hpp"
#include "kit.hpp"
#include "process.hpp"
#include "hash.hpp"

namespace qilin::launcher {

namespace fs = std::filesystem;

fs::path from_utf8(std::string_view utf8) { return fs::path(widen(utf8)); }

std::string show(const fs::path& path) { return narrow(path.wstring()); }

fs::path long_path(const fs::path& path) {
    // Some filesystem implementations normalize away the verbatim path prefix.
    if (path.native().starts_with(L"\\\\?\\")) return path;
    std::error_code ec;
    const auto absolute = fs::absolute(path, ec);
    if (ec) return path;
    const std::wstring text = absolute.lexically_normal().make_preferred().wstring();
    // Always prefixed, not only when long: a short folder can still hold a
    // file whose whole path passes the limit.
    if (text.starts_with(L"\\\\")) return fs::path(L"\\\\?\\UNC\\" + text.substr(2));  // \\server\share\...
    return fs::path(L"\\\\?\\" + text);
}

namespace {

// `at` and, unless it is a link, all in it; what the folder's list says of it is
// `entry`. 0, or the first error. (OneDrive's folders carry a mark as links do,
// but stand for no other place.)
DWORD remove_entry(const std::wstring& at, const WIN32_FIND_DATAW& entry) {
    const bool folder = entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY;
    const bool link = (entry.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) && IsReparseTagNameSurrogate(entry.dwReserved0);
    if (folder && !link) {
        WIN32_FIND_DATAW inner{};
        const HANDLE list = FindFirstFileW((at + L"\\*").c_str(), &inner);
        if (list == INVALID_HANDLE_VALUE) return GetLastError();
        DWORD failed = 0;
        do {
            const std::wstring_view name = inner.cFileName;
            if (name != L"." && name != L"..") failed = remove_entry(at + L"\\" + inner.cFileName, inner);
        } while (!failed && FindNextFileW(list, &inner));
        if (!failed && GetLastError() != ERROR_NO_MORE_FILES) failed = GetLastError();
        FindClose(list);
        if (failed) return failed;
    }
    if (folder ? RemoveDirectoryW(at.c_str()) : DeleteFileW(at.c_str())) return 0;
    const DWORD error = GetLastError();
    return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND ? 0 : error;  // (gone meanwhile)
}

}  // namespace

void remove_tree(const fs::path& path, std::error_code& ec) {
    ec.clear();
    std::wstring at = long_path(path).native();
    while (at.ends_with(L'\\')) at.pop_back();
    WIN32_FIND_DATAW entry{};
    const HANDLE found = FindFirstFileW(at.c_str(), &entry);
    DWORD failed = 0;
    if (found == INVALID_HANDLE_VALUE) {
        failed = GetLastError();
        if (failed == ERROR_FILE_NOT_FOUND || failed == ERROR_PATH_NOT_FOUND) return;
    } else {
        FindClose(found);
        failed = remove_entry(at, entry);
    }
    if (!failed) return;
    ec = std::make_error_code(failed == ERROR_ACCESS_DENIED || failed == ERROR_SHARING_VIOLATION || failed == ERROR_LOCK_VIOLATION ? std::errc::permission_denied
                              : failed == ERROR_DIR_NOT_EMPTY ? std::errc::directory_not_empty
                                                              : std::errc::io_error);
}

fs::path path_for_tools(const fs::path& path, std::size_t room) {
    constexpr std::size_t kMost = MAX_PATH - 1, kFolders = 100;  // (nothing in a game's folder is as far down as that)
    std::error_code ec;
    const std::size_t length = fs::absolute(path, ec).native().size();
    if (ec || length + std::max(room, kFolders) <= kMost) return path;
    const fs::path whole = long_path(path);
    if (length + room > kMost) return whole;
    const std::size_t prefix = whole.native().size() - length;
    for (fs::recursive_directory_iterator it(whole, ec), end; !ec && it != end; it.increment(ec))
        if (it->path().native().size() - prefix > kMost) return whole;
    return path;
}

fs::path plain_path(const fs::path& path) {
    const std::wstring& text = path.native();
    if (text.starts_with(L"\\\\?\\UNC\\")) return fs::path(L"\\\\" + text.substr(8));
    // Only a drive's path: \\?\Volume{...}\ and the like have no plain form.
    if (text.starts_with(L"\\\\?\\") && text.size() >= 7 && text[5] == L':' && text[6] == L'\\' &&
        ((text[4] >= L'A' && text[4] <= L'Z') || (text[4] >= L'a' && text[4] <= L'z')))
        return fs::path(text.substr(4));
    return path;
}

std::optional<FileStamp> file_stamp(const fs::path& path) {
    const HANDLE file = CreateFileW(long_path(path).c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                    nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return std::nullopt;
    FILE_BASIC_INFO basic{};
    BY_HANDLE_FILE_INFORMATION info{};
    const bool read = GetFileInformationByHandleEx(file, FileBasicInfo, &basic, sizeof basic) && GetFileInformationByHandle(file, &info);
    CloseHandle(file);
    if (!read || (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) || basic.ChangeTime.QuadPart == 0)
        return std::nullopt;
    const auto number = [](DWORD high, DWORD low) { return std::to_string((static_cast<unsigned long long>(high) << 32) | low); };
    FileStamp out;
    out.key = std::to_string(info.dwVolumeSerialNumber) + ":" + number(info.nFileIndexHigh, info.nFileIndexLow) + ":" +
              number(info.nFileSizeHigh, info.nFileSizeLow) + ":" + std::to_string(basic.LastWriteTime.QuadPart) + ":" +
              std::to_string(basic.ChangeTime.QuadPart);
    // FILETIME counts 100 ns from 1601.
    const long long newest = std::max(basic.LastWriteTime.QuadPart, basic.ChangeTime.QuadPart);
    out.newest = (newest - 116444736000000000LL) / 10000000LL;
    return out;
}

std::string environment(const char* name) {
    const std::wstring wide_name = widen(name);
    const DWORD n = GetEnvironmentVariableW(wide_name.c_str(), nullptr, 0);
    if (!n) return {};
    std::wstring value(n, L'\0');
    const DWORD got = GetEnvironmentVariableW(wide_name.c_str(), value.data(), n);
    value.resize(got < n ? got : 0);
    return narrow(value);
}

fs::path user_data_base() {
    const std::string base = environment("LOCALAPPDATA");
    return base.empty() ? fs::path() : from_utf8(base);
}

fs::path system_fonts_folder() {
    std::wstring buffer(MAX_PATH, L'\0');
    const UINT n = GetWindowsDirectoryW(buffer.data(), static_cast<UINT>(buffer.size()));
    if (n == 0 || n >= buffer.size()) return {};
    buffer.resize(n);
    return fs::path(buffer) / L"Fonts";
}

int system_text_percent() {
    // Settings, Accessibility, Text size (100 to 225): only the registry says it to a program without the Windows Runtime.
    DWORD percent = 0;
    DWORD size = sizeof percent;
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Accessibility", L"TextScaleFactor", RRF_RT_REG_DWORD, nullptr, &percent, &size) !=
            ERROR_SUCCESS ||
        percent < 100 || percent > 225)
        return 100;
    return static_cast<int>(percent);
}

bool smart_app_control_on() {
    DWORD state = 0;  // 0 off, 1 on, 2 evaluating
    DWORD size = sizeof state;
    return RegGetValueW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\CI\\Policy", L"VerifiedAndReputablePolicyState", RRF_RT_REG_DWORD,
                        nullptr, &state, &size) == ERROR_SUCCESS &&
           state == 1;
}

bool system_high_contrast() {
    HIGHCONTRASTW contrast{};
    contrast.cbSize = sizeof contrast;
    return SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof contrast, &contrast, 0) && (contrast.dwFlags & HCF_HIGHCONTRASTON);
}

fs::path own_path() {
    std::wstring buffer(MAX_PATH, L'\0');
    for (;;) {
        const DWORD n = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (n < buffer.size()) {
            buffer.resize(n);
            return plain_path(buffer);
        }
        buffer.resize(buffer.size() * 2);
    }
}

namespace {
// MoveFileExW, tried again for half a second while an antivirus or the search
// indexer has one of the two open: the file was only just written. 0, or the error.
DWORD move_file(const fs::path& from, const fs::path& to, DWORD flags) {
    for (const DWORD wait_ms : {20ul, 40ul, 80ul, 160ul, 200ul, 0ul}) {
        if (MoveFileExW(from.c_str(), to.c_str(), flags)) return 0;
        const DWORD error = GetLastError();
        // (A folder in the file's place answers "access denied" too, and always will.)
        const DWORD there = GetFileAttributesW(to.c_str());
        const bool held = error == ERROR_SHARING_VIOLATION || error == ERROR_LOCK_VIOLATION ||
                          (error == ERROR_ACCESS_DENIED && !(there != INVALID_FILE_ATTRIBUTES && (there & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_READONLY))));
        if (!held || !wait_ms) return error;
        Sleep(wait_ms);
    }
    return ERROR_ACCESS_DENIED;
}
}  // namespace

std::expected<void, std::string> rename_over(const fs::path& from, const fs::path& to) {
    const DWORD error = move_file(from, to, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
    if (!error) return {};
    return std::unexpected(system_message(error));
}

std::expected<bool, std::string> publish_new_file(const fs::path& from, const fs::path& to) {
    const DWORD error = move_file(from, to, MOVEFILE_WRITE_THROUGH);
    if (!error) return true;
    if (error == ERROR_FILE_EXISTS || error == ERROR_ALREADY_EXISTS ||
        GetFileAttributesW(to.c_str()) != INVALID_FILE_ATTRIBUTES) return false;
    return std::unexpected(system_message(error));
}

std::expected<void, std::string> swap_in(const fs::path& target, const fs::path& staged, const fs::path& previous) {
    const auto destination = long_path(target), incoming = long_path(staged), backup = long_path(previous);
    std::error_code ec;
    const bool had = fs::exists(destination, ec);
    if (ec) return std::unexpected(ec.message());
    const bool ok = had
                        ? ReplaceFileW(destination.c_str(), incoming.c_str(), backup.c_str(), REPLACEFILE_IGNORE_MERGE_ERRORS,
                                       nullptr, nullptr) != 0
                        : MoveFileExW(incoming.c_str(), destination.c_str(), MOVEFILE_WRITE_THROUGH) != 0;
    if (ok) return {};
    const DWORD error = GetLastError();
    // ReplaceFileW can fail halfway: ERROR_UNABLE_TO_MOVE_REPLACEMENT_2, the old file already
    // moved to the backup and the new one left where it was (an antivirus holding it). Put the
    // old one back, so a failure leaves `target` as it was.
    if (had && error == ERROR_UNABLE_TO_MOVE_REPLACEMENT_2 && !fs::exists(destination, ec))
        MoveFileExW(backup.c_str(), destination.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
    return std::unexpected(system_message(error));
}

std::string release_asset_suffix() { return "windows-x64.zip"; }
std::string_view executable_suffix() { return ".exe"; }
std::string host_architecture() { return "x86_64"; }  // the Windows download is x64 only

bool claim_folder(const Kit& kit) {
    std::error_code ec;
    std::wstring folder = fs::canonical(long_path(kit.top), ec).wstring();
    if (ec) folder = long_path(kit.top.lexically_normal()).wstring();  // (a drive that can't say its final path, as some RAM disks)
    for (wchar_t& c : folder) c = static_cast<wchar_t>(towlower(c));
    const std::string key = narrow(folder);
    const std::string name = "Local\\QilinRecomp-launcher-" + sha256_hex(std::span(reinterpret_cast<const uint8_t*>(key.data()), key.size()));
    // Kept until the launcher ends.
    const HANDLE mutex = CreateMutexW(nullptr, FALSE, widen(name).c_str());
    if (!mutex) return GetLastError() != ERROR_ACCESS_DENIED;  // (denied: another has it, started as administrator)
    if (GetLastError() != ERROR_ALREADY_EXISTS) return true;
    CloseHandle(mutex);
    return false;
}

bool on_network(const fs::path& path) {
    const std::wstring text = plain_path(path).wstring();
    if (text.starts_with(L"\\\\") && !text.starts_with(L"\\\\?\\") && !text.starts_with(L"\\\\.\\")) return true;  // \\server\share
    std::error_code ec;
    const fs::path root = fs::absolute(path, ec).root_path();
    return !ec && GetDriveTypeW(plain_path(root).c_str()) == DRIVE_REMOTE;
}

bool same_drive(const fs::path& a, const fs::path& b) {
    // (Not by the letter: a folder can be another drive's mount point.)
    const auto volume = [](const fs::path& path) {
        std::wstring out(32768, L'\0');
        if (!GetVolumePathNameW(long_path(path).c_str(), out.data(), static_cast<DWORD>(out.size()))) return std::wstring();
        out.resize(std::wcslen(out.c_str()));
        for (wchar_t& c : out) c = static_cast<wchar_t>(towlower(c));
        return out;
    };
    const std::wstring first = volume(a);
    return !first.empty() && first == volume(b);
}

std::int64_t awake_ms() {
    ULONGLONG ticks = 0;  // of 100 ns, without the time asleep
    QueryUnbiasedInterruptTime(&ticks);
    return static_cast<std::int64_t>(ticks / 10000);
}

StayAwake::StayAwake() { before_ = SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED); }
StayAwake::~StayAwake() { SetThreadExecutionState(before_ ? static_cast<EXECUTION_STATE>(before_) : ES_CONTINUOUS); }

bool bring_window_forward(const fs::path& exe) { return bring_forward(exe); }

std::string cpu_identity() { return environment("PROCESSOR_IDENTIFIER"); }

std::uint64_t available_memory() {
    MEMORYSTATUSEX m{};
    m.dwLength = sizeof m;
    return GlobalMemoryStatusEx(&m) ? m.ullAvailPhys : 0;
}

std::expected<void, std::string> open_with_system(const fs::path& path) {
    std::error_code ec;
    if (!fs::exists(path, ec)) return std::unexpected("there is no " + show(path) + " yet");
    // ShellExecute's own result: above 32 is success, anything else an error code.
    const auto result = reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL));
    if (result > 32) return {};
    return std::unexpected("Windows can't open " + show(path) + ": " + system_message(result == SE_ERR_NOASSOC ? ERROR_NO_ASSOCIATION : static_cast<unsigned long>(result)));
}

namespace {

struct Internet {
    HINTERNET h = nullptr;
    explicit Internet(HINTERNET v) : h(v) {}
    Internet(const Internet&) = delete;
    Internet& operator=(const Internet&) = delete;
    ~Internet() {
        if (h) WinHttpCloseHandle(h);
    }
};

std::string network_error(DWORD code) {
    switch (code) {
        case ERROR_WINHTTP_TIMEOUT: return "the connection timed out";
        case ERROR_WINHTTP_NAME_NOT_RESOLVED: return "can't find the server (is this PC online?)";
        case ERROR_WINHTTP_CANNOT_CONNECT: return "can't connect to the server (is this PC online?)";
        case ERROR_WINHTTP_CONNECTION_ERROR: return "the connection was broken";
        case ERROR_WINHTTP_SECURE_FAILURE: return "the secure connection failed";
        default: break;
    }
    wchar_t* text = nullptr;
    const DWORD n = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_HMODULE | FORMAT_MESSAGE_IGNORE_INSERTS,
                                   GetModuleHandleW(L"winhttp.dll"), code, 0, reinterpret_cast<wchar_t*>(&text), 0, nullptr);
    std::string out = n && text ? narrow(std::wstring_view(text, n)) : system_message(code);
    if (text) LocalFree(text);
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r' || out.back() == ' ' || out.back() == '.')) out.pop_back();
    return out;
}

// An HTTPS GET; the body goes to `sink` piece by piece (false from it stops).
// Redirects (GitHub's downloads go to its file servers) are followed.
// `resumed`: for a request with a Range header, whether the answer is that
// range (206) rather than the whole file again (200).
std::expected<void, std::string> http_get(const std::string& url, const std::vector<std::string>& headers,
                                          const std::function<bool(const char*, std::size_t)>& sink,
                                          const std::function<bool(bool resumed)>& begin = {}) {
    const std::wstring wide = widen(url);
    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof parts;
    parts.dwHostNameLength = static_cast<DWORD>(-1);
    parts.dwUrlPathLength = static_cast<DWORD>(-1);
    parts.dwExtraInfoLength = static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(wide.c_str(), 0, 0, &parts) || parts.nScheme != INTERNET_SCHEME_HTTPS)
        return std::unexpected("not an https address: " + url);
    const std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
    std::wstring path(parts.lpszUrlPath, parts.dwUrlPathLength);
    if (parts.lpszExtraInfo) path.append(parts.lpszExtraInfo, parts.dwExtraInfoLength);

    // Nothing about the player: a generic name, the system's proxy settings.
    Internet session(WinHttpOpen(L"QilinRecomp-launcher", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session.h)  // before Windows 8.1
        session.h = WinHttpOpen(L"QilinRecomp-launcher", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session.h) return std::unexpected(network_error(GetLastError()));
    WinHttpSetTimeouts(session.h, 15000, 15000, 30000, 60000);
    const Internet connection(WinHttpConnect(session.h, host.c_str(), parts.nPort, 0));
    if (!connection.h) return std::unexpected(network_error(GetLastError()));
    const Internet request(WinHttpOpenRequest(connection.h, L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                              WINHTTP_FLAG_SECURE));
    if (!request.h) return std::unexpected(network_error(GetLastError()));
    std::wstring header_text;
    for (const std::string& h : headers) header_text += widen(h) + L"\r\n";
    if (!WinHttpSendRequest(request.h, header_text.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : header_text.c_str(),
                            header_text.empty() ? 0 : static_cast<DWORD>(-1), WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(request.h, nullptr))
        return std::unexpected(network_error(GetLastError()));

    DWORD status = 0;
    DWORD size = sizeof status;
    if (!WinHttpQueryHeaders(request.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &size,
                             WINHTTP_NO_HEADER_INDEX))
        return std::unexpected(network_error(GetLastError()));
    if (status == 403 || status == 429) {
        // GitHub's limit for addresses that ask too often; another server (Dolphin's) refusing is its own.
        const bool github = host == L"github.com" || host.ends_with(L".github.com") || host.ends_with(L".githubusercontent.com");
        if (github) return std::unexpected(std::string("GitHub is turning away too many requests just now: try again in an hour"));
        return std::unexpected("the server turned the request away (" + std::to_string(status) + "): try again later");
    }
    if (status == 404) return std::unexpected(std::string("the server has no such page or file (404)"));
    if (status >= 500 && status < 600) return std::unexpected("the server is having trouble (" + std::to_string(status) + "): try again later");
    if (status != 200 && !(begin && status == 206)) return std::unexpected("the server answered " + std::to_string(status));
    if (begin && !begin(status == 206)) return std::unexpected(std::string("stopped"));

    std::vector<char> buffer(1 << 16);
    for (;;) {
        DWORD got = 0;
        if (!WinHttpReadData(request.h, buffer.data(), static_cast<DWORD>(buffer.size()), &got)) return std::unexpected(network_error(GetLastError()));
        if (got == 0) break;
        if (!sink(buffer.data(), got)) return std::unexpected(std::string("stopped"));
    }
    return {};
}

fs::path system_tool(const wchar_t* name) {
    wchar_t dir[MAX_PATH] = {};
    const UINT n = GetSystemDirectoryW(dir, MAX_PATH);
    return fs::path(std::wstring(dir, n < MAX_PATH ? n : 0)) / name;
}

}  // namespace

std::expected<std::string, std::string> fetch_text(const std::string& url, const std::vector<std::string>& headers, const std::atomic<bool>* cancel) {
    std::string body;
    bool oversized = false;
    const auto got = http_get(url, headers, [&](const char* p, std::size_t n) {
        oversized = n > kMaxFetchedTextBytes - body.size();
        if (oversized || (cancel && *cancel)) return false;
        body.append(p, n);
        return true;
    });
    if (oversized) return std::unexpected("the server's response exceeds the size limit");
    if (!got) return std::unexpected(got.error());
    return body;
}

std::expected<void, std::string> download(const std::string& url, const fs::path& to, std::atomic<std::uint64_t>& received,
                                          const std::atomic<bool>& cancel) {
    if (cancel.load()) return std::unexpected("stopped");
    std::ofstream out(long_path(to), std::ios::binary | std::ios::trunc);
    if (!out) return std::unexpected("can't write " + show(to));
    std::uint64_t written = 0;
    std::expected<void, std::string> got;
    // A connection broken on the way: the rest is asked for (a Range), as long as each try brought something.
    for (int attempt = 0; attempt < 5; ++attempt) {
        const std::uint64_t before = written;
        std::vector<std::string> headers;
        if (written) headers.push_back("Range: bytes=" + std::to_string(written) + "-");
        got = http_get(url, headers, [&](const char* p, std::size_t n) {
            if (cancel) return false;
            out.write(p, static_cast<std::streamsize>(n));
            if (!out) return false;
            written += n;
            received = written;
            return true;
        }, [&](bool resumed) {
            if (!resumed && written) {  // the whole file again
                out.close();
                out.open(long_path(to), std::ios::binary | std::ios::trunc);
                written = 0;
                received = 0;
            }
            return static_cast<bool>(out);
        });
        if (got || cancel || !out || written <= before) break;
        for (int i = 0; i < 20 && !cancel; ++i) Sleep(100);
    }
    out.close();
    if (cancel) return std::unexpected(std::string("stopped"));
    if (!out) return std::unexpected(std::string("can't write the download (is the drive full?)"));
    if (!got) return std::unexpected(got.error());
    return {};
}

std::expected<void, std::string> unpack(const fs::path& archive, const fs::path& into, const fs::path& log,
                                        const std::atomic<bool>* cancel) {
    if (cancel && cancel->load()) return std::unexpected("stopped");
    // Windows' own tar.exe (Windows 10 1803 and later) reads zips.
    const fs::path tar = system_tool(L"tar.exe");
    std::error_code ec;
    if (!fs::is_regular_file(tar, ec)) return std::unexpected(std::string("this Windows has no tar.exe to unpack it (Windows 10 1803 or later has it)"));
    // tar.exe takes its arguments in the ANSI code page: a path with other
    // characters (a Cyrillic or Japanese user name) can't be opened. So it
    // runs in `into` (its working folder is given as UTF-16) with the archive
    // relative to it, which beside it is only its own (ASCII) name.
    const fs::path relative = archive.lexically_relative(into);
    const auto code = run(tool(tar, {"-xf", show(relative.empty() ? archive : relative), "-C", "."}, into, log), cancel);
    if (!code) return std::unexpected(code.error());
    if (*code != 0) return std::unexpected(describe_exit(*code));
    return {};
}

std::expected<void, std::string> pack_staged(const fs::path& archive, const fs::path& from) {
    const fs::path tar = system_tool(L"tar.exe");
    std::error_code ec;
    if (!fs::is_regular_file(tar, ec)) return std::unexpected(std::string("This Windows has no tar.exe."));
    const auto code = run(tool(tar, {archive.extension() == ".tar" ? "-cf" : "-czf",
                                     show(archive.lexically_relative(from)), "."}, from, {}));
    if (!code) return std::unexpected(code.error());
    if (*code != 0) return std::unexpected(describe_exit(*code));
    return {};
}

}  // namespace qilin::launcher
