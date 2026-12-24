// Other ghouls in the rooms (other_ghouls.hpp), with a made-up room: what is
// chosen, what is renamed and what is added. With the disc's folder, a scene, a
// number and a file to write as arguments it writes that room as the game would
// get it, to be looked at; with the disc's folder and an empty one it asks for
// rooms as the game does; with the disc's folder alone it makes all rooms in all
// their ways.
#include "other_ghouls.hpp"

#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "host.hpp"
#include "settings.hpp"

namespace {
using namespace qilin;
namespace og = host::other_ghouls;
int failures = 0;
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #x); ++failures; } } while (0)

using Bytes = std::vector<uint8_t>;
void put(Bytes& b, uint32_t w) {
    for (int k = 0; k < 4; ++k) b.push_back(uint8_t(w >> 8 * k));
}
Bytes field(std::string_view text, size_t size = 128) {
    Bytes b(text.begin(), text.end());
    b.resize(size);
    return b;
}
struct Part {
    std::string name;
    uint32_t kind;
    Bytes own, large;
};
Bytes bundle(const std::vector<Part>& parts) {
    Bytes list, tables, large, own, all;
    for (const Part& p : parts) {
        const Bytes name = field(p.name);
        list.insert(list.end(), name.begin(), name.end());
        for (const uint32_t w : {p.kind, 1u, 0x48E58836u, 2u, uint32_t(own.size()), uint32_t(p.own.size()), uint32_t(p.large.empty() ? 0 : tables.size()), uint32_t(p.large.empty() ? 0 : 16 + p.large.size())}) put(list, w);
        own.insert(own.end(), p.own.begin(), p.own.end());
        if (p.large.empty()) continue;
        for (const uint32_t w : {16u, 1u, uint32_t(large.size()), uint32_t(p.large.size())}) put(tables, w);
        large.insert(large.end(), p.large.begin(), p.large.end());
    }
    put(all, uint32_t(parts.size()) | 1u << 16), put(all, 0);
    uint32_t at = 0x28;
    for (const Bytes* b : {&list, &tables, &large, &own}) put(all, at), put(all, uint32_t(b->size())), at += uint32_t(b->size());
    for (const Bytes* b : {&list, &tables, &large, &own}) all.insert(all.end(), b->begin(), b->end());
    return all;
}

void choices() {
    std::set<std::string_view> scenes;
    for (const og::Room& room : og::rooms()) {
        CHECK(scenes.insert(room.scene).second);
        const auto all = og::ways(room);
        CHECK(all.size() >= 2);
        std::set<og::Swap> met;
        for (uint32_t mansion = 1; mansion <= 999; ++mansion) met.insert(og::swap_of(room, mansion));
        CHECK(met.size() == all.size());  // (each comes in some mansion)
        for (const og::Swap& swap : all) {
            std::set<uint8_t> taken;
            for (uint32_t k = 0; k < og::kKinds; ++k) {
                if (room.may[k]) CHECK((room.may[k] >> swap[k] & 1) && taken.insert(swap[k]).second);
                else CHECK(swap[k] == k);
            }
        }
    }
    // For good: friends with another version have the same mansion.
    std::string first;
    for (const uint32_t mansion : {1u, 417u, 999u})
        for (const og::Room& room : og::rooms())
            for (uint32_t k = 0; k < og::kKinds; ++k)
                if (room.may[k]) first += char('0' + og::swap_of(room, mansion)[k]);
    if (first != "101313101221101020010301310100001223000201000031021213100131300020200112112") std::fprintf(stderr, "now: %s\n", first.c_str());
    CHECK(first == "101313101221101020010301310100001223000201000031021213100131300020200112112");
}

void a_room() {
    Bytes script = field("objTag_Actor_Imp", 64), marker = field("aid_objparams_ghoulies_actor_imp");
    const Bytes other = field("objTag_Actor_ImpFire", 64), skeleton = field("objTag_Actor_Skeleton", 64);
    script.insert(script.end(), other.begin(), other.end()), script.insert(script.end(), skeleton.begin(), skeleton.end());
    const Bytes room = bundle({{"aid_marker_x", 12, marker, {}}, {"aid_model_door", 4, {1, 2, 3, 4}, Bytes(32, 7)}, {"aid_script_x", 24, script, {}}, {"aid_texture_z", 1, field("objTag_Actor_Imp", 64), Bytes(16, 9)}});
    std::array<Bytes, og::kKinds> others;
    others[3] = bundle({{"aid_ghoulybox_single_zombie", 22, {1}, {}}, {"aid_marker_x", 12, {5}, {}}, {"aid_model_ghoulies_actor_zombiestandard", 4, {6}, Bytes(16, 5)}, {"aid_model_table", 4, {8}, {}}, {"aid_texture_particles_spark", 1, {4}, {}}});
    others[1] = bundle({{"aid_model_ghoulies_actor_impninja", 4, {6}, {}}});
    Bytes now_script = field("objTag_Actor_Zombie", 64);
    const Bytes ninja = field("objTag_Actor_ImpNinja", 64);
    now_script.insert(now_script.end(), other.begin(), other.end()), now_script.insert(now_script.end(), ninja.begin(), ninja.end());
    const Bytes wanted = bundle({{"aid_marker_x", 12, field("aid_objparams_ghoulies_actor_zombie"), {}}, {"aid_model_door", 4, {1, 2, 3, 4}, Bytes(32, 7)}, {"aid_model_ghoulies_actor_impninja", 4, {6}, {}},
                                 {"aid_model_ghoulies_actor_zombiestandard", 4, {6}, Bytes(16, 5)}, {"aid_script_x", 24, now_script, {}}, {"aid_texture_particles_spark", 1, {4}, {}}, {"aid_texture_z", 1, field("objTag_Actor_Imp", 64), Bytes(16, 9)}});
    CHECK(og::swapped(room, {3, 1, 1, 3}, others) == wanted);
    CHECK(og::swapped(room, {0, 1, 2, 3}, {}) == room);
    // Not laid out as they should be: names out of order, cut short, no room for a longer name.
    CHECK(og::swapped(bundle({{"b", 24, {}, {}}, {"a", 24, {}, {}}}), {0, 1, 2, 3}, {}).empty());
    CHECK(og::swapped(std::span(room).first(room.size() - 1), {3, 1, 2, 0}, {}).empty());
    Bytes tight = field("objTag_Actor_Imp", 20);
    tight[18] = 1;
    CHECK(og::swapped(bundle({{"a", 24, tight, {}}}), {3, 1, 2, 0}, {}).empty());
}

int write_one(char** arg) {
    for (const og::Room& room : og::rooms()) {
        if (std::string_view(room.scene) != arg[2]) continue;
        std::string why;
        const og::Swap swap = og::swap_of(room, uint32_t(std::atoi(arg[3])));
        for (const uint8_t k : swap) std::printf("%d", k);
        const Bytes b = og::made(arg[1], room, swap, why);
        std::printf(" %s\n", why.c_str());
        std::ofstream(arg[4], std::ios::binary).write(reinterpret_cast<const char*>(b.data()), std::streamsize(b.size()));
        return b.empty();
    }
    return 2;
}

// Every way every room can be, made from the disc: none is refused, so none is
// laid out wrong or takes more than the disc's largest room does.
int all_of(const char* disc) {
    size_t many = 0;
    for (const og::Room& room : og::rooms())
        for (const og::Swap& swap : og::ways(room)) {
            std::string why;
            ++many;
            if (og::made(disc, room, swap, why).empty()) ++failures, std::fprintf(stderr, "%s %d%d%d%d: %s\n", room.scene, swap[0], swap[1], swap[2], swap[3], why.c_str());
        }
    std::printf("%zu rooms made, %d refused\n", many, failures);
    return failures != 0;
}

int ask(const char* disc, const char* folder) {
    static platform::Settings s;
    host::D3dConfig config;
    config.settings = &s;
    host::register_d3d(config);
    const auto name = [](const char* scene) { return std::string("bundles/aid_script/ghoulies_") + scene + ".bnl"; };
    const std::string first = name("chapter1_scene8_1playcam"), next = name("chapter1_scene9_1playcam"), second = name("chapter2a_scene2_1playcam"), third = name("chapter1_scene12_1playcam");
    const auto files = [&] { return std::distance(std::filesystem::directory_iterator(folder), {}); };
    og::start(folder, disc);
    CHECK(!og::stand_in(first) && files() == 0);  // (off)
    og::start(folder, disc);
    s.other_ghouls = true, s.mansion = 11, s.frame_rate = platform::Settings::FrameRate::Sixty;
    const auto was = og::stand_in(first);
    // (Its time isn't now: kernel_io's copies on Z:; and is the same when it is made again.)
    const auto time = [&] { return std::filesystem::last_write_time(*was); };
    const auto made_at = was ? time() : std::filesystem::file_time_type();
    CHECK(std::filesystem::file_time_type::clock::now() - made_at > std::chrono::seconds(50));
    CHECK(was && og::name_of(*was) && *og::name_of(*was) == first && og::changed("ghoulies_chapter1_scene8_1playcam") && !og::changed("ghoulies_chapter1_scene8"));
    CHECK(!og::stand_in(next) && !og::changed("ghoulies_chapter1_scene9_1playcam") && og::changed("ghoulies_chapter1_scene8_1playcam"));
    s.mansion = 7;
    CHECK(og::stand_in(first) == was && !og::stand_in(next) && files() == 1);  // (begun again)
    s.other_ghouls = false;
    CHECK(og::stand_in(first) == was);
    s.other_ghouls = true;
    CHECK(og::stand_in(second) && files() == 2 && og::stand_in(third) && files() == 2 && !std::filesystem::exists(*was));
    CHECK(!og::changed("ghoulies_chapter1_scene8_1playcam"));
    s.mansion = 11;
    CHECK(og::stand_in(first) == was && time() == made_at);
    {  // One the game still has open is let go of later, or not made anew over it.
        const std::ifstream open(*was, std::ios::binary);
        CHECK(open && og::stand_in(second) && og::stand_in(third) && og::stand_in(first) == was && time() == made_at);
        CHECK(og::stand_in(second) && og::stand_in(third));
    }
    CHECK(!og::stand_in(next) && !std::filesystem::exists(*was) && files() == 1);
    og::start(folder, disc);
    CHECK(files() == 0);
    s.frame_rate = platform::Settings::FrameRate::Original;
    CHECK(!og::stand_in(first) && files() == 0);
    std::printf("%d failed\n", failures);
    return failures != 0;
}
}  // namespace

int main(int count, char** arg) {
    if (count == 5) return write_one(arg);
    host::use_test_build_tables();
    if (count == 3) return ask(arg[1], arg[2]);
    if (count == 2) return all_of(arg[1]);
    choices();
    a_room();
    CHECK(!og::stand_in("bundles/aid_script/ghoulies_chapter1_scene8_1playcam.bnl") && !og::changed("ghoulies_chapter1_scene8_1playcam"));  // (nothing started, nothing chosen)
    if (failures) std::fprintf(stderr, "%d check(s) failed\n", failures);
    else std::puts("all other_ghouls tests passed");
    return failures != 0;
}
