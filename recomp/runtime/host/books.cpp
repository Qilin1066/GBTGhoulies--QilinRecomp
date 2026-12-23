// The story's bonus books: which the save has as found (for the menu's list),
// and where this scene's is while it isn't (the settings' show_book, drawn as
// show_way's arrow is). One book is in each scene, by the scene's number in
// the story (0x11ECF0). In the save's object at 0x506C54: +8 the bits, a book
// each, +4 how many bytes (0xF2490 asks for one, 0xF24C0 sets it).
//
// A book lies about, or a thing of the room lets it out as it is broken or
// opened. Lying about it is one of the room's things (0x511AA4), a power-up
// (its exact kind, +6, is 108) of kind 1 (+0x940); the game leaves it out where
// it is found already (0x109FC0). In a thing, only the room's markers tell:
// from the address at 0x51108C, how many there are, the bytes of them all, and
// each with its size, its type and its number (+0, +4, +6). The one whose
// thing holds the book has the name of such a box somewhere in it, and the
// thing knows its marker (+0x1FC), wherever the game put it.
//
// In three scenes a ghoul has it, and lets it out as it is beaten: a box of the
// scene's own makes the ghoul (0x517B0) and names the book's for it, which it
// is given as it is made (0x28640). At +0xB98 of an actor, what comes out of
// it, or 0: +8 a list of it (its step, +4 its start, +8 its end), in each entry
// at +0x204 the name of a thing. One of the three, the warlock of chapter 3a,
// hides in a thing himself at first, whose marker names his box. In the fourth
// scene such, 3c's 9th, the book is nowhere before it comes out.
#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "bonus_books.hpp"
#include "host.hpp"
#include "scene_clock.hpp"
#include "screen_place.hpp"

namespace qilin::host {
namespace {

constexpr uint32_t kFoundBooks = 0x506C54, kLoader = 0x510E58;
constexpr uint32_t kObjects = 0x511AA4, kObjectNode = 0x900, kExact = 6, kPlace = 8, kMarker = 0x1FC, kWhat = 0x940;
constexpr uint32_t kPowerup = 108, kBookKind = 1;
constexpr uint32_t kMarkers = 0x51108C;
constexpr std::string_view kBookBox = "aid_ghoulybox_powerups_bonusbook", kWarlockBox = "aid_ghoulybox_ghoulies_chapter3a_warlockscene4";
constexpr uint32_t kActors = 0x511B38, kActorNode = 0x934, kGives = 0xB98, kGiven = 0x204;  // (the actors as in comfort.cpp)
constexpr std::string_view kBook = "aid_objparams_ghoulies_powerup_book_";
constexpr uint32_t kLookAgain = 30;  // frames

thread_local std::optional<WayMark> t_book;
// The markers whose thing holds a book, kept for a while: there are many markers.
struct Boxes {
    uint32_t at = 0, bytes = 0, frames = 0;
    std::vector<uint16_t> markers;
};
thread_local Boxes t_boxes;

bool named(const rt::Mem& m, uint32_t at, std::string_view name) {
    for (uint32_t k = 0; k < name.size(); ++k)
        if (rt::ld8(m, at + k, 0) != uint8_t(name[k])) return false;
    return true;
}

bool names_book(const rt::Mem& m, uint32_t from, uint32_t to) {
    constexpr uint32_t kAid = 0x5F646961;  // "aid_", with which each name begins
    for (; from + kBookBox.size() <= to; from += 4) {
        if (rt::ld32(m, from, 0) != kAid) continue;
        if (named(m, from, kBookBox) || (from + kWarlockBox.size() <= to && named(m, from, kWarlockBox))) return true;
    }
    return false;
}

// Whether a book comes out of this actor as it is beaten.
bool has_book(const rt::Mem& m, uint32_t actor) {
    const uint32_t gives = rt::ld32(m, actor + kGives, 0), list = gives ? rt::ld32(m, gives + 8, 0) : 0, step = list ? rt::ld16(m, list, 0) : 0;
    if (step < kGiven + kBook.size()) return false;
    const uint32_t end = rt::ld32(m, list + 8, 0);
    uint32_t left = 16;
    for (uint32_t at = rt::ld32(m, list + 4, 0); at && at < end && left; at += step, --left)
        if (named(m, at + kGiven, kBook)) return true;
    return false;
}

const std::vector<uint16_t>& boxes(const rt::Mem& m) {
    const uint32_t at = rt::ld32(m, kMarkers, 0), count = at ? rt::ld32(m, at, 0) : 0, bytes = at ? rt::ld32(m, at + 4, 0) : 0;
    if (t_boxes.at == at && t_boxes.bytes == bytes && ++t_boxes.frames < kLookAgain) return t_boxes.markers;
    t_boxes = {at, bytes, 0, {}};
    uint32_t marker = at + 8;
    for (uint32_t k = 0; k < std::min(count, 4096u); ++k) {
        const uint32_t size = rt::ld32(m, marker, 0);
        if (size < 8 || size > 0x10000) break;  // (not what it was taken for)
        if (names_book(m, marker + 8, marker + size)) t_boxes.markers.push_back(rt::ld16(m, marker + 6, 0));
        marker += size;
    }
    return t_boxes.markers;
}

std::vector<uint8_t> found_bits(const rt::Mem& m) {
    std::vector<uint8_t> bits;
    const uint32_t books = japan_layout() ? 0 : rt::ld32(m, kFoundBooks, 0), at = books ? rt::ld32(m, books + 8, 0) : 0;
    if (!at || rt::ld32(m, books + 4, 0) < (kBooks + 7) / 8) return bits;
    for (uint32_t k = 0; k < (kBooks + 7) / 8; ++k) bits.push_back(uint8_t(rt::ld8(m, at + k, 0)));
    return bits;
}

// Of the script that runs: "aid_script_ghoulies_chapter2a_scene10_1playcam".
std::optional<uint32_t> book_here(const rt::Mem& m) {
    std::string script;
    for (uint32_t k = 0; k < 0x7F; ++k) {
        const char letter = char(rt::ld8(m, kLoader + k, 0));
        if (!letter) break;
        script += letter;
    }
    constexpr std::string_view kBefore = "aid_script_";
    if (!script.starts_with(kBefore)) return {};
    const auto [chapter, scene] = chapter_and_scene(story_scene(std::string_view(script).substr(kBefore.size())));
    return book_of(chapter, scene);
}

}  // namespace

std::optional<std::array<float, 3>> missing_book(const rt::Mem& m) {
    const std::vector<uint8_t> bits = found_bits(m);
    const std::optional<uint32_t> book = bits.empty() ? std::nullopt : book_here(m);
    if (!book || book_found(bits, *book)) return {};
    const std::vector<uint16_t>& holding = boxes(m);
    std::optional<std::array<float, 3>> at;
    bool out = false;  // one that lies about, before a thing it came from
    uint32_t left = 2048;
    for (uint32_t node = rt::ld32(m, kObjects, 0); node && left && !out; node = rt::ld32(m, node + 4, 0), --left) {
        const uint32_t thing = node - kObjectNode, marker = rt::ld16(m, thing + kMarker, 0);
        out = rt::ld16(m, thing + kExact, 0) == kPowerup && rt::ld32(m, thing + kWhat, 0) == kBookKind;
        if (!out && (at || !marker || std::ranges::find(holding, marker) == holding.end())) continue;
        std::array<float, 3> place{};
        for (uint32_t k = 0; k < 3; ++k) place[k] = std::bit_cast<float>(rt::ld32(m, thing + kPlace + 4 * k, 0));
        if (place != std::array<float, 3>{}) at = place;  // (what isn't out yet lies at the room's nought)
    }
    left = 1024;
    for (uint32_t node = out ? 0 : rt::ld32(m, kActors, 0); node && left; node = rt::ld32(m, node + 4, 0), --left) {
        const uint32_t actor = node - kActorNode;
        if (!has_book(m, actor)) continue;
        for (uint32_t k = 0; k < 3; ++k) (at ? *at : at.emplace())[k] = std::bit_cast<float>(rt::ld32(m, actor + kPlace + 4 * k, 0));
        break;
    }
    return at;
}

void book_frame(const rt::Mem& m, bool shown) {
    t_book.reset();
    if (!shown) return;
    const ScreenPlaces places(m);
    if (!places.known()) return;
    const auto at = missing_book(m);
    if (!at) return;
    constexpr float kOver = 11;  // (over the thing it is in, a cupboard's upper half about)
    const ScreenPlace p = places.of({(*at)[0], (*at)[1] + kOver, (*at)[2]});
    t_book = WayMark{p.x, p.y, !p.ahead || p.x < 0 || p.x > 1 || p.y < 0 || p.y > 1};
}

std::optional<WayMark> take_book_mark() { return std::exchange(t_book, std::nullopt); }

std::vector<ChapterBooks> bonus_books(const rt::Mem& m) {
    const std::vector<uint8_t> bits = found_bits(m);
    return bits.empty() ? std::vector<ChapterBooks>{} : books_by_chapter(bits);
}

}  // namespace qilin::host
