#include "scene_files.hpp"

#include <algorithm>

#include "strf.hpp"

namespace qilin::host {
namespace {

// The game's scenes in the order they are played, 0x90 bytes each: the script's
// name, at +0x80 the screen shown before it (a row of kScreens), at +0x88 the
// book its pause menu opens on (a row of kBooks; 0x1162B0).
constexpr uint32_t kScenes = 0x42AC80, kSceneSize = 0x90, kMostScenes = 256;
// The screens between scenes: two pictures' names, and at +0x104 the book
// they are laid on, or -1.
constexpr uint32_t kScreens = 0x43147C, kScreenSize = 0x110, kScreensCount = 17;
// The books (0x48260): an animation's name, at +0x80 the model's.
constexpr uint32_t kBooks = 0x422078, kBookSize = 0x124, kBooksCount = 15;
constexpr uint32_t kNameSize = 0x80;

bool inside(const rt::Mem& m, uint32_t at, uint32_t size) { return uint64_t(at) + size <= m.size; }

std::string name_at(const rt::Mem& m, uint32_t at) {
    std::string name;
    if (!inside(m, at, kNameSize)) return name;
    while (name.size() < kNameSize) {
        const char letter = char(rt::ld8(m, at + uint32_t(name.size()), 0));
        if (!letter) return name;
        name += letter;
    }
    return {};
}

}  // namespace

std::string demand_file(std::string_view resource) {
    uint32_t hash = 0;
    for (const char letter : resource.substr(std::min<size_t>(resource.size(), 4))) {
        hash = (hash << 4) + (uint8_t(letter) & 0xDFu);
        if (const uint32_t high = hash & 0xF0000000u) hash ^= high >> 24 | high;
    }
    return strf("demand/%08x", hash);
}

std::vector<std::string> files_of_any_scene() {
    std::vector<std::string> files;
    for (const char* name : {"aid_model_ghoulies_misc_transitionbook", "aid_texture_ghoulies_transition_blood_down", "aid_texture_ghoulies_scoreboard_pauseicons_bonusbooks"})
        files.push_back(demand_file(name));
    return files;
}

std::vector<std::string> files_of_scene(const rt::Mem& m, std::string_view bundle) {
    std::vector<std::string> files;
    constexpr std::string_view folder = "bundles/aid_script/", ending = ".bnl";
    if (!bundle.starts_with(folder) || !bundle.ends_with(ending) || bundle.size() <= folder.size() + ending.size()) return files;
    const std::string scene = "aid_script_" + std::string(bundle.substr(folder.size(), bundle.size() - folder.size() - ending.size()));
    const auto add = [&](const std::string& name) {
        if (!name.starts_with("aid_")) return;
        if (std::string file = demand_file(name); std::ranges::find(files, file) == files.end()) files.push_back(std::move(file));
    };
    const auto book = [&](uint32_t row) {
        if (row < kBooksCount) add(name_at(m, kBooks + row * kBookSize + kNameSize));
    };
    const auto screen_before = [&](uint32_t at) {
        const uint32_t row = rt::ld32(m, at + kNameSize, 0), screen = kScreens + row * kScreenSize;
        if (row >= kScreensCount || !inside(m, screen, kScreenSize)) return;
        add(name_at(m, screen)), add(name_at(m, screen + kNameSize));
        book(rt::ld32(m, screen + 0x104, 0));
    };
    for (uint32_t k = 0; k < kMostScenes; ++k) {
        const uint32_t at = kScenes + k * kSceneSize;
        const std::string name = inside(m, at, 2 * kSceneSize) ? name_at(m, at) : std::string();
        if (!name.starts_with("aid_script_")) break;  // the table's end, or no table
        if (name != scene) continue;
        book(rt::ld32(m, at + 0x88, 0));
        if (name_at(m, at + kSceneSize).starts_with("aid_script_")) screen_before(at + kSceneSize);
        screen_before(at);
        break;
    }
    return files;
}

}  // namespace qilin::host
