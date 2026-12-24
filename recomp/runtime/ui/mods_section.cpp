// The settings menu's mods: the folders in the data folder's mods, which of
// them are on and which goes first (host/mods.hpp). The game reads the list as
// it starts, so a change waits for the next start.
#include <algorithm>
#include <string>
#include <utility>
#include <vector>

#include "imgui.h"
#include "menu.hpp"
#include "menu_widgets.hpp"
#include "mods_shown.hpp"

namespace qilin::ui {
namespace ImGui = menu_imgui;  // (translated and found as the menu's other settings: menu_widgets.hpp)
using menu_imgui::T;

void Menu::mods_section() {
    if (!mods) return;
    const auto list_them = [&](bool make) {
        mods_ = mods(s_.mods, make), mods_listed_ = true;
    };
    if (!mods_listed_) list_them(false);
    ImGui::SeparatorText("Mods");
    if (ImGui::Button("Look for mods")) list_them(true);
    if (mods_.empty()) {
        ImGui::TextWrapped("No mods are there. Each is a folder in the folder mods, in the data folder.");
        return;
    }
    ImGui::TextWrapped("A mod's files stand in for the disc's, which stay as they are.");
    // Those that are on first, as they go before each other: ticked or undone since, too.
    std::ranges::stable_sort(mods_, {}, [&](const ModShown& m) { return std::ranges::find(s_.mods, m.name) - s_.mods.begin(); });
    std::string up;  // to go before the one above it
    for (const ModShown& mod : mods_) {
        if (mod.archive) {
            ImGui::TextWrapped("%s", mod.name.c_str());
            ImGui::TextWrapped("An archive isn't read: unpack it into a folder of its own here.");
            continue;
        }
        const auto at = std::ranges::find(s_.mods, mod.name);
        const bool on = at != s_.mods.end(), later = on && at != s_.mods.begin();
        bool ticked = on;
        ImGui::PushID(mod.name.c_str());
        if (ImGui::Checkbox(mod.name.c_str(), &ticked)) {
            if (on) s_.mods.erase(at);
            else s_.mods.push_back(mod.name);
            changed();
        } else if (later) {
            ImGui::SameLine();
            if (ImGui::Button("Before the one above")) up = mod.name;
        }
        if (!mod.there) ImGui::TextWrapped("It isn't in the mods folder any more.");
        else if (!mod.files) ImGui::TextWrapped("It has no file named as one of the disc's. The folders bundles, demand and so on have to lie directly in it; pictures alone are a texture pack.");
        else ImGui::TextWrapped("Files that stand in for the disc's: %d", int(mod.files));
        if (mod.left_out) ImGui::TextWrapped("%s", fill(T("Damaged and left out: {0}, the first {1}. The game's log says why."), {std::to_string(mod.left_out), mod.first_out}).c_str());
        ImGui::PopID();
    }
    if (!up.empty()) {
        const auto at = std::ranges::find(s_.mods, up);
        std::iter_swap(at, at - 1);
        changed();
        list_them(false);
    }
    if (s_.mods.size() > 1) ImGui::TextWrapped("Where two have the same file, the one higher up goes first.");
    if (s_.mods != mods_at_start_) ImGui::TextWrapped("The game reads its mods as it starts: quit and start it again.");
}

}  // namespace qilin::ui
