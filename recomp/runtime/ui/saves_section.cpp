// The settings menu's saves: a copy of all of them made now, and an older
// copy put back (platform/saves.hpp). Putting back waits for the game's next
// start: the running game holds the save it loaded, and would write it over.
#include <algorithm>
#include <cstdio>
#include <iterator>
#include <optional>
#include <string>
#include <vector>

#include "imgui.h"
#include "menu.hpp"
#include "menu_widgets.hpp"
#include "path.hpp"

namespace qilin::ui {
namespace ImGui = menu_imgui;  // (translated and found as the menu's other settings: menu_widgets.hpp)
using menu_imgui::T;

void Menu::saves_section() {
    namespace saves = platform::saves;
    const std::filesystem::path where = saves::backup_folder(folder_, s_.backup_folder);
    if (!backups_listed_) backups_ = saves::backups(where), restore_asked_ = saves::restore_asked(folder_), backups_listed_ = true;
    ImGui::SeparatorText("Saves");
    if (ImGui::Checkbox("Keep a copy of the saves at each start", &s_.backup_saves)) changed();
    if (ImGui::Button("Copy the saves now")) {
        std::vector<saves::File> files;
        std::string why;
        std::filesystem::path made;
        if (!saves::collect(folder_ / "partition1", files, &why) || !saves::back_up(where, files, saves::kKeepBackups, &made, &why, restore_asked_.value_or(std::filesystem::path())))
            saves_note_ = fill(T("No copy was made: {0}."), {translated_message(menu_imgui::g_state.lang, why)});
        else if (saves::list(files).empty()) saves_note_ = T("There are no saves yet.");
        else if (made.empty()) saves_note_ = T("The newest copy already has the saves as they are now.");
        else saves_note_ = fill(T("Saved as {0}."), {qilin::utf8_path(made)});
        backups_listed_ = false;
    }
    // The list, and what the next start does.
    const std::optional<std::filesystem::path> asked = restore_asked_;
    std::string shown = T("The saves as they are");
    if (asked) {
        const auto it = std::ranges::find(backups_, *asked, &saves::Backup::file);
        shown = fill(T("Back to {0}"), {it != backups_.end() ? it->when : qilin::utf8_path(asked->filename())});
    }
    ImGui::BeginDisabled(backups_.empty() && !asked);
    if (ImGui::BeginCombo("At the next start", shown.c_str())) {
        if (ImGui::Selectable("The saves as they are", !asked)) saves::cancel_restore(folder_), restore_asked_.reset();
        for (const saves::Backup& b : backups_) {
            ImGui::PushID(&b);
            if (ImGui::Selectable(fill(T("Back to {0}"), {b.when}).c_str(), asked && *asked == b.file)) {
                if (saves::ask_restore(folder_, b.file)) restore_asked_ = b.file;
                else saves_note_ = T("This can't be kept for the next start: the data folder can't be written to.");
            }
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    ImGui::EndDisabled();
    if (asked) ImGui::TextWrapped("Quit and start the game again. Today's saves are copied first; saves the copy doesn't have stay.");
    char folder[1024];
    std::snprintf(folder, sizeof folder, "%s", s_.backup_folder.c_str());
    bool drawn = false;
    if (s_.backup_folder.size() < sizeof folder &&
        ImGui::InputTextWithHint("Folder for the copies", "save-backups in the data folder", folder, sizeof folder, &drawn))
        s_.backup_folder = folder;
    if (drawn && ImGui::IsItemDeactivatedAfterEdit()) changed(), backups_listed_ = false;
    if (!saves_note_.empty()) ImGui::TextWrapped("%s", saves_note_.c_str());
}

}  // namespace qilin::ui
