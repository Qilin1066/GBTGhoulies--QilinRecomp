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
inline std::string utf8_path(const std::filesystem::path& path) {
    const auto text = path.u8string();
    return {text.begin(), text.end()};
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
