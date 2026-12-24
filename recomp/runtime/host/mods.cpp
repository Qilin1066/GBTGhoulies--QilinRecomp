// The files of mods in place of the disc's (mods.hpp).
#include "mods.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <istream>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <set>
#include <span>
#include <system_error>
#include <thread>
#include <utility>

#include "disc_image.hpp"
#include "host.hpp"
#include "inflate.hpp"
#include "path.hpp"
#include "short_memory.hpp"
#include "strf.hpp"
#include "threads.hpp"
#include "trouble.hpp"

namespace qilin::host::mods {
namespace {
namespace fs = std::filesystem;

constexpr std::array<std::string_view, 6> kFolders = {"bundles", "demand", "font", "loctext", "movie", "xwavebank"};
constexpr size_t kMostFiles = 20'000;  // of one mod (the disc has some 800)
constexpr int kDeepest = 8;
constexpr uint64_t kLargestText = uint64_t(4) << 20;
// What the game takes memory for in one go, and goes on without looking whether
// it got any (0xF72D0): a bundle's parts, a file of demand or font. The disc's
// largest are 25 MB and 1.4 MB; the console has 64 MB for everything.
uint64_t largest_bundle() { return uint64_t(memory_map().ram_size) / 4 * 3; }
uint64_t largest_resource() { return memory_map().ram_size / 4; }

std::string lower(std::string s) {
    for (char& ch : s)
        if (ch >= 'A' && ch <= 'Z') ch = char(ch - 'A' + 'a');
    return s;
}
bool game_folder(const std::string& name) { return std::ranges::find(kFolders, std::string_view(name)) != kFolders.end(); }

struct Mod {
    std::string name;
    size_t files = 0;
    std::set<std::string> left_out;  // the disc's names of its files that are, now
};
struct File {
    fs::path path;
    std::string name;  // the disc's
    Mod* mod = nullptr;
    std::mutex mutex;  // over the rest
    bool looked_at = false, whole = false;
    uint64_t size = 0;
    fs::file_time_type changed{};
};
struct Table {
    fs::path disc;
    std::vector<std::unique_ptr<Mod>> mods;  // as they go before each other
    std::vector<std::unique_ptr<File>> files;
    std::map<std::string, std::vector<File*>, std::less<>> by_name;
    std::map<std::string, const File*> by_path;
};
// (Kept to the end and never destroyed: its thread may outlast the statics.)
struct Shared {
    std::mutex mutex;  // over all but `now`, and over a Mod's left_out
    fs::path folder, disc;
    std::vector<std::unique_ptr<Table>> tables;
    std::string notice;
};
Shared& shared() {
    static Shared* const s = new Shared;
    return *s;
}
std::atomic<Table*> g_now{nullptr};

void tell_player(std::string text) {
    Shared& s = shared();
    {
        const std::lock_guard lock(s.mutex);
        if (s.notice.empty()) s.notice = std::move(text);
    }
    Notice none = Notice::None;
    g_notice.compare_exchange_strong(none, Notice::Mods);
}

// ---- What is in a mod's folder

struct Found {
    std::vector<std::pair<std::string, fs::path>> files;  // the disc's name for each, sorted by it
    std::vector<std::string> remarks;                     // for the log
};

// The path to give the system. On Windows one of 260 letters or more is found
// only with the system's mark for long ones before it (a folder's from 248 on).
fs::path reachable(const fs::path& path) {
#if defined(_WIN32)
    const std::wstring& name = path.native();
    if (name.size() >= 240 && !name.starts_with(L"\\\\?\\") && path.is_absolute()) {
        std::wstring whole = fs::path(path).make_preferred().native();
        return whole.starts_with(L"\\\\") ? fs::path(L"\\\\?\\UNC" + whole.substr(1)) : fs::path(L"\\\\?\\" + whole);
    }
#endif
    return path;
}

// Whether `folder` really lies where its path says, under `top`: a link or a
// junction to elsewhere doesn't. (Its type alone doesn't say it for each of
// Windows' kinds; where the system can't tell, the type has to do.)
bool stays_within(const fs::path& folder, const fs::path& top) {
    std::error_code ec, ec2;
    const fs::path real = fs::canonical(reachable(folder), ec), real_top = fs::canonical(reachable(top), ec2);
    return ec || ec2 || real.lexically_relative(real_top) == folder.lexically_relative(top);
}

void look_in(const fs::path& folder, const std::string& under, int depth, const fs::path& top, Found& found) {
    std::error_code ec;
    std::vector<fs::path> entries;
    for (fs::directory_iterator it(reachable(folder), ec), end; !ec && it != end; it.increment(ec)) entries.push_back(folder / it->path().filename());
    if (ec) found.remarks.push_back(strf("%s can't be listed: %s", under.empty() ? "it" : under.c_str(), ec.message().c_str()));
    std::ranges::sort(entries);
    for (const fs::path& path : entries) {
        const std::string own = utf8_path(path.filename()), name = under + lower(own);
        if (own.starts_with(".") || (under.empty() && !game_folder(name))) continue;  // (a readme, a picture of the mod, a system's own)
        const fs::file_status status = fs::symlink_status(reachable(path), ec);
        if (ec) {
            found.remarks.push_back(strf("%s can't be looked at: %s", name.c_str(), ec.message().c_str()));
            continue;
        }
        if (fs::is_directory(status)) {
            if (!stays_within(path, top)) found.remarks.push_back(name + " is a link to another place: not followed");
            else if (depth >= kDeepest) found.remarks.push_back(name + " lies too deep: not looked into");
            else look_in(path, name + "/", depth + 1, top, found);
        } else if (!fs::is_regular_file(status)) {
            found.remarks.push_back(name + " is a link or no ordinary file: not used");
        } else if (!under.empty()) {
            if (found.files.size() >= kMostFiles) return;
            found.files.emplace_back(name, reachable(path));
        }
    }
}

// The disc's files by name; none if its folders can't be listed.
std::set<std::string> names_on(const fs::path& disc) {
    std::set<std::string> names;
    const auto take = [&](const fs::path& file) {
        std::string name = lower(utf8_path(file.lexically_relative(disc)));
        std::ranges::replace(name, '\\', '/');
        names.insert(std::move(name));
    };
    if (disc_image::covers(disc)) {
        for (const fs::path& file : disc_image::files()) take(file);
        return names;
    }
    std::error_code ec;
    for (fs::recursive_directory_iterator it(disc, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
        if (it.depth() == 0 && !game_folder(lower(utf8_path(it->path().filename())))) it.disable_recursion_pending();
        else if (it.depth() > 0) take(it->path());
        if (names.size() > kMostFiles) break;
    }
    if (ec) names.clear();
    return names;
}

Found look_at_mod(const fs::path& folder, const std::set<std::string>& on_disc) {
    Found found;
    look_in(folder, {}, 0, folder, found);
    std::ranges::stable_sort(found.files, {}, &std::pair<std::string, fs::path>::first);
    std::vector<std::pair<std::string, fs::path>> used;
    size_t unknown = 0;
    std::string first_unknown;
    for (auto& [name, path] : found.files) {
        if (!used.empty() && used.back().first == name) {
            found.remarks.push_back(strf("two files are called %s but for the case: %s is used", name.c_str(), utf8_path(used.back().second.filename()).c_str()));
        } else if (!on_disc.empty() && !on_disc.contains(name)) {
            if (!unknown++) first_unknown = name;
        } else {
            used.emplace_back(name, path);
        }
    }
    if (unknown) found.remarks.push_back(strf("%zu of its files have no name of the disc's, and are never asked for: %s%s", unknown, first_unknown.c_str(), unknown > 1 ? ", ..." : ""));
    found.files = std::move(used);
    return found;
}

// The folders in `mods`, each a mod, by name.
std::vector<std::string> mods_in(const fs::path& mods) {
    std::vector<std::string> names;
    std::error_code ec;
    for (fs::directory_iterator it(reachable(mods), ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code one;
        const std::string name = utf8_path(it->path().filename());
        if (name.starts_with(".") || !fs::is_directory(it->symlink_status(one)) || one || !stays_within(mods / it->path().filename(), mods)) continue;
        names.push_back(name);
    }
    std::ranges::sort(names, {}, [](const std::string& n) { return std::pair(lower(n), n); });
    return names;
}
// The archives there: a mod dropped in as it was downloaded.
std::vector<std::string> archives_in(const fs::path& mods) {
    std::vector<std::string> names;
    std::error_code ec;
    for (fs::directory_iterator it(reachable(mods), ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code one;
        const std::string name = utf8_path(it->path().filename()), small = lower(name);
        if (!name.starts_with(".") && (small.ends_with(".zip") || small.ends_with(".7z") || small.ends_with(".rar")) && it->is_regular_file(one)) names.push_back(name);
    }
    std::ranges::sort(names);
    return names;
}
// The name in `names` a setting means: the same, or the same but for the case.
const std::string* meant(const std::vector<std::string>& names, const std::string& wanted) {
    auto it = std::ranges::find(names, wanted);
    if (it == names.end()) it = std::ranges::find(names, lower(wanted), [](const std::string& n) { return lower(n); });
    return it == names.end() ? nullptr : &*it;
}

// ---- Whether a file is whole

uint32_t word(std::span<const uint8_t> b, size_t at) {
    return at + 4 > b.size() ? 0 : uint32_t(b[at]) | uint32_t(b[at + 1]) << 8 | uint32_t(b[at + 2]) << 16 | uint32_t(b[at + 3]) << 24;
}
std::vector<uint8_t> read_some(std::istream& in, uint64_t most) {
    std::vector<uint8_t> bytes(static_cast<size_t>(most));
    in.read(reinterpret_cast<char*>(bytes.data()), std::streamsize(most));
    bytes.resize(size_t(std::max<std::streamsize>(in.gcount(), 0)));
    return bytes;
}
// The disc's own file, its first `most` bytes; none if it can't be read.
std::vector<uint8_t> discs_own(const fs::path& disc, std::string_view name, uint64_t most) {
    fs::path path = disc;
    const bool image = disc_image::covers(disc);
    while (!name.empty()) {
        const size_t slash = name.find('/');
        const std::string part(name.substr(0, slash));
        path = image ? disc_image::child(path, part) : existing_any_case(path / part);
        name.remove_prefix(slash == std::string_view::npos ? name.size() : slash + 1);
    }
    if (image) {
        const auto file = disc_image::open(path);
        return file ? read_some(*file, most) : std::vector<uint8_t>();
    }
    std::ifstream file(path, std::ios::binary);
    return file ? read_some(file, most) : std::vector<uint8_t>();
}

constexpr uint32_t kResource = 0x48E58836;  // the third word of every resource, in a file or a bundle

// demand, font, loctext: eight words, the first what kind it is, and two
// parts, each where it starts and how long it is; the file ends with one.
// The second, a texture's or a model's, comes first in the file and begins with
// a table as a bundle's (below), whose places are counted from there. The game
// takes the table's length from its first word, and reads each piece as it says.
constexpr size_t kMostPieces = 1000;  // (the disc's files have up to 10)
constexpr size_t kResourceHead = 40 + 8 * kMostPieces;
std::string resource_fault(std::span<const uint8_t> head, uint64_t size) {
    if (size < 32 || word(head, 8) != kResource) return "it isn't one of the game's resources";
    uint64_t last = 0;
    for (const size_t at : {size_t(16), size_t(24)})
        if (word(head, at + 4)) last = std::max(last, uint64_t(word(head, at)) + word(head, at + 4));
    if (last > size) return strf("it is cut short: %llu bytes, and its start says %llu", static_cast<unsigned long long>(size), static_cast<unsigned long long>(last));
    if (const uint64_t together = word(head, 28)) {
        const uint64_t many = word(head, 36), table = 8 + many * 8;
        bool fits = word(head, 24) == 32 && many && many <= kMostPieces && word(head, 32) == table && table <= together && 32 + table <= head.size();
        for (uint64_t p = 0; fits && p < many; ++p) {
            const uint64_t from = word(head, size_t(40 + p * 8)), length = word(head, size_t(44 + p * 8));
            fits = from >= table && length && from + length <= together;
        }
        if (!fits) return "the table of its second part isn't as the game's are";
    }
    return {};
}

// How many texts a file of loctext has (game_words.cpp says how it's laid
// out); -1: it isn't laid out so.
int64_t texts_in(std::span<const uint8_t> b) {
    static constexpr std::array<uint8_t, 4> kMark = {'L', 'S', 'B', 'L'};
    const auto mark = std::ranges::search(b, kMark);
    const size_t at = size_t(mark.begin() - b.begin());
    if (mark.empty() || at + 0x24 > b.size()) return -1;
    const uint64_t count = word(b, at + 0x20), list = at + 0x24, texts = list + (count + 1) * 6, end = at + uint64_t(word(b, at + 0x10));
    if (count >= 0xFFFF || texts > end || end > b.size() || (end - texts) % 2) return -1;
    uint64_t from = 0;
    for (uint64_t k = 1; k <= count; ++k) {
        const uint64_t to = word(b, size_t(list + k * 6 + 2)), last = texts + to * 2;
        if (to <= from || last > end || b[size_t(last - 1)] || b[size_t(last - 2)]) return -1;  // (one after the other, each ended)
        from = to;
    }
    return int64_t(count);
}

// A bundle: 40 bytes, how many resources and where its four parts lie once
// unpacked, and the rest packed as one (zlib). The game takes memory by the
// first and unpacks into it.
std::string bundle_fault(std::span<const uint8_t> b) {
    constexpr size_t kHead = 0x28, kEntry = 0xA0;
    if (b.size() < kHead + 6 || (word(b, 0) >> 16) != 1 || word(b, 4)) return "it isn't a bundle";
    std::array<uint64_t, 4> length{};
    uint64_t end = kHead;
    for (size_t k = 0; k < 4; ++k) {
        if (word(b, 8 + k * 8) != end) return "its parts aren't one after the other";
        length[k] = word(b, 12 + k * 8), end += length[k];
    }
    const uint64_t count = word(b, 0) & 0xFFFF;
    if (length[0] != count * kEntry) return "its list isn't as long as it says";
    if (end > largest_bundle()) return strf("it is too large for the game: %llu MB unpacked, and more than %llu don't fit", static_cast<unsigned long long>(end >> 20), static_cast<unsigned long long>(largest_bundle() >> 20));
    std::vector<uint8_t> out;
    const auto unpack = std::make_unique<Inflater>();
    if (!unpack->run(b.subspan(kHead), out, size_t(end - kHead)) || out.size() != end - kHead) return "it can't be unpacked, or not to the size it says";
    uint32_t one = 1, two = 0;  // Adler-32, the last four bytes, highest first
    for (size_t at = 0; at < out.size();) {
        for (const size_t stop = std::min(at + 5552, out.size()); at < stop; ++at) one += out[at], two += one;
        one %= 65521, two %= 65521;
    }
    const uint32_t kept = word(b, b.size() - 4), said = kept >> 24 | (kept >> 8 & 0xFF00) | (kept & 0xFF00) << 8 | kept << 24;
    if (said != (two << 16 | one)) return "its check sum is another";
    const std::span<const uint8_t> plain(out);
    const std::span<const uint8_t> pieces = plain.subspan(size_t(length[0]), size_t(length[1]));
    for (uint64_t k = 0; k < count; ++k) {
        // Its own bytes lie in the fourth part; a model's or texture's large
        // ones in pieces of the third, which a table in the second lists: its
        // length, how many, and where each starts and how long it is.
        const std::span<const uint8_t> entry = plain.subspan(size_t(k * kEntry), kEntry);
        bool fits = uint64_t(word(entry, 0x90)) + word(entry, 0x94) <= length[3];
        if (const uint64_t table = word(entry, 0x98); fits && word(entry, 0x9C)) {
            const uint64_t many = table + 8 <= pieces.size() ? word(pieces, size_t(table + 4)) : 0;
            fits = many && word(pieces, size_t(table)) == 8 + many * 8 && table + 8 + many * 8 <= pieces.size();
            for (uint64_t p = 0; fits && p < many; ++p)
                fits = uint64_t(word(pieces, size_t(table + 8 + p * 8))) + word(pieces, size_t(table + 12 + p * 8)) <= length[2];
        }
        if (word(entry, 0x88) != kResource || !fits || !std::ranges::contains(entry.first(0x80), uint8_t(0)))
            return strf("resource %llu of its list isn't as the game's are", static_cast<unsigned long long>(k + 1));
    }
    return {};
}

// A wave bank: "WBND", 3, and where its four parts lie. How many sounds it has
// is the twelfth word. `list`: the second part, 24 bytes a sound; what a sound's
// say is where it lies in the fourth.
constexpr uint32_t kMostSounds = 0x10000;
std::string sounds_fault(std::span<const uint8_t> list, uint64_t data, uint64_t size, uint32_t count) {
    if (list.size() < uint64_t(count) * 24) return "its list of sounds is cut short";
    for (uint32_t k = 0; k < count; ++k) {
        const uint32_t form = word(list, k * 24 + 4);
        const uint64_t from = word(list, k * 24 + 8), length = word(list, k * 24 + 12);
        if (data + from + length > size) return strf("its sound %u (counted from 0) goes on past its end", k);
        if (!(form >> 2 & 7) || !(form >> 5 & 0x3FFFF)) return strf("its sound %u (counted from 0) has no channel or no rate", k);
    }
    return {};
}
std::string bank_fault(std::span<const uint8_t> head, uint64_t size, uint32_t least) {
    if (size < 0x34 || word(head, 0) != 0x444E4257 || word(head, 4) != 3) return "it isn't a wave bank of the Xbox's kind (WBND, version 3)";
    for (size_t at = 8; at < 40; at += 8)
        if (uint64_t(word(head, at)) + word(head, at + 4) > size) return "it is cut short";
    if (const uint32_t count = word(head, 0x2C); count < least) return strf("it has %u sounds, the disc's %u", count, least);
    else if (count > kMostSounds || uint64_t(word(head, 20)) < uint64_t(count) * 24) return "its list of sounds is shorter than it says";
    return {};
}

// Whether the game can be given `f` now.
bool whole(File& f, const fs::path& disc, bool ahead = false) {
    const std::lock_guard lock(f.mutex);
    std::error_code ec, ec2;
    const uint64_t size = fs::file_size(f.path, ec);
    const fs::file_time_type changed = fs::last_write_time(f.path, ec2);
    const bool there = !ec && !ec2;
    if (f.looked_at && (there ? f.size == size && f.changed == changed : !f.whole)) return f.whole;
    std::string why;
    bool looked = true;
    if (!there) {
        why = "it can't be read, or is gone";
    } else {
        // (A bundle is read whole for it, up to 96 MB: refused, that ended the run.)
        try {
            why = fault(f.path, f.name, disc);
        } catch (const std::bad_alloc&) {
            if (ahead) return false;  // (looked at again when the game wants it)
            why = "there isn't the memory to look at it", looked = false;
        }
    }
    f.looked_at = true, f.whole = why.empty(), f.size = size, f.changed = changed;
    if (f.whole) {
        const std::lock_guard shared_lock(shared().mutex);
        f.mod->left_out.erase(f.name);
        return true;
    }
    std::fprintf(stderr, "qilin: the mod \"%s\": its %s is left out: %s\n", f.mod->name.c_str(), f.name.c_str(), why.c_str());
    note_event("a mod's file left out", f.name);
    {
        const std::lock_guard shared_lock(shared().mutex);
        f.mod->left_out.insert(f.name);
    }
    if (!looked) return false;
    if (there) tell_player(strf("A file of the mod %s is damaged and was left out: %s. The game's log says why.", f.mod->name.c_str(), f.name.c_str()));
    else tell_player(strf("A file of the mod %s is gone and was left out: %s.", f.mod->name.c_str(), f.name.c_str()));
    return false;
}

const std::vector<File*>* files_for(std::string_view name) {
    const Table* const t = g_now.load(std::memory_order_acquire);
    if (!t) return nullptr;
    const auto it = t->by_name.find(name);
    return it == t->by_name.end() ? nullptr : &it->second;
}
File* first_whole(std::string_view name) {
    if (const auto* files = files_for(name))
        for (File* f : *files)
            if (whole(*f, g_now.load()->disc)) return f;
    return nullptr;
}

// The names of those in use, for a report (trouble.hpp), cut at a letter's end.
void name_in_reports(const Table* t) {
    std::string names;
    if (t)
        for (const auto& mod : t->mods) names += (names.empty() ? "" : ", ") + mod->name;
    std::ranges::replace_if(names, [](char c) { return uint8_t(c) < 32; }, ' ');
    if (names.size() >= sizeof g_mods_in_use) {
        size_t end = sizeof g_mods_in_use - 4;
        while (end && (uint8_t(names[end]) & 0xC0) == 0x80) --end;
        names.resize(end);
        names += "...";
    }
    std::snprintf(g_mods_in_use, sizeof g_mods_in_use, "%s", names.c_str());
}

}  // namespace

std::string fault(const fs::path& file, std::string_view name, const fs::path& disc) {
    std::error_code ec;
    const uint64_t size = fs::file_size(file, ec);
    std::ifstream in(file, std::ios::binary);
    if (ec || !in) return "it can't be opened";
    if (!size) return "it is empty";
    const bool bundle = name.starts_with("bundles/"), text = name.starts_with("loctext/");
    if (size > (text ? kLargestText : bundle ? largest_bundle() : name.starts_with("demand/") || name.starts_with("font/") ? largest_resource() : uint64_t(UINT32_MAX)))
        return "it is too large for the game";
    const uint64_t wanted = bundle || text ? size : std::min<uint64_t>(size, kResourceHead);
    const std::vector<uint8_t> bytes = read_some(in, wanted);
    if (bytes.size() != wanted) return "it can't be read to its end";
    if (bundle) return bundle_fault(bytes);
    if (name.starts_with("movie/"))
        return (word(bytes, 0) & 0xFFFFFF) != 0x4B4942 ? "it isn't a Bink movie" : uint64_t(word(bytes, 4)) + 8 > size ? "it is cut short" : "";
    const std::vector<uint8_t> own = discs_own(disc, name, text ? kLargestText : 64);
    if (name.starts_with("xwavebank/")) {
        if (std::string why = bank_fault(bytes, size, own.size() >= 0x34 && word(own, 0) == word(bytes, 0) ? word(own, 0x2C) : 0); !why.empty()) return why;
        const uint32_t count = word(bytes, 0x2C);
        in.clear();
        in.seekg(std::streamoff(word(bytes, 16)));
        return sounds_fault(read_some(in, uint64_t(count) * 24), word(bytes, 32), size, count);
    }
    if (std::string why = resource_fault(bytes, size); !why.empty()) return why;
    if (word(own, 8) == kResource && word(own, 0) != word(bytes, 0)) return strf("it is a resource of kind %u, the disc's of kind %u", word(bytes, 0), word(own, 0));
    if (const int64_t texts = text ? texts_in(own) : -1; texts >= 0) {
        const int64_t here = texts_in(bytes);
        if (here < 0) return "its texts aren't laid out as the disc's are";
        if (here < texts) return strf("it has %lld texts, the disc's %lld", static_cast<long long>(here), static_cast<long long>(texts));
    }
    return {};
}

void start(const fs::path& folder, const std::vector<std::string>& wanted, const fs::path& disc, bool ahead) {
    Shared& s = shared();
    g_now.store(nullptr);
    name_in_reports(nullptr);
    std::error_code ec;
    fs::path whole_folder = fs::absolute(folder, ec);
    if (ec) whole_folder = folder;
    {
        const std::lock_guard lock(s.mutex);
        s.folder = whole_folder, s.disc = disc;
        s.notice.clear();
    }
    if (wanted.empty()) return;
    auto table = std::make_unique<Table>();
    table->disc = disc;
    const std::vector<std::string> there = mods_in(whole_folder);
    const std::set<std::string> on_disc = names_on(disc);
    std::set<std::string> taken;
    std::string unusable;
    for (const std::string& want : wanted) {
        const std::string* const name = meant(there, want);
        if (name && !taken.insert(*name).second) continue;
        Found found;
        if (name) found = look_at_mod(whole_folder / native_path(*name), on_disc);
        else found.remarks.push_back("there is no folder of this name in mods");
        for (const std::string& remark : found.remarks) std::fprintf(stderr, "qilin: the mod \"%s\": %s\n", want.c_str(), remark.c_str());
        if (found.files.empty()) {
            if (name) std::fprintf(stderr, "qilin: the mod \"%s\" has no file for one of the disc's: its folder should have bundles, demand, font, loctext, movie or xwavebank in it\n", want.c_str());
            if (unusable.empty()) unusable = want;
            continue;
        }
        Mod* const mod = table->mods.emplace_back(std::make_unique<Mod>()).get();
        mod->name = *name, mod->files = found.files.size();
        size_t behind = 0;
        for (auto& [file_name, path] : found.files) {
            File* const f = table->files.emplace_back(std::make_unique<File>()).get();
            f->path = std::move(path), f->name = file_name, f->mod = mod;
            std::vector<File*>& same = table->by_name[file_name];
            behind += !same.empty();
            same.push_back(f);
            table->by_path.emplace(utf8_path(f->path), f);
        }
        std::printf("qilin_run: mod %zu: \"%s\", %zu files in place of the disc's%s\n", table->mods.size(), mod->name.c_str(), mod->files,
                    behind ? strf(" (%zu of them behind an earlier mod's)", behind).c_str() : "");
    }
    if (!unusable.empty()) tell_player(strf("The mod %s can't be used: Mods, on the menu's Game page, says why.", unusable.c_str()));
    if (table->mods.empty()) return;
    name_in_reports(table.get());
    Table* const t = table.get();
    {
        const std::lock_guard lock(s.mutex);
        s.tables.push_back(std::move(table));
    }
    g_now.store(t, std::memory_order_release);
    if (ahead)
        try {
            std::thread([t] {
                name_thread("mods' files");
                background_thread();
                const MayFail may_fail;
                try {
                    for (const auto& f : t->files) whole(*f, t->disc, true);
                } catch (const std::bad_alloc&) {  // (the rest when the game wants them)
                }
            }).detach();
        } catch (const std::system_error&) {  // (no thread to be had: each when the game wants it)
        }
}

bool active() { return g_now.load(std::memory_order_acquire) != nullptr; }
bool has(std::string_view name) { return files_for(name) != nullptr; }
std::optional<fs::path> stand_in(std::string_view name) {
    const File* const f = first_whole(name);
    return f ? std::optional(f->path) : std::nullopt;
}
const std::string* name_of(const fs::path& path) {
    const Table* const t = g_now.load(std::memory_order_acquire);
    if (!t) return nullptr;
    const auto it = t->by_path.find(utf8_path(path));
    return it == t->by_path.end() ? nullptr : &it->second->name;
}
std::string whose(std::string_view name) {
    const File* const f = first_whole(name);
    return f ? f->mod->name : std::string();
}

void disc_error(std::string_view name) {
    if (!active()) return;
    const std::string mod = whose(name), file(name);
    if (mod.empty()) {
        std::fprintf(stderr, "qilin: mods are in use (%s): try without them first\n", g_mods_in_use);
        return;
    }
    std::fprintf(stderr, "qilin: %s is the mod \"%s\"'s, not the disc's: the mod is the likely cause\n", file.c_str(), mod.c_str());
    tell_player(strf("The game stopped at a file of the mod %s: %s. Turn the mod off on the menu's Game page, then start the game again.", mod.c_str(), file.c_str()));
}

std::string notice() {
    const std::lock_guard lock(shared().mutex);
    return std::exchange(shared().notice, {});
}

std::vector<ModShown> shown(const std::vector<std::string>& wanted, bool make) {
    Shared& s = shared();
    fs::path folder, disc;
    {
        const std::lock_guard lock(s.mutex);
        folder = s.folder, disc = s.disc;
    }
    std::vector<ModShown> list;
    if (folder.empty()) return list;
    std::error_code ec;
    if (make) fs::create_directories(folder, ec);
    const std::vector<std::string> there = mods_in(folder);
    const std::set<std::string> on_disc = there.empty() ? std::set<std::string>() : names_on(disc);
    for (const std::string& name : there) {
        ModShown& mod = list.emplace_back();
        mod.name = name;
        for (const std::string& want : wanted)
            if (meant(there, want) == &name) mod.name = want;  // (as the setting has it)
        mod.files = look_at_mod(folder / native_path(name), on_disc).files.size();
    }
    for (const std::string& want : wanted)
        if (!meant(there, want)) {
            ModShown& mod = list.emplace_back();
            mod.name = want, mod.there = false;
        }
    for (const std::string& name : archives_in(folder)) {
        ModShown& one = list.emplace_back();
        one.name = name, one.archive = true;
    }
    if (const Table* const t = g_now.load(std::memory_order_acquire)) {
        const std::lock_guard lock(s.mutex);
        for (ModShown& one : list)
            for (const auto& mod : t->mods)
                if (lower(mod->name) == lower(one.name)) one.left_out = mod->left_out.size(), one.first_out = mod->left_out.empty() ? std::string() : *mod->left_out.begin();
    }
    return list;
}

}  // namespace qilin::host::mods
