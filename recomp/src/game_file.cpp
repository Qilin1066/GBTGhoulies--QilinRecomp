#include "game_file.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string_view>

#include "path.hpp"
#include "xiso.hpp"

namespace qilin {

namespace fs = std::filesystem;

std::expected<std::vector<uint8_t>, std::string> read_xbe_file(const std::filesystem::path& p) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(p, ec) || ec) return std::unexpected("not a readable regular file: " + utf8_path(p));
    const auto size = std::filesystem::file_size(p, ec);
    if (ec) return std::unexpected("cannot read the size of " + utf8_path(p));
    if (!size) return std::unexpected("empty executable: " + utf8_path(p));
    if (size > kMaxExecutableBytes) return std::unexpected("executable exceeds 64 MB: " + utf8_path(p));
    std::ifstream f(p, std::ios::binary);
    if (!f) return std::unexpected("cannot open " + utf8_path(p));
    std::vector<uint8_t> bytes(static_cast<size_t>(size));
    if (!f.read(reinterpret_cast<char*>(bytes.data()), std::streamsize(bytes.size())) ||
        f.peek() != std::char_traits<char>::eof() || f.bad())
        return std::unexpected("cannot read the complete executable: " + utf8_path(p));
    return bytes;
}

bool is_disc_image(const std::string& path) {
    return Xiso::has_volume_descriptor(existing_any_case(native_path(path)));
}

std::expected<fs::path, std::string> find_extracted_xbe(const fs::path& folder) {
    std::error_code ec;
    fs::path executable;
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        std::string name = utf8_path(it->path().filename());
        std::ranges::transform(name, name.begin(), [](char ch) {
            return ch >= 'A' && ch <= 'Z' ? char(ch - 'A' + 'a') : ch;
        });
        if (name != "default.xbe") continue;

        std::error_code status_error;
        const bool regular = it->is_regular_file(status_error);
        if (status_error && status_error != std::errc::no_such_file_or_directory)
            return std::unexpected("cannot inspect " + utf8_path(it->path()) + ": " + status_error.message());
        if (!regular) continue;
        if (!executable.empty()) return std::unexpected(utf8_path(folder) + " holds multiple files named default.xbe");
        executable = it->path();
    }
    if (ec) return std::unexpected("cannot list " + utf8_path(folder) + ": " + ec.message());
    return executable;
}

namespace {

// Keep detailed XISO diagnostics for explicit lift/input requests, even
// when the file is too damaged to pass the lightweight disc probe.
bool has_non_xbe_prefix(const fs::path& path) {
    std::ifstream f(path, std::ios::binary);
    char magic[4] = {};
    return f.read(magic, 4) && std::string_view(magic, 4) != "XBEH";
}

}  // namespace

std::expected<std::vector<uint8_t>, std::string> load_game_executable(const std::string& path) {
    const fs::path p = existing_any_case(native_path(path));
    std::error_code ec;
    const auto status = fs::status(p, ec);
    if (fs::is_directory(status)) {
        auto executable = find_extracted_xbe(p);
        if (!executable) return std::unexpected(std::move(executable.error()));
        if (executable->empty()) {
            // A disc image there, not yet extracted: named, with what to do.
            std::string image;
            std::error_code list_error;
            for (fs::directory_iterator it(p, list_error), end; !list_error && it != end; it.increment(list_error)) {
                std::error_code entry_error;
                if (!it->is_regular_file(entry_error)) continue;
                const std::string name = utf8_path(it->path().filename());
                if (Xiso::has_volume_descriptor(it->path()) && (image.empty() || name < image)) image = name;
            }
            if (!image.empty())
                return std::unexpected(path + " holds no default.xbe, but the disc image " + image +
                                       ": extract it (qilin extract <image> --out <folder>) and give the folder it was extracted to");
            return std::unexpected(path + " holds no default.xbe: give the folder the disc was extracted to, the one holding default.xbe");
        }
        return read_xbe_file(*executable);
    }
    // Said apart, so a mistyped path isn't taken for a file that can't be read.
    if (status.type() == fs::file_type::not_found) return std::unexpected(path + " doesn't exist");
    if (!fs::is_regular_file(status)) return std::unexpected("cannot open " + path + (ec ? ": " + ec.message() : std::string()));
    if (!has_non_xbe_prefix(p)) return read_xbe_file(p);
    auto iso = Xiso::open(utf8_path(p));
    if (!iso) return std::unexpected(path + ": " + iso.error());
    const XisoFile* f = iso->find("default.xbe");
    if (!f) return std::unexpected(path + ": the disc has no default.xbe");
    if (f->directory) return std::unexpected(path + ": default.xbe is a directory");
    if (f->size == 0) return std::unexpected(path + ": empty default.xbe");
    if (f->size > kMaxExecutableBytes) return std::unexpected("disc executable exceeds 64 MB");
    auto data = iso->read(*f);
    if (!data) return std::unexpected(path + ": " + data.error());
    return data;
}

}  // namespace qilin
