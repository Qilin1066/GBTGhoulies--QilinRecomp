#pragma once
// UTF-8/native filesystem conversion, with no platform API headers.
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
// The file as it is named on disk: `path` when it exists, else the entry of
// its folder with the same name in another case (an extracted disc's
// `Default.xbe` on a file system that tells the cases apart), else `path`.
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
    for (std::filesystem::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec))
        if (lower(utf8_path(it->path().filename())) == want) return it->path();
    return path;
}

} // namespace qilin
