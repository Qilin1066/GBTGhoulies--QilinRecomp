#pragma once
// UTF-8/native filesystem conversion, with no platform API headers.
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>

namespace qilin {
inline std::filesystem::path native_path(std::string_view text) {
    return std::filesystem::path(std::u8string(text.begin(), text.end()));
}
// The path without "." and "..", also in Windows' form without the length limit (\\?\C:\...), as the launcher names a
// folder very deep in others. (libc++, which the downloads are built with, takes that beginning off, and "C:folder" is
// another place.)
inline std::filesystem::path normal_path(const std::filesystem::path& path) {
#if defined(_WIN32)
    if (path.native().starts_with(L"\\\\?\\"))
        return std::filesystem::path(L"\\\\?\\" +
                                     std::filesystem::path(path.native().substr(4)).lexically_normal().make_preferred().native());
#endif
    return path.lexically_normal();
}
inline std::string utf8_path(const std::filesystem::path& path) {
#if defined(_WIN32)
    // By hand: Windows takes any 16-bit words for a name, and u8string throws
    // at half a pair (a file so named in a folder of the player's ended the
    // program). It has U+FFFD in its place here, and no file is found by that.
    std::string text;
    const std::wstring& name = path.native();
    text.reserve(name.size());
    for (size_t i = 0; i < name.size(); ++i) {
        char32_t c = char32_t(name[i]) & 0xFFFF;
        const bool pair = c >= 0xD800 && c < 0xDC00 && i + 1 < name.size() && (name[i + 1] & 0xFC00) == 0xDC00;
        if (pair) c = 0x10000 + ((c & 0x3FF) << 10) + (char32_t(name[++i]) & 0x3FF);
        else if (c >= 0xD800 && c < 0xE000) c = 0xFFFD;
        if (c < 0x80) {
            text += char(c);
            continue;
        }
        const int more = c < 0x800 ? 1 : c < 0x10000 ? 2 : 3;
        text += char((0xFF00u >> (more + 1) & 0xFFu) | c >> (6 * more));
        for (int k = more - 1; k >= 0; --k) text += char(0x80u | (c >> (6 * k) & 0x3Fu));
    }
    return text;
#else
    const auto text = path.u8string();
    return {text.begin(), text.end()};
#endif
}
// fopen of a path: on Windows by its UTF-16 name (_wfopen), so a folder
// outside the code page opens; elsewhere by the native name, as before.
inline std::FILE* open_file(const std::filesystem::path& path, const char* mode) {
#if defined(_WIN32)
    const std::wstring wide_mode(mode, mode + std::char_traits<char>::length(mode));
    return _wfopen(path.c_str(), wide_mode.c_str());
#else
    return std::fopen(path.c_str(), mode);
#endif
}

// A whole path to a folder whose files' names may pass Windows' limit of 260
// characters: once the folder's own is long, in the form without the limit
// (with \\?\ before it). The save history's names add well over a hundred, so
// in a long data folder no copy could be made, and each later save is refused
// for want of one. Shorter paths, and other systems', stay as they are.
inline std::filesystem::path long_folder(const std::filesystem::path& folder) {
#if defined(_WIN32)
    const std::wstring text = normal_path(folder).make_preferred().native();
    if (text.size() < 100 || !folder.is_absolute() || text.starts_with(L"\\\\?\\") || text.starts_with(L"\\\\.\\")) return folder;
    if (text.starts_with(L"\\\\")) return std::filesystem::path(L"\\\\?\\UNC" + text.substr(1));
    return std::filesystem::path(L"\\\\?\\" + text);
#else
    return folder;
#endif
}

// An environment variable's value as UTF-8 (empty when unset): on Windows
// read in UTF-16 (_wgetenv), so a folder named outside the code page in it
// survives; elsewhere as it is. For the debugging variables naming files.
inline std::string environment_utf8(const char* name) {
#if defined(_WIN32)
    const std::wstring wide_name(name, name + std::char_traits<char>::length(name));
    const wchar_t* value = _wgetenv(wide_name.c_str());
    return value ? utf8_path(std::filesystem::path(value)) : std::string();
#else
    const char* value = std::getenv(name);
    return value ? std::string(value) : std::string();
#endif
}
// Keep an exact path when it exists. Otherwise return a unique match for
// the last component, ignoring ASCII case, or leave the path unresolved.
inline std::filesystem::path existing_any_case(const std::filesystem::path& path) {
    std::error_code ec;
    if (std::filesystem::exists(path, ec)) return path;
    const auto lower = [](std::string s) {
        for (char& ch : s)
            if (ch >= 'A' && ch <= 'Z') ch = char(ch - 'A' + 'a');
        return s;
    };
    const std::string want = lower(utf8_path(path.filename()));
    const std::filesystem::path folder = path.has_parent_path() ? path.parent_path() : std::filesystem::path(".");
    std::filesystem::path match;
    for (std::filesystem::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        if (lower(utf8_path(it->path().filename())) != want) continue;
        if (!match.empty()) return path;
        match = it->path();
    }
    return ec || match.empty() ? path : match;
}

} // namespace qilin
