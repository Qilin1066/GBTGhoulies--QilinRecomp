// The game's saves as a whole (see saves.hpp).
#include "saves.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <system_error>
#include <thread>
#include <utility>

#include "file_store.hpp"
#include "file_time.hpp"
#include "path.hpp"

namespace qilin::platform::saves {
namespace fs = std::filesystem;
namespace {

constexpr std::string_view kTitle = "4d530053";
constexpr std::string_view kPrefix = "ghoulies-saves-", kSuffix = ".zip";
constexpr uint64_t kMost = uint64_t(256) << 20;  // all the saves together: far past what the console's could take in practice

char lower(char ch) { return ch >= 'A' && ch <= 'Z' ? char(ch - 'A' + 'a') : ch; }
std::string lower(std::string_view s) {
    std::string out(s);
    for (char& ch : out) ch = lower(ch);
    return out;
}

void say(std::string* error, std::string why) {
    if (error) *error = std::move(why);
}

// ---- times
int64_t unix_time(const fs::path& p) {
    std::error_code ec;
    const auto t = fs::last_write_time(p, ec);
    if (ec) return 0;
    return std::chrono::floor<std::chrono::seconds>(qilin::unix_time(t)).count();
}
void set_unix_time(const fs::path& p, int64_t time) {
    if (time <= 0) return;
    std::error_code ec;
    const std::chrono::microseconds began = qilin::unix_time(fs::file_time_type{});  // (the file clock's beginning)
    fs::last_write_time(p, fs::file_time_type(std::chrono::duration_cast<fs::file_time_type::duration>(std::chrono::seconds(time) - began)), ec);
}
std::tm local(int64_t time) {
    std::tm out{};
    const std::time_t t = std::time_t(time);
#if defined(_WIN32)
    localtime_s(&out, &t);
#else
    localtime_r(&t, &out);
#endif
    return out;
}

// ---- names
// A path in the archive as the title's own ("UDATA/4d530053/..."), without
// the folders above it, or "" for anything else: another title's, a file at
// the top, or a name that would leave the folder or that a host reads as
// something else than one name (a drive, a stream, a device).
std::string own_name(std::string_view name) {
    std::vector<std::string> parts;
    for (size_t at = 0; at <= name.size();) {
        const size_t end = std::min(name.find_first_of("/\\", at), name.size());
        parts.emplace_back(name.substr(at, end - at));
        at = end + 1;
    }
    size_t first = parts.size();
    for (size_t k = 0; k + 2 < parts.size() && first == parts.size(); ++k)
        if (const std::string top = lower(parts[k]); (top == "udata" || top == "tdata") && lower(parts[k + 1]) == kTitle) first = k;
    if (first == parts.size()) return {};
    std::string out = lower(parts[first]) == "udata" ? "UDATA/" : "TDATA/";
    out += kTitle;
    for (size_t k = first + 2; k < parts.size(); ++k) {
        const std::string& part = parts[k];
        if (part.empty() || part.size() > 42 || part.find_first_not_of('.') == std::string::npos || part.back() == '.' || part.back() == ' ') return {};
        for (const char ch : part)
            if (uint8_t(ch) < 0x20 || std::string_view("<>:\"|?*").contains(ch)) return {};
        const std::string stem = lower(std::string_view(part).substr(0, part.find('.')));
        if (stem == "con" || stem == "prn" || stem == "aux" || stem == "nul") return {};
        if (stem.size() == 4 && (stem.starts_with("com") || stem.starts_with("lpt")) && stem[3] >= '0' && stem[3] <= '9') return {};
        out += '/' + part;
    }
    return out;
}

// The file `name` under `partition`, each folder and the file itself by the
// name it has there, whatever its case.
fs::path place(const fs::path& partition, std::string_view name) {
    fs::path p = partition;
    for (size_t at = 0; at <= name.size();) {
        const size_t end = std::min(name.find('/', at), name.size());
        p = existing_any_case(p / native_path(name.substr(at, end - at)));
        at = end + 1;
    }
    return p;
}

// ---- the archive
uint32_t crc32(std::string_view bytes) {
    static constexpr auto table = [] {
        std::array<uint32_t, 256> t{};
        for (uint32_t k = 0; k < 256; ++k) {
            uint32_t c = k;
            for (int bit = 0; bit < 8; ++bit) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            t[k] = c;
        }
        return t;
    }();
    uint32_t c = 0xFFFFFFFFu;
    for (const char ch : bytes) c = table[(c ^ uint8_t(ch)) & 0xFF] ^ (c >> 8);
    return ~c;
}
void put16(std::string& out, uint32_t v) { out += char(v & 0xFF), out += char(v >> 8 & 0xFF); }
void put32(std::string& out, uint32_t v) { put16(out, v & 0xFFFF), put16(out, v >> 16); }
uint32_t get16(std::string_view in, size_t at) { return uint32_t(uint8_t(in[at])) | uint32_t(uint8_t(in[at + 1])) << 8; }
uint32_t get32(std::string_view in, size_t at) { return get16(in, at) | get16(in, at + 2) << 16; }

uint32_t dos_time(int64_t time) {
    const std::tm t = local(time);
    if (time <= 0 || t.tm_year < 80 || t.tm_year > 207) return 0x00210000;  // 1980-01-01
    return uint32_t(t.tm_year - 80) << 25 | uint32_t(t.tm_mon + 1) << 21 | uint32_t(t.tm_mday) << 16 | uint32_t(t.tm_hour) << 11 |
           uint32_t(t.tm_min) << 5 | uint32_t(t.tm_sec / 2);
}
int64_t from_dos_time(uint32_t v) {
    std::tm t{};
    t.tm_year = int(v >> 25) + 80, t.tm_mon = int(v >> 21 & 15) - 1, t.tm_mday = int(v >> 16 & 31);
    t.tm_hour = int(v >> 11 & 31), t.tm_min = int(v >> 5 & 63), t.tm_sec = int(v & 31) * 2;
    t.tm_isdst = -1;
    return std::max<int64_t>(0, int64_t(std::mktime(&t)));
}

// SaveMeta.xbx: UTF-16LE text, "Name=<what the player typed>" on a line.
std::string meta_name(std::string_view bytes) {
    std::u16string text;
    for (size_t k = bytes.starts_with("\xFF\xFE") ? 2 : 0; k + 1 < bytes.size(); k += 2) text += char16_t(get16(bytes, k));
    const size_t at = text.find(u"Name=");
    if (at == std::u16string::npos) return {};
    const std::u16string name = text.substr(at + 5, text.find_first_of(u"\r\n", at) - at - 5);
    std::string out;
    for (size_t k = 0; k < name.size(); ++k) {
        uint32_t cp = name[k];
        if (cp >= 0xD800 && cp < 0xDC00 && k + 1 < name.size() && name[k + 1] >= 0xDC00 && name[k + 1] < 0xE000)
            cp = 0x10000 + ((cp - 0xD800) << 10) + (uint32_t(name[++k]) - 0xDC00);
        else if (cp < 0x20 || (cp >= 0xD800 && cp < 0xE000)) cp = '?';
        if (cp < 0x80) out += char(cp);
        else if (cp < 0x800) out += char(0xC0 | cp >> 6), out += char(0x80 | (cp & 0x3F));
        else if (cp < 0x10000) out += char(0xE0 | cp >> 12), out += char(0x80 | (cp >> 6 & 0x3F)), out += char(0x80 | (cp & 0x3F));
        else out += char(0xF0 | cp >> 18), out += char(0x80 | (cp >> 12 & 0x3F)), out += char(0x80 | (cp >> 6 & 0x3F)), out += char(0x80 | (cp & 0x3F));
    }
    return out;
}

bool same(const std::vector<File>& a, const std::vector<File>& b) {
    return std::ranges::equal(a, b, [](const File& x, const File& y) { return x.name == y.name && x.bytes == y.bytes; });
}
void sort(std::vector<File>& files) { std::ranges::sort(files, {}, &File::name); }

// (Windows: the files of the saves and the backups pass its 260 characters in a
// long data folder. For the system alone: what is shown and kept in a file is
// the path as it was given.)
fs::path long_form(const fs::path& folder) {
    std::error_code ec;
    const fs::path whole = fs::absolute(folder, ec);
    return ec ? folder : long_folder(whole);
}
fs::path asked_file(const fs::path& data) { return long_form(data) / "restore-saves.txt"; }
fs::path begun_file(const fs::path& data) { return long_form(data) / "restore-saves-begun.txt"; }
std::optional<fs::path> named_in(const fs::path& file) {
    std::string text;
    if (!read_file(file, text)) return std::nullopt;
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == ' ')) text.pop_back();
    if (text.empty()) return std::nullopt;
    return native_path(text);
}

bool unfinished(std::string_view name) { return name.starts_with(".qilin.tmp.write."); }  // file_store.cpp's temporaries
// Nothing in it: what a stop between emptying a file and writing it leaves,
// or a power cut before its bytes reached the disk (its size did).
bool blank(std::string_view bytes) { return bytes.find_first_not_of('\0') == std::string_view::npos; }
// The files of a save that are never all zeros: text, and one with a signature.
bool never_zeros(const fs::path& file) {
    const std::string name = lower(utf8_path(file.filename()));
    return name == "progress.xsv" || name == "savemeta.xbx";
}

// ---- the note of a change under way (note_change): a line, "qilin change",
// before or written, the size and the checksum of the bytes after it.
constexpr const char* kChangeNote = ".changing";
constexpr uint64_t kMostNoted = uint64_t(1) << 20;

struct Noted {
    bool written = false;
    std::string bytes;
};
std::optional<Noted> parse_note(std::string_view text) {
    const size_t line = text.find('\n');
    if (line == std::string_view::npos || line > 80) return std::nullopt;
    char what[9] = "";
    unsigned long long size = 0;
    unsigned crc = 0;
    if (std::sscanf(std::string(text.substr(0, line)).c_str(), "qilin change %8s %llu %x", what, &size, &crc) != 3) return std::nullopt;
    const std::string_view state = what, bytes = text.substr(line + 1);
    if ((state != "before" && state != "written") || bytes.size() != size || crc32(bytes) != crc) return std::nullopt;
    return Noted{state == "written", std::string(bytes)};
}

// Whether `now` is what a stop left of a save. Of one the game had closed, its
// bytes are known: a part of them, zeros where the disk didn't get them.
// (Anything else is a save from elsewhere, or the one before.) Of one it was
// still writing, only the one before: shorter than that, or nothing in it.
bool cut_off(std::string_view now, const Noted& noted) {
    if (now == noted.bytes) return false;
    if (!noted.written) return now.size() < noted.bytes.size() || blank(now);
    return now.size() <= noted.bytes.size() && std::ranges::equal(now, noted.bytes.substr(0, now.size()), [](char is, char was) { return is == was || is == 0; });
}

// The saves with a note put back where they are cut off.
void mend_noted(const fs::path& data, const fs::path& top, std::vector<std::string>& mended) {
    const fs::path partition = data / "partition1", histories = data / "save-history" / "partition1";
    std::vector<fs::path> folders, left_over;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(histories, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code entry;
        if (!it->is_regular_file(entry)) continue;
        if (it->path().filename() == kChangeNote) folders.push_back(it->path().parent_path());
        else if (unfinished(utf8_path(it->path().filename()))) left_over.push_back(it->path());  // (a stop in the middle of a note)
    }
    for (const fs::path& file : left_over) fs::remove(file, ec);
    for (const fs::path& folder : folders) {
        const fs::path rest = folder.lexically_relative(histories), save = partition / rest;
        const std::string name = utf8_path(rest);
        std::string text, now;
        std::error_code there;
        const auto status = fs::status(save, there);
        if (status.type() == fs::file_type::not_found) {  // deleted: it isn't brought back
            forget_change(folder);
            continue;
        }
        if (!read_file(folder / kChangeNote, text) || !read_file(save, now)) {
            std::fprintf(stderr, "qilin: %s was being saved when the last run ended, and it or its copy can't be read now; looked at again at the next start\n", name.c_str());
            continue;
        }
        const auto noted = parse_note(text);
        if (noted && cut_off(now, *noted)) {
            if (!blank(now)) (void)atomic_write(folder / "cut-off.bin", now);
            if (!atomic_write(save, noted->bytes)) {
                std::fprintf(stderr, "qilin: %s was cut off when the last run ended and can't be put back now; tried again at the next start\n", name.c_str());
                continue;
            }
            const fs::path short_name = save.lexically_relative(top);
            mended.push_back(short_name.empty() || *short_name.begin() == ".." ? name : utf8_path(short_name));
        }
        forget_change(folder);
    }
}

}  // namespace

bool note_change(const fs::path& history, std::string_view bytes, bool written) {
    if (bytes.size() > kMostNoted) {
        forget_change(history);
        return false;
    }
    char line[80];
    std::snprintf(line, sizeof line, "qilin change %s %llu %08x\n", written ? "written" : "before", static_cast<unsigned long long>(bytes.size()),
                  static_cast<unsigned>(crc32(bytes)));
    return atomic_write(history / kChangeNote, line + std::string(bytes));
}
void forget_change(const fs::path& history) {
    // (Tried again for half a second: an antivirus may hold a note just written, and one left could undo a later save.)
    for (int tries = 0; tries < 50; ++tries) {
        std::error_code ec;
        fs::remove(history / kChangeNote, ec);
        if (!ec) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
}
bool keep_change(const fs::path& history, std::string_view now) {
    std::string text;
    if (!read_file(history / kChangeNote, text)) return false;
    const auto noted = parse_note(text);
    if (!noted || !cut_off(now, *noted)) return false;
    return !noted->written || note_change(history, noted->bytes, false);
}

std::optional<std::string> noted_before(const fs::path& history) {
    std::string text;
    if (!read_file(history / kChangeNote, text)) return std::nullopt;
    auto noted = parse_note(text);
    if (!noted || noted->written) return std::nullopt;
    return std::move(noted->bytes);
}

bool collect(const fs::path& given, std::vector<File>& files, std::string* error) {
    const fs::path partition = long_form(given);
    files.clear();
    uint64_t total = 0;
    for (const char* top : {"UDATA", "TDATA"}) {
        const fs::path title = place(partition, std::string(top) + "/" + std::string(kTitle));
        std::error_code ec;
        if (!fs::is_directory(title, ec)) continue;
        const auto failed = [&](const fs::path& at, const std::string& why) {
            say(error, utf8_path(at.filename()) + " can't be read" + (why.empty() ? "" : " (" + why + ")"));
            files.clear();
            return false;
        };
        fs::recursive_directory_iterator it(title, ec);
        for (const fs::recursive_directory_iterator end; !ec && it != end; it.increment(ec)) {
            std::error_code entry;
            if (!it->is_regular_file(entry) || unfinished(utf8_path(it->path().filename()))) continue;
            File f;
            f.name = own_name(std::string(top) + "/" + std::string(kTitle) + "/" + utf8_path(it->path().lexically_relative(title)));
            if (f.name.empty()) continue;  // not a name the console's file system can hold: not the game's
            total += it->file_size(entry);
            if (entry || total > kMost) return failed(it->path(), entry ? entry.message() : "the saves' folder is too large");
            if (!read_file(it->path(), f.bytes)) return failed(it->path(), "");
            f.time = unix_time(it->path());
            files.push_back(std::move(f));
        }
        if (ec) return failed(title, ec.message());
    }
    sort(files);
    return true;
}

std::vector<Save> list(const std::vector<File>& files) {
    std::vector<Save> out;
    const std::string top = "UDATA/" + std::string(kTitle) + "/";
    for (const File& f : files) {
        if (!f.name.starts_with(top)) continue;
        const size_t end = f.name.find('/', top.size());
        if (end == std::string::npos) continue;  // the title's own name and pictures
        const std::string folder = f.name.substr(top.size(), end - top.size());
        auto save = std::ranges::find(out, folder, &Save::folder);
        if (save == out.end()) out.push_back({folder, {}, 0, 0, "its progress.xsv is missing"}), save = std::prev(out.end());
        save->bytes += f.bytes.size();
        const std::string file = lower(std::string_view(f.name).substr(end + 1));
        if (file == "savemeta.xbx") save->name = meta_name(f.bytes);
        if (file == "progress.xsv") {
            save->time = f.time;
            // The game writes it whole, signed, 1 KB: empty is what a stop or a lost disk cache leaves.
            save->trouble = blank(f.bytes) ? "its progress.xsv is empty" : "";
        }
    }
    return out;
}

std::string pack(const std::vector<File>& files) {
    std::string out, directory;
    for (const File& f : files) {
        const uint32_t at = uint32_t(out.size()), crc = crc32(f.bytes), when = dos_time(f.time), size = uint32_t(f.bytes.size());
        std::string common;
        put16(common, 0x0800);  // the name is UTF-8
        put16(common, 0);       // stored
        put32(common, when);
        put32(common, crc);
        put32(common, size);
        put32(common, size);
        put16(common, uint32_t(f.name.size()));
        put16(common, 0);
        out += "PK\3\4";
        put16(out, 20);
        out += common + f.name + f.bytes;
        directory += "PK\1\2";
        put16(directory, 20);
        put16(directory, 20);
        directory += common;
        put16(directory, 0), put16(directory, 0), put16(directory, 0);
        put32(directory, 0);
        put32(directory, at);
        directory += f.name;
    }
    const uint32_t at = uint32_t(out.size());
    out += directory;
    out += "PK\5\6";
    put32(out, 0);
    put16(out, uint32_t(files.size())), put16(out, uint32_t(files.size()));
    put32(out, uint32_t(directory.size()));
    put32(out, at);
    put16(out, 0);
    return out;
}

std::optional<std::vector<File>> unpack(std::string_view in, std::string* error) {
    const auto fail = [&](const char* why) {
        say(error, why);
        return std::nullopt;
    };
    // The end record, within the last 64 KB (a comment may follow it).
    size_t end = in.size() < 22 ? std::string_view::npos : in.rfind("PK\5\6", in.size() - 22);
    if (end == std::string_view::npos || in.size() - end > 22 + 0xFFFF) return fail("it isn't a .zip file, or its end is missing");
    const uint32_t count = get16(in, end + 10);
    size_t at = get32(in, end + 16);
    std::vector<File> files;
    uint64_t total = 0;
    for (uint32_t k = 0; k < count; ++k) {
        if (at > end || end - at < 46 || in.substr(at, 4) != "PK\1\2") return fail("the .zip file is damaged");
        const uint32_t method = get16(in, at + 10), when = get32(in, at + 12), crc = get32(in, at + 16), size = get32(in, at + 24),
                       packed = get32(in, at + 20), name_size = get16(in, at + 28), extra = get16(in, at + 30), comment = get16(in, at + 32),
                       local_at = get32(in, at + 42);
        if (end - at - 46 < name_size) return fail("the .zip file is damaged");
        File f;
        f.name = own_name(in.substr(at + 46, name_size));
        at += size_t(46) + name_size + extra + comment;
        if (f.name.empty()) continue;  // a folder's entry, or not the game's
        if (method != 0) return fail("the .zip file is compressed (another program packed it): unpack it, and give the folder instead");
        if (local_at > in.size() || in.size() - local_at < 30 || in.substr(local_at, 4) != "PK\3\4") return fail("the .zip file is damaged");
        const size_t body = size_t(local_at) + 30 + get16(in, local_at + 26) + get16(in, local_at + 28);
        if (packed != size || body > in.size() || in.size() - body < size || (total += size) > kMost) return fail("the .zip file is damaged");
        f.bytes = in.substr(body, size);
        if (crc32(f.bytes) != crc) return fail("the .zip file is damaged: a file's checksum is wrong");
        f.time = from_dos_time(when);
        files.push_back(std::move(f));
    }
    sort(files);
    if (std::ranges::adjacent_find(files, {}, &File::name) != files.end()) return fail("the .zip file holds a file twice");
    if (files.empty()) return fail("it holds no saves of this game");
    return files;
}

std::optional<std::vector<File>> open(const fs::path& given, std::string* error) {
    const fs::path source = long_form(given);
    std::error_code ec;
    if (!fs::is_directory(source, ec)) {
        std::string bytes;
        if (!read_file(source, bytes)) {
            say(error, fs::exists(source, ec) ? "it can't be read" : "there's no such file or folder");
            return std::nullopt;
        }
        return unpack(bytes, error);
    }
    // The folder itself, or what holds or is one of the folders the saves are in.
    fs::path whole = normal_path(fs::absolute(source, ec));
    if (ec) whole = source;
    if (!whole.has_filename()) whole = whole.parent_path();  // "folder/"
    std::vector<fs::path> partitions = {whole / "partition1", whole, whole / "qilin" / "ghoulies" / "partition1"};
    if (const std::string name = lower(utf8_path(whole.filename())); name == "udata") partitions.push_back(whole.parent_path());
    else if (name == kTitle) partitions.push_back(whole.parent_path().parent_path());
    for (const fs::path& partition : partitions) {
        std::vector<File> files;
        if (!collect(partition, files, error)) return std::nullopt;
        if (!files.empty()) return files;
    }
    say(error, "it holds no saves of this game (no UDATA/4d530053 folder)");
    return std::nullopt;
}

bool restore(const fs::path& given, const std::vector<File>& files, std::string* error) {
    const fs::path partition = long_form(given);
    struct Before {
        fs::path path;
        std::optional<std::string> bytes;  // none: it wasn't there
        int64_t time = 0;
    };
    std::vector<Before> done;
    std::vector<fs::path> made;  // folders, the outer ones first
    const auto undo = [&] {
        for (const Before& b : done) {
            std::error_code ec;
            if (!b.bytes) fs::remove(b.path, ec);
            else if (atomic_write(b.path, *b.bytes)) set_unix_time(b.path, b.time);
        }
        // (An empty folder is a save to the game. One with something in it stays.)
        for (auto it = made.rbegin(); it != made.rend(); ++it) {
            std::error_code ec;
            fs::remove(*it, ec);
        }
    };
    for (const File& f : files) {
        Before b;
        b.path = place(partition, f.name);
        std::error_code ec;
        const size_t before = made.size();
        for (fs::path folder = b.path.parent_path(); folder.has_relative_path() && !fs::exists(folder, ec); folder = folder.parent_path()) made.push_back(folder);
        std::reverse(made.begin() + std::ptrdiff_t(before), made.end());
        fs::create_directories(b.path.parent_path(), ec);
        if (fs::exists(b.path, ec)) {
            std::string bytes;
            if (!read_file(b.path, bytes)) {
                say(error, f.name + " can't be read, so it isn't replaced");
                undo();
                return false;
            }
            b.time = unix_time(b.path);
            b.bytes = std::move(bytes);
        }
        if (!atomic_write(b.path, f.bytes)) {
            say(error, f.name + " can't be written (a full or read-only disk?)");
            undo();
            return false;
        }
        set_unix_time(b.path, f.time);
        done.push_back(std::move(b));
    }
    return true;
}

std::vector<std::string> mend_cut_off(const fs::path& given) {
    const fs::path data = long_form(given);
    std::vector<std::string> mended;
    std::error_code ec;
    const fs::path partition = data / "partition1", top = place(partition, "UDATA/" + std::string(kTitle));
    mend_noted(data, top, mended);
    std::vector<fs::path> empty;
    for (fs::recursive_directory_iterator it(top, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code entry;
        if (!it->is_regular_file(entry)) continue;
        const uint64_t size = it->file_size(entry);
        if (entry || unfinished(utf8_path(it->path().filename()))) continue;
        std::string bytes;
        if (size == 0 || (size <= (uint64_t(1) << 20) && never_zeros(it->path()) && read_file(it->path(), bytes) && blank(bytes))) empty.push_back(it->path());
    }
    for (const fs::path& file : empty) {
        const fs::path history = data / "save-history" / "partition1" / file.lexically_relative(partition);
        std::string bytes;
        // Newer than 1.bin: a copy the stop kept from its place there (publish_history's stage).
        fs::file_time_type newest{};
        std::error_code listed;
        for (fs::directory_iterator it(history, listed), end; !listed && it != end; it.increment(listed)) {
            const fs::path incoming = it->path() / "incoming.bin";
            std::error_code there;
            const auto time = fs::last_write_time(incoming, there);
            if (there || !it->path().filename().native().starts_with(fs::path(".history-").native()) || (!bytes.empty() && time < newest)) continue;
            if (std::string one; read_file(incoming, one) && !blank(one)) bytes = std::move(one), newest = time;
        }
        for (int n = 1; n <= 5 && bytes.empty(); ++n)
            if (!read_file(history / (std::to_string(n) + ".bin"), bytes) || blank(bytes)) bytes.clear();
        if (!bytes.empty() && atomic_write(file, bytes)) mended.push_back(utf8_path(file.lexically_relative(top)));
    }
    return mended;
}

size_t remove_unfinished(const fs::path& given, const fs::path& backup_folder) {
    const fs::path data = long_form(given);
    std::vector<fs::path> found;
    const auto look = [&](auto it, std::error_code& ec, bool old_only) {
        for (const decltype(it) end; !ec && it != end; it.increment(ec)) {
            std::error_code entry;
            if (!it->is_regular_file(entry) || !unfinished(utf8_path(it->path().filename()))) continue;
            if (old_only && fs::file_time_type::clock::now() - it->last_write_time(entry) < std::chrono::hours(24)) continue;
            if (!entry) found.push_back(it->path());
        }
    };
    for (const char* top : {"UDATA", "TDATA"}) {
        std::error_code ec;
        fs::recursive_directory_iterator it(place(data / "partition1", std::string(top) + "/" + std::string(kTitle)), ec);
        look(std::move(it), ec, false);
    }
    std::error_code ec;
    fs::directory_iterator it(long_form(backup_folder), ec);
    look(std::move(it), ec, true);
    return size_t(std::ranges::count_if(found, [](const fs::path& p) {
        std::error_code gone;
        return fs::remove(p, gone);
    }));
}

fs::path backup_folder(const fs::path& data, const std::string& setting) {
    // (In quotes, as Explorer's "Copy as path" gives it: they were part of the name, and no copy was ever made.)
    const bool quoted = setting.size() > 2 && setting.front() == '"' && setting.back() == '"';
    const std::string name = quoted ? setting.substr(1, setting.size() - 2) : setting;
    return data / (name.empty() ? fs::path("save-backups") : native_path(name));  // (a whole path replaces it)
}

// Whether back_up made that name itself. "… before the boss.zip" or "… - Copy.zip" is the player's: listed, never deleted.
static bool made_here(const fs::path& file) {
    const std::string name = utf8_path(file.filename());
    const std::string after = name.substr(kPrefix.size() + 15, name.size() - kPrefix.size() - 15 - kSuffix.size());
    return after.empty() || (after.size() == 3 && after[0] == '_' && after.find_first_not_of("0123456789", 1) == std::string::npos);
}

static int64_t now() { return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count(); }
static std::string stamp(int64_t time) {  // "20261222-142530", local
    const std::tm t = local(time);
    char text[32];
    return std::strftime(text, sizeof text, "%Y%m%d-%H%M%S", &t) ? text : "";
}
// The stamp a second after that one, "" for one that is no date.
static std::string second_after(const std::string& text) {
    int year = 0, hour = 0, minute = 0, second = 0;
    unsigned month = 0, date = 0;
    if (std::sscanf(text.c_str(), "%4d%2u%2u-%2d%2d%2d", &year, &month, &date, &hour, &minute, &second) != 6) return {};
    const std::chrono::year_month_day whole{std::chrono::year(year), std::chrono::month(month), std::chrono::day(date)};
    if (!whole.ok() || hour > 23 || minute > 59 || second > 59) return {};
    const auto next = std::chrono::sys_days(whole) + std::chrono::seconds(hour * 3600 + minute * 60 + second + 1);
    const std::chrono::year_month_day on{std::chrono::floor<std::chrono::days>(next)};
    const auto left = int((next - std::chrono::sys_days(on)).count());
    if (int(on.year()) > 9999) return {};
    char out[32];
    std::snprintf(out, sizeof out, "%04d%02u%02u-%02d%02d%02d", int(on.year()), unsigned(on.month()), unsigned(on.day()), left / 3600, left / 60 % 60, left % 60);
    return out;
}

std::vector<Backup> backups(const fs::path& folder) {
    std::vector<Backup> out;
    std::error_code ec;
    for (fs::directory_iterator it(long_form(folder), ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = utf8_path(it->path().filename());
        // "ghoulies-saves-20261222-142530.zip", with "_02" after the time for a second one within the second.
        if (!name.starts_with(kPrefix) || !name.ends_with(kSuffix) || name.size() < kPrefix.size() + 15 + kSuffix.size()) continue;
        const std::string t = name.substr(kPrefix.size(), 15);
        if (t[8] != '-' || std::ranges::count_if(t, [](char ch) { return ch >= '0' && ch <= '9'; }) != 14) continue;
        std::string when = t;
        // One named by a clock that ran ahead (or after such a one: back_up) is dated by when it was written.
        if (const auto written = it->last_write_time(ec); !ec && t > stamp(now() + 60))
            when = std::min(t, stamp(std::chrono::floor<std::chrono::seconds>(qilin::unix_time(written)).count()));
        ec.clear();
        out.push_back({folder / it->path().filename(), when.substr(0, 4) + "-" + when.substr(4, 2) + "-" + when.substr(6, 2) + " " + when.substr(9, 2) + ":" + when.substr(11, 2)});
    }
    std::ranges::sort(out, [](const Backup& a, const Backup& b) { return a.file.filename().native() > b.file.filename().native(); });
    return out;
}

bool back_up(const fs::path& folder, const std::vector<File>& files, size_t keep, fs::path* made, std::string* error, const fs::path& spare) {
    if (made) made->clear();
    if (list(files).empty()) return true;
    std::vector<Backup> before = backups(folder);
    std::string when = stamp(now());
    const auto has_these = [&](const Backup& b) {
        std::string bytes;
        if (!read_file(long_form(b.file), bytes)) return false;
        const auto its = unpack(bytes, nullptr);
        return its && same(*its, files);
    };
    if (!before.empty() && has_these(before.front())) return true;
    // The names give the order, and are in local time: in the hour that comes twice as summer time ends, or after a
    // clock set back, a new one named by the clock came behind the older ones, was offered as older, and went first.
    // It is named after the newest instead (which stands at its own date: backups).
    if (!before.empty())
        if (const std::string first = utf8_path(before.front().file.filename()).substr(kPrefix.size(), 15); first > when)
            if (const std::string next = second_after(first); !next.empty()) when = next;
    std::error_code ec;
    fs::create_directories(long_form(folder), ec);
    const std::string archive = pack(files);
    fs::path file;
    bool ok = false;
    // Within the second of the newest: after it by name too, whichever of the others are gone.
    const std::string stem = std::string(kPrefix) + when, newest = before.empty() ? "" : utf8_path(before.front().file.filename());
    int n = !newest.starts_with(stem) ? 1 : newest[stem.size()] == '_' ? std::atoi(newest.c_str() + stem.size() + 1) + 1 : 2;
    for (; n < 100 && !ok; ++n) {
        char again[8] = "";
        if (n > 1) std::snprintf(again, sizeof again, "_%02d", n);
        file = folder / (stem + again + std::string(kSuffix));
        if (fs::exists(long_form(file), ec)) continue;
        ok = atomic_create(long_form(file), archive);
        if (!ok) break;
    }
    if (!ok) {
        say(error, utf8_path(folder) + " can't be written to");
        return false;
    }
    if (made) *made = file;
    std::erase_if(before, [](const Backup& b) { return !made_here(b.file); });
    // `before` is newest first: `many` of them more than may stay. The last of
    // each day is the first of that day here.
    size_t many = before.size() + 1 > keep ? before.size() + 1 - keep : 0;
    std::vector<bool> gone(before.size());
    const auto drop = [&](size_t k) {
        if (!many || gone[k] || before[k].file == spare) return;
        gone[k] = true, --many;
        fs::remove(long_form(before[k].file), ec);
    };
    for (size_t k = before.size(); k-- > std::max<size_t>(1, keep * 2 / 3);)
        if (before[k].when.substr(0, 10) == before[k - 1].when.substr(0, 10)) drop(k);
    for (size_t k = before.size(); k-- > 0;) drop(k);
    return true;
}

bool ask_restore(const fs::path& data, const fs::path& backup) { return atomic_write(asked_file(data), utf8_path(backup)); }
void cancel_restore(const fs::path& data) {
    std::error_code ec;
    fs::remove(asked_file(data), ec);
}
std::optional<fs::path> restore_asked(const fs::path& data) { return named_in(asked_file(data)); }
std::optional<fs::path> begin_restore(const fs::path& data) {
    std::error_code ec;
    if (const auto asked = restore_asked(data)) {
        fs::rename(asked_file(data), begun_file(data), ec);
        if (ec) cancel_restore(data);  // (then once, whatever comes of it)
        return asked;
    }
    const auto begun = named_in(begun_file(data));
    end_restore(data);
    return begun;
}
void end_restore(const fs::path& data) {
    std::error_code ec;
    fs::remove(begun_file(data), ec);
}

}  // namespace qilin::platform::saves
