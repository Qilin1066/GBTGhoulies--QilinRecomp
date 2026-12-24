// The settings menu's runs through the story (comfort.run_clock, run_clock.hpp):
// the one under way, those that are over with what is noted of them, the best
// one's scenes, and it written for LiveSplit.
#include <algorithm>
#include <cstddef>
#include <iterator>
#include <string>

#include "imgui.h"
#include "menu.hpp"
#include "menu_widgets.hpp"
#include "run_clock.hpp"

namespace qilin::ui {
namespace ImGui = menu_imgui;  // (translated and found as the menu's other settings: menu_widgets.hpp)
using menu_imgui::T;

namespace {

// What the times alone don't say of a run.
std::string about(const RunsShown::Line& run) {
    std::string text;
    if (run.sittings > 1) text += " " + fill(T("In {0} sittings."), {std::to_string(run.sittings)});
    std::string with;
    for (size_t k = 0; k < std::size(kRunNotes); ++k)
        if (run.notes >> k & 1) with += (with.empty() ? "" : ", ") + std::string(T(kRunNotes[k].words));
    if (!with.empty()) text += " " + fill(T("With: {0}."), {with});
    return text;
}

}  // namespace

void Menu::run_section() {
    if (ImGui::Checkbox("Clock for a whole run", &s_.run_clock)) changed();
    if (!s_.run_clock || !runs.shown || !ImGui::FoldedList("Runs through the story")) return;
    const RunsShown shown = runs.shown();
    // Asked once more before anything is lost.
    const auto button = [&](RunAsked what, const char* words, const char* surely) {
        const bool asked = run_asked_ == what;
        ImGui::PushID("runs");  // (the scenes' times have a button of the same words)
        const bool pressed = ImGui::Button(asked ? surely : words);
        ImGui::PopID();
        if (pressed) run_asked_ = asked ? RunAsked::None : what, run_note_.clear();
        return pressed && asked;
    };
    const char* const not_kept = "The list of runs couldn't be written.";
    if (shown.now) {
        menu_imgui::Reading(fill(T("Under way since {0}: {1} played, {2} real time."), {shown.now->day, shown.now->played, shown.now->real}) + about(*shown.now));
        if (button(RunAsked::GiveUp, "Give up this run", "Yes, give it up") && runs.give_up && !runs.give_up()) run_note_ = T(not_kept);
    } else {
        ImGui::TextWrapped("No run is under way here. One begins by itself with a new story.");
    }
    size_t place = 0;
    for (const RunsShown::Line& run : shown.done)
        menu_imgui::Reading(std::to_string(++place) + ". " + fill(T("{0}: {1} played, {2} real time."), {run.day, run.played, run.real}) + (run.best ? std::string(" ") + T("The best run.") : "") + about(run));
    if (!shown.best.empty()) {
        if (ImGui::Button("Write the best run for LiveSplit") && runs.livesplit) {
            bool written = false;
            const std::string file = runs.livesplit(&written);
            run_note_ = fill(written ? T("The best run is in {0}.") : T("The best run couldn't be written to {0}."), {file});
        }
    }
    if (!shown.done.empty() && button(RunAsked::Forget, "Forget these runs", "Yes, forget them all") && runs.forget && !runs.forget()) run_note_ = T(not_kept);
    if (!run_note_.empty()) menu_imgui::Reading(run_note_);
    if (shown.best.empty() || !ImGui::Fold("The best run, scene by scene", "")) return;
    for (const auto& [took, split] : shown.best) {
        const auto [chapter, scene] = chapter_and_scene(split.scene);
        ImGui::TextUnformatted((fill(T("Chapter {0}, scene {1}: {2}"), {chapter, scene, run_words(split.played)}) + "  (+" + took + ")").c_str());
    }
}

}  // namespace qilin::ui
