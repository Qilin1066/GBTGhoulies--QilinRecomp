#include "disc_image.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <expected>
#include <map>
#include <mutex>
#include <optional>
#include <span>
#include <streambuf>
#include <utility>

#if !defined(_WIN32)
#include <cerrno>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "path.hpp"
#include "xiso.hpp"

namespace qilin::host::disc_image {
namespace fs = std::filesystem;
namespace {

std::string lower(std::string text) {
    for (char& ch : text)
        if (ch >= 'A' && ch <= 'Z') ch = char(ch - 'A' + 'a');
    return text;
}

struct Mounted {
    fs::path root, image;  // image: empty for an open file
    std::vector<XisoFile> entries;
    std::map<std::string, size_t> names;  // lower-case path under the root: its entry
};
// Set before the game starts, and left alone until it has ended: read
// without a lock. `disc`, the reader, may be changed for one opened anew.
std::unique_ptr<const Mounted> g_mounted;
std::mutex g_disc_mutex;
std::shared_ptr<const Xiso> g_disc;

std::shared_ptr<const Xiso> disc() {
    const std::lock_guard lock(g_disc_mutex);
    return g_disc;
}

bool keep(std::expected<Xiso, std::string> opened, const fs::path& image, const fs::path& root, std::string* why) {
    unmount();
    if (!opened) {
        *why = opened.error();
        return false;
    }
    auto mounted = std::make_unique<Mounted>();
    mounted->root = qilin::normal_path(root);
    if (!mounted->root.has_filename()) mounted->root = mounted->root.parent_path();  // "disc/"
    mounted->image = image;
    mounted->entries = opened->files();
    for (size_t k = 0; k < mounted->entries.size(); ++k) mounted->names.emplace(lower(mounted->entries[k].path), k);
    {
        const std::lock_guard lock(g_disc_mutex);
        g_disc = std::make_shared<const Xiso>(std::move(*opened));
    }
    g_mounted = std::move(mounted);
    return true;
}

// The path's name under the root, '/' between and in lower case; empty for
// the root itself, nullopt for a path elsewhere.
std::optional<std::string> name_under(const fs::path& path) {
    if (!g_mounted) return std::nullopt;
    const auto& whole = path.native();
    const auto& root = g_mounted->root.native();
    if (!whole.starts_with(root)) return std::nullopt;
    if (whole.size() == root.size()) return std::string();
    if (whole[root.size()] != '/' && whole[root.size()] != fs::path::preferred_separator) return std::nullopt;
    std::string name = lower(qilin::utf8_path(fs::path(whole.substr(root.size() + 1))));
    std::ranges::replace(name, '\\', '/');
    while (name.ends_with('/')) name.pop_back();
    return name;
}

const XisoFile* entry(const std::string& name) {
    const auto it = g_mounted->names.find(name);
    return it == g_mounted->names.end() ? nullptr : &g_mounted->entries[it->second];
}

// One file of the image. Small reads come from an 8 KB buffer, larger ones
// go straight to where they are wanted.
class FileBuffer : public std::streambuf {
public:
    FileBuffer(uint64_t start, uint64_t size) : start_(start), size_(size) {}

protected:
    int_type underflow() override {
        if (gptr() < egptr()) return traits_type::to_int_type(*gptr());
        const size_t n = size_t(std::min<uint64_t>(buffer_.size(), size_ - next_));
        if (!n || !read(buffer_.data(), n)) return traits_type::eof();
        setg(buffer_.data(), buffer_.data(), buffer_.data() + n);
        return traits_type::to_int_type(*gptr());
    }
    std::streamsize xsgetn(char* to, std::streamsize wanted) override {
        std::streamsize done = std::min<std::streamsize>(wanted, egptr() - gptr());
        if (done > 0) {
            std::memcpy(to, gptr(), size_t(done));
            gbump(int(done));
        }
        while (done < wanted) {
            const uint64_t left = std::min<uint64_t>(uint64_t(wanted - done), size_ - next_);
            if (!left) break;
            if (left < buffer_.size()) {
                if (underflow() == traits_type::eof()) break;
                const std::streamsize n = std::min<std::streamsize>(std::streamsize(left), egptr() - gptr());
                std::memcpy(to + done, gptr(), size_t(n));
                gbump(int(n));
                done += n;
            } else {
                setg(nullptr, nullptr, nullptr);
                if (!read(to + done, size_t(left))) break;
                done += std::streamsize(left);
            }
        }
        return done;
    }
    pos_type seekoff(off_type by, std::ios_base::seekdir from, std::ios_base::openmode) override {
        const off_type base = from == std::ios_base::beg   ? 0
                              : from == std::ios_base::end ? off_type(size_)
                                                           : off_type(next_) - (egptr() - gptr());
        return seekpos(pos_type(base + by), std::ios_base::in);
    }
    pos_type seekpos(pos_type to, std::ios_base::openmode) override {
        const off_type at = off_type(to);
        if (at < 0 || uint64_t(at) > size_) return pos_type(off_type(-1));
        next_ = uint64_t(at);
        setg(nullptr, nullptr, nullptr);
        return to;
    }

private:
    bool read(char* to, size_t n) {
        const auto from = disc();
        if (!from || !from->read_at(start_ + next_, {reinterpret_cast<uint8_t*>(to), n})) return false;
        next_ += n;
        return true;
    }
    uint64_t start_, size_, next_ = 0;  // next_: where the bytes after the buffer's are
    std::array<char, 8192> buffer_{};
};

// An fstream, which kernel_io.cpp's handles hold, reading from the image.
class FileStream : public std::fstream {
public:
    FileStream(uint64_t start, uint64_t size) : bytes_(start, size) { std::ios::rdbuf(&bytes_); }

private:
    FileBuffer bytes_;
};

}  // namespace

bool mount(const fs::path& image, const fs::path& root, std::string* why) {
    return keep(Xiso::open(qilin::utf8_path(image)), image, root, why);
}

bool mount_descriptor([[maybe_unused]] int fd, [[maybe_unused]] const fs::path& root, std::string* why) {
#if defined(_WIN32)
    *why = "an open file can't be given on Windows";
    return false;
#else
    struct stat facts {};
    if (::fstat(fd, &facts) != 0 || !S_ISREG(facts.st_mode)) {
        *why = "it isn't an open file";
        return false;
    }
    // pread leaves the file's position alone: the warm-up and the game read at once.
    const auto read = [fd](uint64_t offset, std::span<uint8_t> out) {
        while (!out.empty()) {
            const ssize_t n = ::pread(fd, out.data(), out.size(), off_t(offset));
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) return false;
            offset += uint64_t(n);
            out = out.subspan(size_t(n));
        }
        return true;
    };
    return keep(Xiso::open(read, uint64_t(facts.st_size)), {}, root, why);
#endif
}

void unmount() {
    g_mounted.reset();
    const std::lock_guard lock(g_disc_mutex);
    g_disc.reset();
}

bool covers(const fs::path& path) { return name_under(path).has_value(); }

bool readable() {
    const auto from = disc();
    if (!from) return false;
    std::array<uint8_t, 16> bytes{};
    const uint64_t volume = from->partition_offset() + uint64_t(32) * Xiso::kSector;
    if (from->read_at(volume, bytes)) return true;
    if (g_mounted->image.empty()) return false;
    auto again = Xiso::open(qilin::utf8_path(g_mounted->image));
    if (!again || again->files().size() != g_mounted->entries.size() || again->partition_offset() != from->partition_offset()) return false;
    const std::lock_guard lock(g_disc_mutex);
    g_disc = std::make_shared<const Xiso>(std::move(*again));
    return true;
}

fs::file_status status(const fs::path& path, std::error_code& ec) {
    const auto name = name_under(path);
    if (!name) return fs::status(path, ec);
    ec.clear();
    if (name->empty()) return fs::file_status(fs::file_type::directory, fs::perms::owner_read);
    const XisoFile* const found = entry(*name);
    return found ? fs::file_status(found->directory ? fs::file_type::directory : fs::file_type::regular, fs::perms::owner_read)
                 : fs::file_status(fs::file_type::not_found);
}
bool exists(const fs::path& path, std::error_code& ec) { return fs::exists(disc_image::status(path, ec)); }
bool is_directory(const fs::path& path, std::error_code& ec) { return fs::is_directory(disc_image::status(path, ec)); }

fs::path child(const fs::path& folder, const std::string& name) {
    const std::string in = name_under(folder).value_or(std::string());
    const XisoFile* const found = entry((in.empty() ? "" : in + "/") + lower(name));
    if (!found) return folder / name;
    return folder / qilin::native_path(found->path.substr(found->path.rfind('/') + 1));
}

uint64_t size(const fs::path& path) {
    const auto name = name_under(path);
    const XisoFile* const found = name ? entry(*name) : nullptr;
    return found && !found->directory ? found->size : 0;
}

std::vector<fs::path> list(const fs::path& folder) {
    std::vector<fs::path> in_it;
    const std::string in = name_under(folder).value_or(std::string());
    const std::string prefix = in.empty() ? "" : in + "/";
    for (auto it = g_mounted->names.lower_bound(prefix); it != g_mounted->names.end() && it->first.starts_with(prefix); ++it)
        if (it->first.find('/', prefix.size()) == std::string::npos)
            in_it.push_back(folder / qilin::native_path(g_mounted->entries[it->second].path.substr(prefix.size())));
    return in_it;
}

std::vector<fs::path> files() {
    std::vector<fs::path> all;
    if (g_mounted)
        for (const XisoFile& file : g_mounted->entries)
            if (!file.directory) all.push_back(g_mounted->root / qilin::native_path(file.path));
    return all;
}

std::unique_ptr<std::fstream> open(const fs::path& path) {
    const auto name = name_under(path);
    const XisoFile* const found = name ? entry(*name) : nullptr;
    if (!found || found->directory) return nullptr;
    return std::make_unique<FileStream>(found->offset, found->size);
}

}  // namespace qilin::host::disc_image
