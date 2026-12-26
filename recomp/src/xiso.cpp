#include "xiso.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <fstream>
#include <memory>
#include <mutex>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <system_error>
#include <thread>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include "path.hpp"
#include "strf.hpp"

namespace qilin {

namespace {

namespace fs = std::filesystem;

constexpr char kMagic[] = "MICROSOFT*XBOX*MEDIA";  // 20 bytes
constexpr size_t kMagicLen = 20;
constexpr uint32_t kVolumeSector = 32;
// Where the game partition starts: an image of the partition alone, then
// full-disc dumps of an original Xbox disc and of the later disc layouts.
constexpr uint64_t kPartitionOffsets[] = {0, 0x18300000ull, 0x0FD90000ull, 0x02080000ull};
constexpr uint8_t kAttrDirectory = 0x10;
constexpr int kMaxDepth = 64;
constexpr size_t kMaxEntries = 1u << 20;

uint16_t rd16(const uint8_t* p) { return uint16_t(p[0] | (p[1] << 8)); }
uint32_t rd32(const uint8_t* p) { return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24); }

char lower(char c) { return c >= 'A' && c <= 'Z' ? char(c - 'A' + 'a') : c; }
bool same_name(std::string_view a, std::string_view b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) { return lower(x) == lower(y); });
}

bool extract_name_ok(std::string_view name) {
    if (name.empty() || name.back() == '.' || name.back() == ' ' ||
        name.find_first_of("<>:\"/\\|?*") != std::string_view::npos ||
        std::ranges::any_of(name, [](unsigned char c) { return c < 32; }))
        return false;
    std::string device(name.substr(0, name.find('.')));
    while (device.ends_with(' ')) device.pop_back();
    std::ranges::transform(device, device.begin(), lower);
    if (device == "con" || device == "prn" || device == "aux" || device == "nul" ||
        device == "conin$" || device == "conout$")
        return false;
    if (device.starts_with("com") || device.starts_with("lpt")) {
        const std::string_view digit = std::string_view(device).substr(3);
        if ((digit.size() == 1 && digit[0] >= '1' && digit[0] <= '9') ||
            digit == "\xC2\xB9" || digit == "\xC2\xB2" || digit == "\xC2\xB3")
            return false;
    }
    return true;
}

std::expected<fs::path, std::string> extraction_path(std::string_view path) {
    fs::path relative;
    for (;;) {
        const auto slash = path.find('/');
        const std::string_view name = path.substr(0, slash);
        if (!extract_name_ok(name)) return std::unexpected("the disc contains a name that cannot be extracted safely");
        try {
            const fs::path component = native_path(name);
            if (component.has_root_path() || component.has_parent_path())
                return std::unexpected("the disc contains a path that is not relative to the extraction folder");
            relative /= component;
        } catch (const fs::filesystem_error& e) {
            return std::unexpected("cannot convert a disc file name: " + e.code().message());
        } catch (const std::runtime_error&) {  // (libc++, which the downloads have, throws this; MSVC a system_error)
            return std::unexpected("cannot convert a disc file name");
        }
        if (slash == std::string_view::npos) return relative;
        path.remove_prefix(slash + 1);
    }
}

std::string path_error(const char* action, const fs::path& path, const std::error_code& error) {
    return std::string(action) + " " + utf8_path(path) + ": " + error.message();
}

std::expected<fs::file_status, std::string> extraction_status(const fs::path& path) {
    std::error_code ec;
    const auto status = fs::symlink_status(path, ec);
    if (ec == std::errc::no_such_file_or_directory) return fs::file_status(fs::file_type::not_found);
    if (ec) return std::unexpected(path_error("cannot inspect", path, ec));
    if (fs::is_symlink(status)) return std::unexpected("refusing to extract through the link " + utf8_path(path));
#if defined(_WIN32)
    if (fs::exists(status)) {
        const DWORD attributes = GetFileAttributesW(path.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES) {
            const std::error_code error(GetLastError(), std::system_category());
            return std::unexpected(path_error("cannot inspect", path, error));
        }
        if (attributes & FILE_ATTRIBUTE_REPARSE_POINT)
            return std::unexpected("refusing to extract through the reparse point " + utf8_path(path));
    }
#endif
    return status;
}

std::expected<void, std::string> extraction_directory(const fs::path& root, const fs::path& relative) {
    fs::path dir = root;
    for (const auto& part : relative) {
        dir /= part;
        const auto status = extraction_status(dir);
        if (!status) return std::unexpected(status.error());
        if (fs::is_directory(*status)) continue;
        if (fs::exists(*status)) return std::unexpected("the extraction destination is not a directory: " + utf8_path(dir));
        std::error_code ec;
        if (!fs::create_directory(dir, ec)) {
            if (ec) return std::unexpected(path_error("cannot create", dir, ec));
            return std::unexpected("the extraction directory changed while opening it: " + utf8_path(dir));
        }
    }
    return {};
}

// A file replaces its final destination only after both the image read and
// the output close have succeeded. The staging directory is created exclusively.
std::expected<fs::path, std::string> extraction_stage(const fs::path& dest) {
    const fs::path parent = dest.parent_path();
    const std::string filename = utf8_path(dest.filename());
    // A run that was stopped (the launcher closed, the power lost) leaves its
    // folder and the part of a file in it, up to gigabytes: one that nothing
    // has written to for an hour is cleared away.
    auto abandoned = [](const fs::path& stage) {
        std::error_code ec;
        if (!fs::is_directory(fs::symlink_status(stage, ec))) return false;
        const fs::path payload = stage / "payload";
        auto written = fs::last_write_time(payload, ec);
        if (ec) written = fs::last_write_time(stage, ec);
        if (ec || fs::file_time_type::clock::now() - written < std::chrono::hours(1)) return false;
        fs::remove(payload, ec);
        return fs::remove(stage, ec);  // (kept if it holds anything else)
    };
    for (unsigned n = 0; n < 256; ++n) {
        const std::string name = ".qilin-extract-" + std::to_string(n);
        if (same_name(name, filename)) continue;
        const fs::path stage = parent / name;
        std::error_code ec;
        if (fs::create_directory(stage, ec) || (abandoned(stage) && fs::create_directory(stage, ec))) return stage;
        if (ec && ec != std::errc::file_exists) return std::unexpected(path_error("cannot create", stage, ec));
    }
    return std::unexpected("cannot make a temporary extraction directory in " + utf8_path(parent));
}

// The finished file over its destination. On Windows a virus scanner often
// holds a file just written for a moment: tried again for up to two seconds.
void put_in_place(const fs::path& from, const fs::path& to, std::error_code& ec) {
    fs::rename(from, to, ec);
#if defined(_WIN32)
    for (int n = 0; n < 40 && (ec.value() == ERROR_ACCESS_DENIED || ec.value() == ERROR_SHARING_VIOLATION); ++n) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        fs::rename(from, to, ec);
    }
#endif
}

}  // namespace

namespace {

bool read_image(std::ifstream& file, uint64_t offset, std::span<uint8_t> out) {
    file.clear();
    file.seekg(std::streamoff(offset));
    return bool(file.read(reinterpret_cast<char*>(out.data()), std::streamsize(out.size())));
}

std::streamoff image_size(std::ifstream& file) {
    file.seekg(0, std::ios::end);
    return file.tellg();
}

// A split image's part n beside its first: NAME.1.iso -> NAME.n.iso.
// nullopt: the name isn't a first part's.
std::optional<fs::path> split_part(const fs::path& first, int n) {
    const fs::path stem = first.stem();
    if (stem.extension() != ".1") return std::nullopt;
    fs::path part = stem.stem();
    part += "." + std::to_string(n);
    part += first.extension();
    return first.parent_path() / part;
}

std::expected<uint64_t, std::string> find_volume_descriptor(
    const Xiso::ReadFn& read, uint64_t size, std::span<uint8_t, Xiso::kSector> vd) {
    constexpr uint32_t kSector = Xiso::kSector;
    std::string problem;
    for (uint64_t part : kPartitionOffsets) {
        const uint64_t at = part + uint64_t(kVolumeSector) * kSector;
        if (at + kSector > size) continue;
        if (!read(at, vd)) {
            if (problem.empty()) problem = strf("cannot read the volume descriptor at %#llx", static_cast<unsigned long long>(at));
            continue;
        }
        if (std::memcmp(vd.data(), kMagic, kMagicLen) != 0) continue;
        if (std::memcmp(vd.data() + kSector - kMagicLen, kMagic, kMagicLen) != 0) {
            problem = strf("the volume descriptor at %#llx has no closing signature", static_cast<unsigned long long>(at));
            continue;
        }
        return part;
    }
    if (!problem.empty()) return std::unexpected(std::move(problem));
    return std::unexpected(std::string("not an Xbox disc image: no volume descriptor (\"") + kMagic + "\") where one should be");
}

}  // namespace

bool Xiso::has_volume_descriptor(const fs::path& path) {
    std::error_code ec;
    if (!fs::is_regular_file(path, ec)) return false;
    std::ifstream file(path, std::ios::binary);
    const std::streamoff size = image_size(file);
    if (size < 0) return false;
    uint8_t vd[kSector];
    return find_volume_descriptor([&file](uint64_t offset, std::span<uint8_t> out) {
        return read_image(file, offset, out);
    }, uint64_t(size), vd).has_value();
}

std::string Xiso::other_kind(const fs::path& path) {
    std::error_code ec;
    if (!fs::is_regular_file(path, ec)) return {};
    // A later part of a split image: nothing in it says so but its name.
    const fs::path stem = path.stem();
    const std::string number = utf8_path(stem.extension());
    if (number.size() == 2 && number[1] >= '2' && number[1] <= '9') {
        fs::path first = stem.stem();
        first += ".1";
        first += path.extension();
        if (has_volume_descriptor(path.parent_path() / first))
            return "part " + number.substr(1) + " of a disc image split into several files: choose the first one, " + utf8_path(first);
    }
    std::ifstream file(path, std::ios::binary);
    const std::streamoff size = image_size(file);
    if (size == 0) return "an empty file: the copy or download that made it failed";
    if (size < 16) return {};
    std::array<uint8_t, 16> head{};
    if (!read_image(file, 0, head)) return {};
    auto starts = [&](std::string_view magic) { return std::memcmp(head.data(), magic.data(), magic.size()) == 0; };
    const char* archive = starts("PK\x03\x04") ? "a zip archive" : starts("7z\xBC\xAF\x27\x1C") ? "a 7z archive" : starts("Rar!\x1A\x07") ? "a rar archive" : nullptr;
    if (archive) return std::string(archive) + ", not a disc image: unpack it, and choose what was in it";
    const char* packed = starts("MComprHD") ? "CHD" : starts("CISO") ? "CSO" : starts("CCIM") ? "CCI" : nullptr;
    if (packed) return std::string("a compressed disc image (") + packed + "): turn it back into a plain .iso first, with the tool that made it";
    // The ISO 9660 volume of an ordinary disc, in its sector 16. A whole
    // copy of an Xbox disc starts with one too (a short DVD video), all
    // that a PC's own drive sees of the disc.
    std::array<uint8_t, 6> volume{};
    if (size >= 17 * std::streamoff(kSector) && read_image(file, 16 * kSector, volume) && std::memcmp(volume.data(), "\x01" "CD001", 6) == 0)
        return "an ordinary CD or DVD image, without an Xbox game partition. Copied from an Xbox disc, it is only the short video every "
               "Xbox disc starts with: most PC drives can't read further, so the copy has to be made with an Xbox or a drive that can";
    return {};
}

std::expected<Xiso, std::string> Xiso::open(const std::string& path) {
    struct FileReader {
        struct Part {
            std::ifstream file;
            uint64_t start, size;  // in the whole image
        };
        std::vector<Part> parts;
        uint64_t size = 0;
        std::mutex mutex;

        bool add(const fs::path& name) {
            std::ifstream file(name, std::ios::binary);
            const std::streamoff bytes = file ? image_size(file) : std::streamoff(-1);
            if (bytes < 0) return false;
            parts.push_back({std::move(file), size, uint64_t(bytes)});
            size += uint64_t(bytes);
            return true;
        }
        bool read(uint64_t offset, std::span<uint8_t> out) {
            std::lock_guard lock(mutex);
            for (Part& part : parts) {
                if (out.empty()) break;
                if (offset >= part.start + part.size) continue;
                const uint64_t at = offset - part.start;
                const size_t n = size_t(std::min<uint64_t>(out.size(), part.size - at));
                if (!read_image(part.file, at, out.first(n))) return false;
                offset += n;
                out = out.subspan(n);
            }
            return out.empty();
        }
    };
    const fs::path name = native_path(path);
    std::error_code ec;
    if (!fs::is_regular_file(name, ec)) return std::unexpected("not a readable regular file: " + path);
    auto reader = std::make_shared<FileReader>();
    if (!reader->add(name)) return std::unexpected("cannot open " + path);
    std::optional<fs::path> missing;  // the first part that isn't there
    for (int n = 2; n <= 9 && !missing; ++n) {
        auto part = split_part(name, n);
        if (!part) break;
        if (!fs::is_regular_file(*part, ec)) missing = std::move(part);
        else if (!reader->add(*part)) return std::unexpected("cannot open " + utf8_path(*part));
    }
    const uint64_t size = reader->size;
    auto disc = open([reader](uint64_t offset, std::span<uint8_t> out) { return reader->read(offset, out); }, size);
    if (disc) return disc;
    if (missing && has_volume_descriptor(name))
        return std::unexpected(disc.error() + " (the disc image is split into several files, and " + utf8_path(missing->filename()) +
                               " isn't beside this one)");
    if (const std::string kind = other_kind(name); !kind.empty() && !has_volume_descriptor(name))
        return std::unexpected("not an Xbox disc image but " + kind);
    return disc;
}

std::expected<Xiso, std::string> Xiso::open(ReadFn read, uint64_t size) {
    if (!read) return std::unexpected("no disc reader supplied");
    uint8_t vd[kSector];
    auto partition = find_volume_descriptor(read, size, vd);
    if (!partition) return std::unexpected(std::move(partition.error()));
    Xiso x;
    x.partition_ = *partition;
    x.size_ = size;
    x.read_ = std::move(read);
    const uint32_t root_sector = rd32(vd + 20), root_size = rd32(vd + 24);
    if (root_size != 0) {  // an empty disc has no root directory table
        if (auto r = x.walk(root_sector, root_size, "", 0); !r) return std::unexpected(r.error());
    }
    return x;
}

std::expected<void, std::string> Xiso::walk(uint32_t sector, uint32_t size, const std::string& prefix, int depth) {
    const std::string where = prefix.empty() ? std::string("the root directory") : "directory " + prefix;
    if (depth > kMaxDepth) return std::unexpected(where + " is nested too deeply (a loop?)");
    const uint64_t at = partition_ + uint64_t(sector) * kSector;
    if (at + size > size_ || size > (64u << 20)) return std::unexpected(where + strf(" (sector %u, %u bytes) is outside the image", sector, size));
    if (!active_directories_.insert(at).second) return std::unexpected(where + ": directory cycle");
    struct ActiveDirectory {
        std::set<uint64_t>& active;
        uint64_t offset;
        ~ActiveDirectory() { active.erase(offset); }
    } active{active_directories_, at};
    std::vector<uint8_t> dir(size);
    if (!read_(at, dir)) return std::unexpected("cannot read " + where);

    // In-order walk of the tree, without recursion; `seen` catches loops.
    struct Entry {
        std::string name;
        uint32_t sector, size;
        bool directory;
    };
    std::vector<Entry> entries;
    std::set<uint32_t> seen;
    std::map<uint32_t, uint32_t> records;
    std::vector<uint32_t> stack;  // entry offsets whose left subtree is being walked
    uint32_t cur = 0;
    bool descend = true;
    auto check = [&](uint32_t off) -> std::expected<void, std::string> {
        if (uint64_t(off) + 14 > size) return std::unexpected(where + strf(": an entry at %#x is past its end", off));
        const uint8_t len = dir[off + 13];
        if (len == 0 || uint64_t(off) + 14 + len > size) return std::unexpected(where + strf(": the entry at %#x has a bad name length", off));
        return {};
    };
    // A directory table that is empty, or whose first entry is padding, has no entries.
    if (size >= 2 && rd16(dir.data()) == 0xFFFF) return {};
    if (size < 14) return std::unexpected(where + ": truncated directory table");
    while (true) {
        if (descend) {
            if (auto c = check(cur); !c) return c;
            if (!seen.insert(cur).second) return std::unexpected(where + strf(": its tree loops at %#x", cur));
            const uint32_t record_end = cur + 14 + dir[cur + 13];
            const auto next = records.lower_bound(cur);
            if ((next != records.end() && next->first < record_end) ||
                (next != records.begin() && std::prev(next)->second > cur))
                return std::unexpected(where + ": overlapping directory entries");
            records.emplace(cur, record_end);
            if (++entry_count_ > kMaxEntries) return std::unexpected("the disc has too many entries");
            if (seen.size() > kMaxEntries) return std::unexpected(where + " has too many entries");
            const uint32_t left = rd16(&dir[cur]);
            stack.push_back(cur);
            if (left != 0 && left != 0xFFFF) {
                cur = left * 4;
                continue;
            }
        }
        if (stack.empty()) break;
        cur = stack.back();
        stack.pop_back();
        const uint8_t* e = &dir[cur];
        entries.push_back({std::string(reinterpret_cast<const char*>(e + 14), e[13]), rd32(e + 4), rd32(e + 8), (e[12] & kAttrDirectory) != 0});
        const uint32_t right = rd16(e + 2);
        if (right != 0 && right != 0xFFFF) {
            cur = right * 4;
            descend = true;
        } else {
            descend = false;
        }
    }
    std::set<std::string> names;
    for (const Entry& e : entries) {
        if (std::ranges::any_of(e.name, [](unsigned char c) { return c < 32; }))
            return std::unexpected(where + ": control character in a file name");
        std::string key = e.name;
        std::ranges::transform(key, key.begin(), lower);
        if (!names.insert(key).second) return std::unexpected(where + ": duplicate file name " + e.name);
        if (e.name.find('/') != std::string::npos || e.name.find('\\') != std::string::npos || e.name == "." || e.name == "..")
            return std::unexpected(where + ": an entry's name is not a plain file name");
        const std::string path = prefix.empty() ? e.name : prefix + "/" + e.name;
        const uint64_t off = partition_ + uint64_t(e.sector) * kSector;
        if (e.size != 0 && off + e.size > size_) return std::unexpected(path + strf(" (sector %u, %u bytes) is outside the image", e.sector, e.size));
        // Empty entries occupy no sectors and can carry an unused sector pointer.
        files_.push_back({path, e.size ? off : std::min(off, size_), e.size, e.directory});
        if (e.directory && e.size != 0)
            if (auto r = walk(e.sector, e.size, path, depth + 1); !r) return r;
    }
    return {};
}

const XisoFile* Xiso::find(std::string_view path) const {
    for (const XisoFile& f : files_)
        if (same_name(f.path, path)) return &f;
    return nullptr;
}

std::expected<std::vector<uint8_t>, std::string> Xiso::read(const XisoFile& f) const {
    if (f.directory) return std::unexpected(f.path + " is a directory");
    if (f.offset > size_ || f.size > size_ - f.offset) return std::unexpected(f.path + " extends outside the disc image");
    if (f.size && !read_) return std::unexpected("no disc reader supplied");
    std::vector<uint8_t> out(f.size);
    if (!out.empty() && !read_(f.offset, out)) return std::unexpected("cannot read " + f.path);
    return out;
}

std::expected<void, std::string> Xiso::copy(const XisoFile& f, std::ostream& out, std::span<uint8_t> buffer) const {
    if (f.directory) return std::unexpected(f.path + " is a directory");
    if (f.offset > size_ || f.size > size_ - f.offset)
        return std::unexpected(f.path + " extends outside the disc image");
    if (f.size && !read_) return std::unexpected("no disc reader supplied");
    if (f.size && buffer.empty()) return std::unexpected("no buffer available to copy " + f.path);
    for (uint64_t pos = 0; pos < f.size;) {
        const auto chunk = buffer.first(size_t(std::min<uint64_t>(buffer.size(), f.size - pos)));
        if (!read_(f.offset + pos, chunk)) return std::unexpected("cannot read " + f.path);
        out.write(reinterpret_cast<const char*>(chunk.data()), std::streamsize(chunk.size()));
        if (!out) return std::unexpected("cannot write " + f.path + " (is the disk full?)");
        pos += chunk.size();
    }
    return {};
}

std::expected<XisoExtraction, std::string> extract_xiso(const Xiso& disc, const fs::path& image, const fs::path& root,
                                                       std::string_view only) {
    std::string want(only);
    std::ranges::replace(want, '\\', '/');
    while (want.ends_with('/')) want.pop_back();
    // From the disc's root, as `qilin disc` lists it: "/bundles" is "bundles".
    while (want.starts_with('/')) want.erase(0, 1);
    const bool all = want.empty();

    struct Entry {
        const XisoFile* file;
        fs::path relative;
    };
    std::vector<Entry> entries;
    for (const auto& file : disc.files()) {
        const std::string_view name(file.path);
        const bool below = name.size() > want.size() && name[want.size()] == '/' && same_name(name.substr(0, want.size()), want);
        if (!all && !below && !same_name(name, want)) continue;
        auto relative = extraction_path(name);
        if (!relative) return std::unexpected(relative.error());
        entries.push_back({&file, std::move(*relative)});
    }
    if (entries.empty() && !all) return std::unexpected("nothing on the disc is named " + want);

    std::error_code ec;
    fs::create_directories(root, ec);
    if (ec) return std::unexpected(path_error("cannot create", root, ec));
    if (const auto status = extraction_status(root); !status) return std::unexpected(status.error());
    fs::path output_root = fs::canonical(root, ec);
    if (ec) return std::unexpected(path_error("cannot open", root, ec));
#if defined(_WIN32)
    // Given as \\?\C:\..., for the files past 260 characters: canonical takes that off.
    if (root.native().starts_with(L"\\\\?\\") && !output_root.native().starts_with(L"\\\\?\\"))
        output_root = output_root.native().starts_with(L"\\\\") ? fs::path(L"\\\\?\\UNC\\" + output_root.native().substr(2))
                                                              : fs::path(L"\\\\?\\" + output_root.native());
#endif
    // A disc is several gigabytes: said before the copy, not when the disk is
    // full. Files already there give their space back as they are replaced.
    uint64_t needed = 0;
    for (const auto& [file, relative] : entries) {
        if (file->directory) continue;
        const auto there = fs::file_size(output_root / relative, ec);
        if (ec || there < file->size) needed += file->size - (ec ? 0 : there);
    }
    if (const auto space = fs::space(output_root, ec); !ec && space.available < needed)
        return std::unexpected(strf("not enough free space in %s: the disc's files need %llu MB more, and %llu MB are free",
                                    utf8_path(output_root).c_str(), static_cast<unsigned long long>((needed >> 20) + 1),
                                    static_cast<unsigned long long>(space.available >> 20)));
    std::vector<uint8_t> buffer(1u << 20);
    XisoExtraction result;
    for (const auto& [file, relative] : entries) {
        const auto made = extraction_directory(output_root, file->directory ? relative : relative.parent_path());
        if (!made) return std::unexpected(made.error());
        if (file->directory) continue;
        const fs::path dest = output_root / relative;
        const auto status = extraction_status(dest);
        if (!status) return std::unexpected(status.error());
        if (fs::exists(*status)) {
            if (!fs::is_regular_file(*status)) return std::unexpected("the extraction destination is not a file: " + utf8_path(dest));
            if (fs::equivalent(dest, image, ec)) return std::unexpected("refusing to overwrite the source disc image: " + utf8_path(dest));
            if (ec) return std::unexpected(path_error("cannot check", dest, ec));
        }
        const auto stage = extraction_stage(dest);
        if (!stage) return std::unexpected(stage.error());
        struct StagedFile {
            fs::path directory, file;
            ~StagedFile() {
                std::error_code error;
                fs::remove(file, error);
                fs::remove(directory, error);
            }
        } staged{*stage, *stage / "payload"};
        std::ofstream stream(staged.file, std::ios::binary);
        if (!stream) return std::unexpected("cannot open a temporary output file for " + utf8_path(dest));
        if (const auto copied = disc.copy(*file, stream, buffer); !copied) return std::unexpected(copied.error());
        stream.close();
        if (!stream) return std::unexpected("cannot finish writing " + utf8_path(dest) + " (is the disk full?)");
        put_in_place(staged.file, dest, ec);
        if (ec) return std::unexpected(path_error("cannot replace", dest, ec));
        ++result.files;
        result.bytes += file->size;
    }
    return result;
}

}  // namespace qilin
