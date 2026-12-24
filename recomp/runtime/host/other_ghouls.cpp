// Other ghouls in the story's rooms (other_ghouls.hpp).
#include "other_ghouls.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <system_error>
#include <utility>

#include "disc_image.hpp"
#include "host.hpp"
#include "inflate.hpp"
#include "path.hpp"
#include "settings.hpp"
#include "strf.hpp"
#include "trouble.hpp"

namespace qilin::host::other_ghouls {
namespace {
namespace fs = std::filesystem;

constexpr std::string_view kFolder = "bundles/aid_script/", kBefore = "ghoulies_", kEnding = ".bnl";

// The kinds: the script's name, the one of what the program knows of them (and
// of their files), and the room whose bundle has all of their files.
struct Kind {
    const char* tag;
    const char* word;
    const char* from;
    uint32_t sum;
};
constexpr std::array<Kind, kKinds> kKind = {{
    {"objTag_Actor_Imp", "imp", "chapter2a_scene9_1playcam", 0x1B171993},
    {"objTag_Actor_ImpNinja", "impninja", "chapter2a_scene15_1playcam", 0xE405C976},
    {"objTag_Actor_Skeleton", "skeleton", "chapter1_scene7_1playcam", 0xCA50B669},
    {"objTag_Actor_Zombie", "zombie", "chapter2a_scene10_1playcam", 0x8FCFA78B},
}};
constexpr std::string_view kActor = "aid_objparams_ghoulies_actor_";

// What a kind needs that hasn't its name in its own; a bit for each kind.
struct Shared {
    const char* name;
    uint8_t kinds;
};
constexpr Shared kShared[] = {
    {"aid_actorattribs_ghoulies_defaults_ribs", 4},
    {"aid_actorgoals_ghoulies_common_actionenableddelay", 15},
    {"aid_actorgoals_ghoulies_common_celebrate", 15},
    {"aid_actorgoals_ghoulies_common_coward", 15},
    {"aid_actorgoals_ghoulies_common_randomwanderbias", 4},
    {"aid_actorgoals_ghoulies_common_scared", 2},
    {"aid_actorgoals_ghoulies_ribs_coward", 4},
    {"aid_actorgoals_ghoulies_ribs_randomwander", 4},
    {"aid_anim_ghoulies_actor_mummifiedchars_thinstill", 13},
    {"aid_anim_ghoulies_actor_mummifiedchars_thinstruggle", 13},
    {"aid_anim_ghoulies_misc_powerups_canbounce", 10},
    {"aid_animevents_ghoulies_actor_ribs_hit", 4},
    {"aid_animevents_ghoulies_actor_ribs_run", 4},
    {"aid_animevents_ghoulies_actor_ribs_runfast", 4},
    {"aid_animevents_ghoulies_powerups_bounce", 10},
    {"aid_callout_ghoulies_actor_ribs", 4},
    {"aid_callout_ghoulies_powerup_book", 10},
    {"aid_callout_ghoulies_powerup_default", 10},
    {"aid_callout_ghoulies_powerup_energyboost", 4},
    {"aid_callout_ghoulies_weapon_projectile_default", 8},
    {"aid_callout_ghoulies_weapon_wielding_default", 8},
    {"aid_fxemitter_ghoulies_misc_bookcollect", 10},
    {"aid_fxemitter_ghoulies_misc_bookcollectsmoke", 10},
    {"aid_fxemitter_ghoulies_misc_booktrail", 10},
    {"aid_fxemitter_ghoulies_misc_brambledust", 2},
    {"aid_fxemitter_ghoulies_misc_powerupcollect", 10},
    {"aid_fxemitter_ghoulies_misc_powerupcollectsmoke", 10},
    {"aid_fxemitter_ghoulies_weapon_largeprojectile_dust1", 8},
    {"aid_fxparticle_ghoulies_misc_bookcollect", 10},
    {"aid_fxparticle_ghoulies_misc_bookcollectsmoke", 10},
    {"aid_fxparticle_ghoulies_misc_booktrail", 10},
    {"aid_fxparticle_ghoulies_misc_brambledust", 2},
    {"aid_fxparticle_ghoulies_misc_powerupcollect", 10},
    {"aid_fxparticle_ghoulies_misc_powerupcollectsmoke", 10},
    {"aid_fxparticle_ghoulies_weapon_largeprojectile_dust1", 8},
    {"aid_misc_ghoulies_actor_generalsfx_ribs", 4},
    {"aid_model_ghoulies_actor_mummifiedthin", 1},
    {"aid_model_ghoulies_powerups_book", 10},
    {"aid_model_ghoulies_powerups_cans_cookcan", 10},
    {"aid_texture_ghoulies_weapon_interacthand", 10},
    {"aid_texture_particles_brambledust", 2},
    {"aid_texture_particles_dust3", 8},
    {"aid_texture_particles_fireballblue", 10},
    {"aid_texture_particles_greenobtwinkle", 10},
    {"aid_texture_particles_spark", 8},
};

// Left out: rooms with a gun of their own (it hurts some kinds only), chapter 1
// up to its fifth scene, chapter 4, the front gate, and in the others every
// ghoul that is bigger, holds or carries something, sits or sleeps, comes out of
// a picture, or has orders only its kind knows. With a clock, a count of blows
// or a weapon asked for, none comes that takes more to beat; imps become ninja
// imps at most, everywhere.
// Rooms where no two of a kind may be beaten one after the other are left out
// too: with weaker ones a blow too many ends in what can't be won. A kind that
// must be spared becomes none that is beaten sooner.
// Mummies are no part of it: blows and weapons take nothing from them (+0x1C0
// of what the program has of their body, as friends have it), only fire does,
// and a room that had to be won against them couldn't be.
constexpr Room kRooms[] = {
    {"chapter1_scene12_1playcam", 0xBDD3732B, {3, 0, 13, 0}},  // (no ninjas for the skeletons: they keep Cooper from the door that has to be broken)
    {"chapter1_scene7_1playcam", 0xCA50B669, {3, 0, 15, 0}},
    {"chapter1_scene7_3playcam", 0x75B7141F, {3, 0, 0, 0}},
    {"chapter1_scene8_1playcam", 0x7760E69A, {0, 0, 15, 0}},
    {"chapter2a_scene15_1playcam", 0xE405C976, {0, 3, 0, 0}},
    {"chapter2a_scene16_1playcam", 0x6B7EA0FF, {3, 0, 0, 15}},
    {"chapter2a_scene2_1playcam", 0x50C7DEB9, {0, 0, 0, 15}},
    {"chapter2b_scene6_2playcam", 0x5C093B74, {0, 0, 12, 0}},
    {"chapter2b_scene9_1playcam", 0x5A602B69, {3, 0, 0, 0}},
    {"chapter2c_scene13_2playcam", 0xA698465B, {3, 0, 0, 0}},
    {"chapter2c_scene2_1playcam", 0x812CBF0C, {1, 0, 0, 15}},
    {"chapter2c_scene9_1playcam", 0xC9CE87C8, {1, 0, 0, 15}},
    {"chapter3a_scene1_3playcam", 0xC9358ABA, {0, 3, 0, 0}},
    {"chapter3a_scene2_1playcam", 0x3B38273D, {3, 0, 0, 0}},
    {"chapter3b_scene4_2playcam", 0xEBB02E10, {0, 0, 7, 0}},
    {"chapter3b_scene5_2playcam", 0xA8793295, {3, 0, 0, 0}},
    {"chapter3c_scene13_3playcam", 0xC8E47308, {0, 0, 12, 0}},
    {"chapter3c_scene7_1playcam", 0x11EF7C44, {0, 3, 0, 0}},
    {"chapter3c_scene8_1playcam", 0x9AD7A92C, {0, 0, 7, 15}},
};

// The most a room of the disc takes, of each kind of memory: what surely fits.
// The game holds one room at a time: as it asks for the next it lets go of the
// last one first (0x11C5A0: 0x35D30, 0x34880). The list, the tables and the
// resources' own bytes come out of its pool (0xF72D0), the large pieces are
// asked of the system one by one (0x343D0). How long the file is doesn't
// matter: it's read and unpacked through buffers of 128 KB (0xEA050).
constexpr uint32_t kMostInPool = 7'014'745, kMostLarge = 22'850'752, kMostResources = 1211;  // (3c scene 12, the first film, 3c scene 12)
constexpr uint64_t kLargest = 25'104'536;                                                     // (chapter 5's 13_2: both together)
constexpr size_t kHead = 0x28, kEntry = 0xA0, kName = 0x80;
constexpr uint32_t kMarker = 12, kBox = 22, kScript = 24;

uint32_t word(std::span<const uint8_t> b, size_t at) { return at + 4 <= b.size() ? uint32_t(b[at]) | uint32_t(b[at + 1]) << 8 | uint32_t(b[at + 2]) << 16 | uint32_t(b[at + 3]) << 24 : 0; }
void put(std::vector<uint8_t>& b, uint32_t w) {
    for (int k = 0; k < 4; ++k) b.push_back(uint8_t(w >> 8 * k));
}
void append(std::vector<uint8_t>& b, std::span<const uint8_t> more) { b.insert(b.end(), more.begin(), more.end()); }

// Whether a resource of a kind's room is one the kind needs.
bool needs(uint32_t kind, std::string_view name) {
    for (const Shared& s : kShared)
        if (name == s.name) return s.kinds >> kind & 1;
    // (Rooms' own boxes, a picture of the haunted television, and what single ones do in a room: cards, dancing.)
    if (name.find("ghoulybox") != name.npos || name.find("hauntedtv") != name.npos) return false;
    if (name.starts_with("aid_anim_") && (name.find("incidental") != name.npos || name.find("_dancemoving") != name.npos)) return false;
    const std::string mark = std::string("_") + kKind[kind].word;
    for (size_t at = name.find(mark); at != name.npos; at = name.find(mark, at + 1))
        if (kind || !name.substr(at + mark.size()).starts_with("ninja")) return true;
    return false;
}

// ---- A bundle's contents (mod_files.py has the same)

struct Resource {
    std::string_view name;
    std::span<const uint8_t> entry, own, table;
    std::span<const uint8_t> large;  // the third part, where `table` has its pieces
};
// Its resources, one after the other as their names go; none: it isn't as the game's are.
std::vector<Resource> resources(std::span<const uint8_t> b) {
    if (b.size() < kHead || word(b, 0) >> 16 != 1 || word(b, 4)) return {};
    std::array<std::span<const uint8_t>, 4> part;
    uint64_t end = kHead;
    for (size_t k = 0; k < 4; ++k) {
        const uint32_t size = word(b, 12 + k * 8);
        if (word(b, 8 + k * 8) != end || end + size > b.size()) return {};
        part[k] = b.subspan(size_t(end), size), end += size;
    }
    const size_t count = word(b, 0) & 0xFFFF;
    if (end != b.size() || part[0].size() != count * kEntry) return {};
    std::vector<Resource> list(count);
    for (size_t k = 0; k < count; ++k) {
        Resource& r = list[k];
        r.entry = part[0].subspan(k * kEntry, kEntry), r.large = part[2];
        const auto* const letters = reinterpret_cast<const char*>(r.entry.data());
        r.name = {letters, size_t(std::find(letters, letters + kName, '\0') - letters)};
        const uint64_t own = word(r.entry, 0x90), size = word(r.entry, 0x94), table = word(r.entry, 0x98);
        if (r.name.size() == kName || own + size > part[3].size() || (k && list[k - 1].name >= r.name)) return {};
        r.own = part[3].subspan(size_t(own), size_t(size));
        if (!word(r.entry, 0x9C)) continue;
        const uint64_t length = word(part[1], size_t(table));
        if (length < 8 || table + length > part[1].size() || length != 8 + uint64_t(8) * word(part[1], size_t(table + 4))) return {};
        r.table = part[1].subspan(size_t(table), size_t(length));
        for (size_t p = 8; p < length; p += 8)
            if (uint64_t(word(r.table, p)) + word(r.table, p + 4) > r.large.size()) return {};
    }
    return list;
}

// Every place that names a kind gets the name of the one in its stead. A name
// has a field to itself, zeros to its end. False: one hasn't the room.
bool rename(std::vector<uint8_t>& own, const Swap& swap) {
    std::array<std::pair<std::string, std::string>, 2 * kKinds> names;
    for (uint32_t k = 0; k < kKinds; ++k) {
        names[2 * k] = {kKind[k].tag, kKind[swap[k]].tag};
        names[2 * k + 1] = {std::string(kActor) + kKind[k].word, std::string(kActor) + kKind[swap[k]].word};
    }
    for (size_t at = 0; at + 4 <= own.size(); at += 4) {  // (every field begins at a multiple of four)
        const auto here = [&](const std::string& s) { return own.size() - at > s.size() && !std::memcmp(own.data() + at, s.c_str(), s.size() + 1); };
        const auto name = std::ranges::find_if(names, [&](const auto& n) { return here(n.first); });
        if (name == names.end()) continue;
        const std::string& now = name->second;
        const size_t longest = std::max(name->first.size(), now.size()) + 1;
        if (at + longest > own.size()) return false;
        for (size_t k = name->first.size(); k < longest; ++k)
            if (own[at + k]) return false;
        std::memset(own.data() + at, 0, longest);
        std::memcpy(own.data() + at, now.data(), now.size());
        at += longest / 4 * 4;
    }
    return true;
}

// Whether a made room takes no more than the disc's largest do.
bool fits(std::span<const uint8_t> b) {
    const uint64_t pool = uint64_t(word(b, 12)) + word(b, 20) + word(b, 36);
    return (word(b, 0) & 0xFFFF) <= kMostResources && pool <= kMostInPool && word(b, 28) <= kMostLarge && b.size() <= kLargest;
}

// ---- The disc's files

std::vector<uint8_t> file_of(const fs::path& disc, std::string_view scene) {
    const std::string file = std::string(kBefore) + std::string(scene) + std::string(kEnding);
    const bool image = disc_image::covers(disc);
    fs::path path = disc;
    for (const std::string& part : {std::string("bundles"), std::string("aid_script"), file}) path = image ? disc_image::child(path, part) : existing_any_case(path / part);
    std::unique_ptr<std::istream> in;
    if (image) in = disc_image::open(path);
    else in = std::make_unique<std::ifstream>(path, std::ios::binary);
    std::vector<uint8_t> bytes;
    if (!in || !*in || !in->seekg(0, std::ios::end)) return bytes;
    const auto size = in->tellg();
    if (size <= 0 || uint64_t(size) > kLargest) return bytes;
    bytes.resize(size_t(size));
    if (!in->seekg(0) || !in->read(reinterpret_cast<char*>(bytes.data()), size)) bytes.clear();
    return bytes;
}
// Unpacked, if it is the one that is known; else empty.
std::vector<uint8_t> contents(const fs::path& disc, std::string_view scene, uint32_t sum) {
    const std::vector<uint8_t> packed = file_of(disc, scene);
    std::vector<uint8_t> plain, whole;
    if (packed.size() < kHead + 6) return whole;
    const uint32_t kept = word(packed, packed.size() - 4);
    if ((kept >> 24 | (kept >> 8 & 0xFF00) | (kept & 0xFF00) << 8 | kept << 24) != sum) return whole;
    const auto unpack = std::make_unique<Inflater>();
    if (!unpack->run(std::span(packed).subspan(kHead), plain, size_t(kLargest) + 1'000'000)) return whole;
    whole.reserve(kHead + plain.size());
    append(whole, std::span(packed).first(kHead));
    append(whole, plain);
    return whole;
}

// The contents as a file of the disc's kind: packed as zlib has it, without
// being made smaller (the game reads a megabyte sooner than it unpacks one).
std::vector<uint8_t> packed(std::span<const uint8_t> b) {
    std::vector<uint8_t> file;
    file.reserve(b.size() + b.size() / 65535 * 5 + 16);
    append(file, b.first(kHead));
    file.push_back(0x78), file.push_back(0x01);
    const std::span<const uint8_t> rest = b.subspan(kHead);
    uint32_t one = 1, two = 0;  // Adler-32
    for (size_t at = 0; at < rest.size();) {
        const size_t n = std::min<size_t>(rest.size() - at, 65535);
        file.push_back(at + n == rest.size());
        for (const size_t v : {n, ~n}) file.push_back(uint8_t(v)), file.push_back(uint8_t(v >> 8));
        append(file, rest.subspan(at, n));
        for (const size_t stop = at + n; at < stop;) {
            for (const size_t some = std::min(at + 5552, stop); at < some; ++at) one += rest[at], two += one;
            one %= 65521, two %= 65521;
        }
    }
    for (const uint32_t half : {two, one}) file.push_back(uint8_t(half >> 8)), file.push_back(uint8_t(half));
    return file;
}

// ---- The rooms that are read now

// The game opens a room's file three times: once for how long it is, which it
// does for the next room as soon as one begins, and twice as it loads it, a
// room begun again too. So the last two asked for keep what they got first,
// whatever is chosen in the menu meanwhile.
struct Asked {
    std::string name;              // as the disc has it
    std::optional<fs::path> file;  // what stands in for it
};
constexpr size_t kKept = 2;
// A made file's time, the same whenever it's made and another for each way a
// room can be. The game takes its copy on Z: for a good one if the two files'
// times are less than two seconds apart (0xE95D0), and an unfinished copy has
// the time it was begun: with a file made just then it read a copy that was all
// zeros, and stopped at its disc-error screen. (It makes copies with
// --virtual-time only: kernel_io.cpp's disc_twin.)
std::optional<fs::file_time_type> time_for(const fs::path& disc, const Swap& swap, uint32_t mansion) {
    std::error_code ec;
    const auto disc_time = fs::last_write_time(disc, ec);
    if (ec) return std::nullopt;
    uint32_t way = 0;
    for (const uint8_t k : swap) way = way * kKinds + k;
    return disc_time - std::chrono::minutes(1 + (mansion % 1000) * 256 + way);
}
struct State {
    std::mutex mutex;
    fs::path folder, disc;
    std::vector<Asked> asked;  // the last one first
    std::vector<fs::path> left;  // let go of, but still open in the game: tried again
    // Every file made and the disc's name for it (kept, as name_of's answers must be).
    std::map<std::string, std::string> names;
};
State& state() {
    static State* const s = new State;  // (never destroyed: the game's threads may outlast the statics)
    return *s;
}

const Room* room_of(std::string_view name) {
    if (!name.starts_with(kFolder) || !name.ends_with(kEnding)) return nullptr;
    name.remove_prefix(kFolder.size()), name.remove_suffix(kEnding.size());
    if (!name.starts_with(kBefore)) return nullptr;
    name.remove_prefix(kBefore.size());
    const auto room = std::ranges::find(kRooms, name, [](const Room& r) { return std::string_view(r.scene); });
    return room == std::end(kRooms) ? nullptr : room;
}

}  // namespace

std::span<const Room> rooms() { return kRooms; }

std::vector<Swap> ways(const Room& room) {
    std::vector<Swap> all;
    Swap now{};
    const auto from = [&](const auto& self, uint32_t kind, uint32_t taken) -> void {
        if (kind == kKinds) return all.push_back(now);
        for (uint32_t to = 0; to < kKinds; ++to) {
            if (room.may[kind] ? !(room.may[kind] >> to & 1) || (taken >> to & 1) : to != kind) continue;
            now[kind] = uint8_t(to);
            self(self, kind + 1, room.may[kind] ? taken | 1u << to : taken);
        }
    };
    from(from, 0, 0);
    constexpr Swap same = {0, 1, 2, 3};
    if (all.size() > 2) std::erase(all, same);
    return all;
}

Swap swap_of(const Room& room, uint32_t mansion) {
    // (FNV-1a over the scene, then mixed with the number as splitmix64 does: the same on every machine, for good.)
    uint64_t h = 0xCBF29CE484222325u;
    for (const char* c = room.scene; *c; ++c) h = (h ^ uint8_t(*c)) * 0x100000001B3u;
    h += mansion * 0x9E3779B97F4A7C15u;
    h = (h ^ h >> 30) * 0xBF58476D1CE4E5B9u, h = (h ^ h >> 27) * 0x94D049BB133111EBu, h ^= h >> 31;
    const std::vector<Swap> all = ways(room);
    return all[size_t(h % all.size())];
}

std::vector<uint8_t> swapped(std::span<const uint8_t> room, const Swap& swap, const std::array<std::vector<uint8_t>, kKinds>& others) {
    struct Taken {
        Resource from;
        bool own;  // the room's
    };
    std::map<std::string_view, Taken> all;  // (the game looks a name up by halves: they stay in order)
    for (const Resource& r : resources(room)) all.emplace(r.name, Taken{r, true});
    if (all.empty()) return {};
    for (uint32_t k = 0; k < kKinds; ++k) {
        if (others[k].empty()) continue;
        const std::vector<Resource> theirs = resources(others[k]);
        if (theirs.empty()) return {};
        for (const Resource& r : theirs)
            if (needs(k, r.name)) all.emplace(r.name, Taken{r, false});
    }
    if (all.size() > 0xFFFF) return {};
    std::array<std::vector<uint8_t>, 4> part;
    std::vector<uint8_t> own;
    for (const auto& [name, taken] : all) {
        const Resource& r = taken.from;
        own.assign(r.own.begin(), r.own.end());
        const uint32_t kind = word(r.entry, 0x80);
        if (taken.own && (kind == kMarker || kind == kBox || kind == kScript) && !rename(own, swap)) return {};
        append(part[0], r.entry.first(0x90));
        for (const size_t w : {part[3].size(), own.size(), r.table.empty() ? 0 : part[1].size()}) put(part[0], uint32_t(w));
        put(part[0], word(r.entry, 0x9C));
        append(part[3], own);
        if (r.table.empty()) continue;
        append(part[1], r.table.first(8));
        for (size_t p = 8; p < r.table.size(); p += 8) {
            put(part[1], uint32_t(part[2].size())), put(part[1], word(r.table, p + 4));
            append(part[2], r.large.subspan(word(r.table, p), word(r.table, p + 4)));
        }
    }
    std::vector<uint8_t> whole;
    whole.reserve(kHead + part[0].size() + part[1].size() + part[2].size() + part[3].size());
    put(whole, uint32_t(all.size()) | 1u << 16), put(whole, 0);
    size_t at = kHead;
    for (const auto& p : part) put(whole, uint32_t(at)), put(whole, uint32_t(p.size())), at += p.size();
    for (const auto& p : part) append(whole, p);
    return whole;
}

std::vector<uint8_t> made(const fs::path& disc, const Room& room, const Swap& swap, std::string& why) {
    why.clear();
    const std::vector<uint8_t> own = contents(disc, room.scene, room.sum);
    if (own.empty()) return why = "its bundle isn't the one that is known", std::vector<uint8_t>();
    std::array<std::vector<uint8_t>, kKinds> others;
    for (uint32_t k = 0; k < kKinds; ++k) {
        if (!room.may[k] || swap[k] == k) continue;
        const uint32_t to = swap[k];
        others[to] = contents(disc, kKind[to].from, kKind[to].sum);
        if (others[to].empty()) return why = strf("the bundle with the files of the kind \"%s\" isn't the one that is known", kKind[to].word), std::vector<uint8_t>();
    }
    const std::vector<uint8_t> now = swapped(own, swap, others);
    if (now.empty()) return why = "its bundle isn't laid out as it should be", std::vector<uint8_t>();
    if (!fits(now)) return why = "it would be too large for the game", std::vector<uint8_t>();
    return packed(now);
}

void start(const fs::path& folder, const fs::path& disc) {
    State& s = state();
    const std::lock_guard lock(s.mutex);
    s.folder = folder, s.disc = disc;
    s.asked.clear(), s.left.clear();
    std::error_code ec;  // (what a run that was ended left; only its own files)
    std::vector<fs::path> old;
    for (auto it = fs::directory_iterator(folder, ec); !ec && it != fs::directory_iterator(); it.increment(ec))
        if (it->path().extension() == ".bnl") old.push_back(it->path());
    for (const fs::path& file : old) fs::remove(file, ec);
}

std::optional<fs::path> stand_in(std::string_view name) {
    if (!name.starts_with(kFolder)) return std::nullopt;
    State& s = state();
    const std::lock_guard lock(s.mutex);
    if (s.folder.empty()) return std::nullopt;
    if (const auto known = std::ranges::find(s.asked, name, &Asked::name); known != s.asked.end()) {
        std::rotate(s.asked.begin(), known, known + 1);
        return s.asked.front().file;
    }
    std::error_code ec;
    while (s.asked.size() >= kKept) {
        if (s.asked.back().file) s.left.push_back(*s.asked.back().file);
        s.asked.pop_back();
    }
    std::erase_if(s.left, [&](const fs::path& file) { return fs::remove(file, ec) || !ec; });  // (what stays goes as the program starts next)
    s.asked.insert(s.asked.begin(), Asked{std::string(name), std::nullopt});
    const platform::Settings* const set = d3d_config().settings;
    const Room* const room = room_of(name);
    if (!room || !set || !set->other_ghouls || set->frame_rate == platform::Settings::FrameRate::Original || japan_layout()) return std::nullopt;
    const Swap swap = swap_of(*room, set->mansion);
    std::string to;
    for (uint32_t k = 0; k < kKinds; ++k)
        if (swap[k] != k) to += strf("%s%s for %s", to.empty() ? "" : ", ", kKind[swap[k]].word, kKind[k].word);
    if (to.empty()) return std::nullopt;
    std::string why;
    fs::path file = s.folder / strf("%s-%u.bnl", room->scene, set->mansion);
    try {
        // (One the game still has open is whole and stays.)
        const bool there = std::erase(s.left, file) && fs::exists(file, ec);
        const std::vector<uint8_t> bytes = there ? std::vector<uint8_t>() : made(s.disc, *room, swap, why);
        if (!bytes.empty()) {
            fs::create_directories(s.folder, ec);
            std::ofstream out(file, std::ios::binary | std::ios::trunc);
            if (!out.write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size())) || !out.flush()) why = "its file can't be written";
            out.close();
            if (const auto time = time_for(s.disc, swap, set->mansion)) fs::last_write_time(file, *time, ec);
        }
    } catch (const std::bad_alloc&) {
        why = "there isn't the memory for it";
    }
    if (!why.empty()) {
        std::fprintf(stderr, "qilin: other ghouls: %s stays as it is: %s\n", room->scene, why.c_str());
        return std::nullopt;
    }
    std::printf("qilin_run: other ghouls (mansion %u): in %s %s\n", set->mansion, room->scene, to.c_str());
    note_event("other ghouls", to);
    s.names[utf8_path(file)] = name;
    s.asked.front().file = file;
    return file;
}

const std::string* name_of(const fs::path& path) {
    State& s = state();
    const std::lock_guard lock(s.mutex);
    if (s.names.empty()) return nullptr;
    const auto it = s.names.find(utf8_path(path));
    return it == s.names.end() ? nullptr : &it->second;
}

bool changed(std::string_view script) {
    State& s = state();
    const std::lock_guard lock(s.mutex);
    return std::ranges::any_of(s.asked, [&](const Asked& a) { return a.file && a.name.size() == kFolder.size() + script.size() + kEnding.size() && std::string_view(a.name).substr(kFolder.size()).starts_with(script); });
}

}  // namespace qilin::host::other_ghouls
