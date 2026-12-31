// The settings menu's layer over ImGui, which menu.cpp uses under ImGui's own
// name (namespace ImGui = menu_imgui, inside qilin::ui). A page is written as
// for ImGui, in English; here each label
// - is shown in the menu's language (menu_text.hpp), its place in ImGui kept
//   whatever the words (the "###" part), so changing the language doesn't
//   lose a controller's place;
// - is left out while the player looks for something else (Find): the pages
//   are drawn one after another and only what matches is let through, with
//   its section's name over it;
// - is remembered while it's chosen or pointed at, for the explanation at
//   the menu's foot (kHelp), and with its value for reading aloud
//   (Menu::read_aloud);
// - has a dot before it while its setting isn't at its default (kSettingOf),
//   and goes back to it by itself: Delete, a controller's Y, a right click,
//   or a press on the dot;
// - is changed with left and right while it's chosen, a slider or a list.
// A setting added to a page gets the first three without more being done for it.
// What isn't declared here is ImGui's own.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "imgui.h"
#include "menu_text.hpp"

// Three of ImGui's own (imgui_internal.h, which is large): the last item taken
// as the keyboard's and the controller's place, and a key kept for it.
namespace ImGui {
IMGUI_API void FocusItem();
IMGUI_API void SetKeyOwner(ImGuiKey key, ImGuiID owner_id, ImGuiInputFlags flags);
IMGUI_API bool IsKeyPressed(ImGuiKey key, ImGuiInputFlags flags, ImGuiID owner_id);
}  // namespace ImGui

namespace qilin::ui::menu_imgui {

using namespace ::ImGui;

struct State {
    Lang lang = Lang::English;
    // Find: the words looked for, folded; or only what is changed from the
    // defaults. Neither: everything is shown.
    std::vector<std::string> words_wanted;
    bool changed_only = false;
    bool folds_open = false;  // every fold (qilin_menu_preview --open-folds)
    bool finding() const { return changed_only || !words_wanted.empty(); }
    // The two while a popup asks something: what it holds isn't searched.
    std::vector<std::string> words_aside;
    bool changed_aside = false, shown_aside = false;
    const char* page = "";          // the page being searched, and its number
    int page_number = 0;
    // What the player chose to go to in Find: a section of its page, and the
    // item to be chosen there ("": its first), once the section is reached.
    const char* go_section = nullptr;
    std::string go_item;
    int go_page = 0;
    bool focus_next = false;
    const char* section = nullptr;  // the section's name, not drawn yet
    const char* in_section = nullptr;  // the same, drawn or not
    bool section_matches = false;   // its name has what's wanted: all of it is shown
    bool shown = true;              // the last item was (the words after it belong to it)
    bool same_line = false;         // SameLine asked for, for the next item that is shown
    uint32_t matches = 0;
    std::string help;            // the label chosen or pointed at this frame
    bool pointed = false;        // ... by the mouse, which goes before the place of the keyboard or controller
    // What is chosen or pointed at, in the menu's language, and its value: for reading aloud.
    std::string words, value;
    std::string row;             // the table's row being drawn, said before its cells' own words
    // The settings not at their defaults, by the file's names for them.
    std::set<std::string, std::less<>> changed;
    const std::map<std::string, std::string, std::less<>>* defaults = nullptr;
    const char* reset = nullptr;     // the label whose setting the player has just put back
    bool is_changed = false;         // the item chosen or pointed at is one of them,
    std::string default_value;       // whose default is this ("": not said)
    double stepped_at = -10.0;       // when left or right last changed something (ImGui::GetTime)
    float mark_room = 0.0f;          // what the pages leave free at their left for the dots
};
inline State g_state;

inline const char* T(const char* english) { return translated(g_state.lang, english); }

// `name` ("display.gamma") is one of `names`, separated by commas, where a
// last * stands for anything ("display.shadow_*").
inline bool named_in(std::string_view name, std::string_view names) {
    while (!names.empty()) {
        const size_t comma = names.find(',');
        std::string_view one = names.substr(0, comma);
        if (one.ends_with('*') ? name.starts_with(one.substr(0, one.size() - 1)) : name == one) return true;
        if (comma == std::string_view::npos) break;
        names.remove_prefix(comma + 1);
    }
    return false;
}
// How many of the settings `names` stands for are changed.
inline int changed_among(std::string_view names) {
    return int(std::ranges::count_if(g_state.changed, [&](const std::string& c) { return named_in(c, names); }));
}
inline bool is_changed(const char* label) {
    const char* names = g_state.changed.empty() ? nullptr : setting_of(label);
    return names && changed_among(names) > 0;
}

// `text` in lines no wider than `room`, broken at its spaces: a label was cut
// off at the window's side, in a small window or with large text (most of
// all in German and French, whose words are longer).
inline std::string fitted(std::string text, float room) {
    if (room <= 0 || ::ImGui::CalcTextSize(text.c_str()).x <= room) return text;
    size_t line = 0, space = std::string::npos;
    for (size_t at = 0; at <= text.size(); ++at) {
        if (at < text.size() && text[at] == '\n') line = at + 1, space = std::string::npos;
        if (at < text.size() && text[at] != ' ') continue;
        if (space != std::string::npos && ::ImGui::CalcTextSize(text.c_str() + line, text.c_str() + at).x > room) {
            text[space] = '\n';
            line = space + 1;
        }
        space = at;
    }
    return text;
}

// The words shown, and the English as its ImGui name. `beside`: what the
// item itself takes of the line, its label having the rest.
inline std::string named(const char* label) { return std::string(T(label)) + "###" + label; }
inline std::string named(const char* label, float beside) {
    std::string words = T(label);
    if (const size_t hidden = words.find("##"); hidden != std::string::npos) words.resize(hidden);  // ("Space##key")
    return fitted(std::move(words), ::ImGui::GetContentRegionAvail().x - beside) + "###" + label;
}
inline float beside_box() { return ::ImGui::GetFrameHeight() + ::ImGui::GetStyle().ItemInnerSpacing.x; }
inline float beside_field() { return ::ImGui::CalcItemWidth() + ::ImGui::GetStyle().ItemInnerSpacing.x; }
inline float beside_words() { return ::ImGui::GetStyle().FramePadding.x * 2; }

// What's wanted is in the label, in what the menu's foot says about it (in
// either language: "slow" finds what to lower), or among the other words for
// it (kAlso: "fps" finds the frame rate). Every word has to be in one of them.
inline bool about_wanted(const char* label) {
    static std::map<std::string, Searched, std::less<>> known;
    static Lang lang = Lang::English;
    if (std::exchange(lang, g_state.lang) != g_state.lang) known.clear();
    auto it = known.find(std::string_view(label));
    if (it == known.end()) {
        const char* help = help_for(label);
        it = known.emplace(label, Searched({label, T(label), help, T(help), also_called(Lang::English, label), also_called(g_state.lang, label)})).first;
    }
    return it->second.has_all(g_state.words_wanted);
}

// ImGui's small button is as high as a line and cuts what is below: the menu's
// letters reach lower ("g", "j"), so this one goes down as far as they do.
inline bool low_button(const char* label) {
    ImGuiStyle& style = ::ImGui::GetStyle();
    const float high = ::ImGui::CalcTextSize(label, nullptr, true).y + std::ceil(::ImGui::GetFontSize() * 0.16f);
    ::ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(style.FramePadding.x, 0));
    ::ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(style.ButtonTextAlign.x, 0));
    const bool pressed = ::ImGui::Button(label, ImVec2(0, high));
    ::ImGui::PopStyleVar(2);
    return pressed;
}
// The section's name over the first of its settings found, with its page's,
// and a way there, to `item`.
inline void aloud(std::string words, std::string value = {}, const char* label = "");
inline bool section_header(const char* item) {
    State& g = g_state;
    if (!g.section) return false;
    const char* section = std::exchange(g.section, nullptr);
    const std::string where = std::string(T(g.page)) + (g.lang == Lang::French ? "\u00a0: " : ": ") + T(section);
    ::ImGui::SeparatorText(where.c_str());
    const char* go = T("Go there");
    const ImGuiStyle& style = ::ImGui::GetStyle();
    const float room = ::ImGui::GetContentRegionAvail().x, left = room - ::ImGui::CalcTextSize(go).x - style.FramePadding.x * 2;
    if (left > ::ImGui::CalcTextSize(where.c_str()).x + ::ImGui::GetFontSize() * 4) ::ImGui::SameLine(::ImGui::GetCursorPosX() + left);
    // (Solid: the section's line went through its words.)
    const ImVec4 over = ::ImGui::GetStyleColorVec4(ImGuiCol_Button), under = ::ImGui::GetStyleColorVec4(ImGuiCol_WindowBg);
    const auto mix = [&](float a, float b) { return b + (a - b) * over.w; };
    ::ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(mix(over.x, under.x), mix(over.y, under.y), mix(over.z, under.z), 1.0f));
    ::ImGui::PushID(section);
    if (low_button((std::string(go) + "###go").c_str())) g.go_section = section, g.go_item = item, g.go_page = g.page_number;
    ::ImGui::PopID();
    ::ImGui::PopStyleColor();
    aloud(where + ", " + go);
    return true;
}

// (`item`: what the way there chooses, where that isn't the label itself.)
inline bool wants(const char* label, const char* item = nullptr) {
    State& g = g_state;
    if (!g.finding()) return g.shown = true;
    g.shown = (!g.changed_only || is_changed(label)) && (g.words_wanted.empty() || g.section_matches || about_wanted(label));
    const bool same_line = std::exchange(g.same_line, false);
    if (!g.shown) return false;
    ++g.matches;
    if (!section_header(item ? item : label) && same_line) ::ImGui::SameLine();
    return true;
}
// Words by themselves: shown with their section, or after an item that is.
inline bool wants_words() {
    State& g = g_state;
    if (!g.finding()) return true;
    const bool same_line = std::exchange(g.same_line, false);
    if (!g.section_matches && !g.shown) return false;
    if (!section_header("") && same_line) ::ImGui::SameLine();
    return true;
}
// The last item, if it's chosen or pointed at: what it is in the player's
// words, what it is set to, and the label its explanation goes by.
inline void aloud(std::string words, std::string value, const char* label) {
    State& g = g_state;
    if (g.focus_next && (g.go_item.empty() || g.go_item == label)) {
        g.focus_next = false;
        ::ImGui::FocusItem();
        ::ImGui::SetNavCursorVisible(true);
    }
    const bool hovered = ::ImGui::IsItemHovered();
    if (!hovered && (g.pointed || !::ImGui::IsItemFocused())) return;
    if (hovered) g.pointed = true;
    g.help = label;
    if (const size_t hidden = words.find("##"); hidden != std::string::npos) words.resize(hidden);
    g.words = g.row.empty() ? std::move(words) : g.row + ", " + words;
    g.value = std::move(value);
    g.is_changed = false;
    g.default_value.clear();
}

// Whether a controller works the menu now. Its keys come to ImGui even while
// another window has the focus, or an input is being set (Menu::tick).
inline bool pad_works() { return (::ImGui::GetIO().BackendFlags & ImGuiBackendFlags_HasGamepad) != 0; }

// The dot before the last item where its setting isn't at its default, and
// the ways to put it back.
inline void mark(const char* label, const std::string& default_value) {
    State& g = g_state;
    if (!is_changed(label)) return;
    if (g.help == label) g.is_changed = true, g.default_value = default_value;
    const ImVec2 from = ::ImGui::GetItemRectMin(), to = ::ImGui::GetItemRectMax();
    // In the page's margin, or the gap after the item before it on its line.
    const float gap = ::ImGui::GetStyle().ItemSpacing.x, left = from.x - ::ImGui::GetWindowPos().x < g.mark_room * 1.5f ? g.mark_room : gap;
    const float middle = from.y + std::min(::ImGui::GetFrameHeight(), to.y - from.y) * 0.5f;
    ::ImGui::GetWindowDrawList()->AddCircleFilled(ImVec2(from.x - left * 0.5f, middle), ::ImGui::GetFontSize() * 0.18f, IM_COL32(255, 217, 102, 255));
    // (As the press is let go, still on it: a finger that scrolls the page starts there too.)
    const auto on_dot = [&](const ImVec2& p) { return p.x >= from.x - left && p.x < from.x && p.y >= from.y && p.y < to.y; };
    const ImGuiIO& io = ::ImGui::GetIO();
    const bool dot = ::ImGui::IsMouseReleased(ImGuiMouseButton_Left) && ::ImGui::IsWindowHovered() && on_dot(io.MousePos) &&
                     on_dot(io.MouseClickedPos[ImGuiMouseButton_Left]);
    const bool keys = ::ImGui::IsItemFocused() && !::ImGui::IsAnyItemActive() &&
                      (::ImGui::IsKeyPressed(ImGuiKey_Delete, false) || (pad_works() && ::ImGui::IsKeyPressed(ImGuiKey_GamepadFaceUp, false)));
    if (dot || keys || ::ImGui::IsItemClicked(ImGuiMouseButton_Right)) g.reset = label;
}
inline void about(const char* label, std::string value = {}, const std::string& default_value = {}) {
    aloud(T(label), std::move(value), label);
    mark(label, default_value);
}

// Left and right, on the keyboard or the D-pad, while the last item is chosen
// and not being worked: -1 or 1 (a list or a slider changes by it at once;
// before, it had to be opened or taken hold of first). Not the stick, which
// goes through a page seldom quite straight.
inline int side_step() {
    if (!::ImGui::IsItemFocused() || ::ImGui::IsItemActive()) return 0;
    const ImGuiID item = ::ImGui::GetItemID();
    int step = 0;
    for (const auto& [key, way] : {std::pair{ImGuiKey_LeftArrow, -1}, {ImGuiKey_RightArrow, 1}, {ImGuiKey_GamepadDpadLeft, -1}, {ImGuiKey_GamepadDpadRight, 1}}) {
        ::ImGui::SetKeyOwner(key, item, ImGuiInputFlags_None);  // (else it looks for an item beside this one)
        const bool pad = key == ImGuiKey_GamepadDpadLeft || key == ImGuiKey_GamepadDpadRight;
        if ((!pad || pad_works()) && ::ImGui::IsKeyPressed(key, ImGuiInputFlags_Repeat, item)) step = way;
    }
    if (step) g_state.stepped_at = ::ImGui::GetTime();
    return step;
}

// `label`'s section is the one the player chose to go to in Find: it is brought to the top.
inline bool gone_to(const char* label) {
    State& g = g_state;
    if (!g.go_section || std::string_view(g.go_section) != label) return false;
    g.go_section = nullptr;
    return g.focus_next = true;
}

inline void find_section(const char* label) {
    State& g = g_state;
    g.section = g.in_section = label;
    g.section_matches = !g.changed_only && Searched({label, T(label)}).has_all(g.words_wanted);
    g.shown = g.same_line = false;
}
inline void SeparatorText(const char* label) {
    if (g_state.finding()) return find_section(label);
    const bool here = gone_to(label);
    ::ImGui::SeparatorText(T(label));
    if (here) ::ImGui::SetScrollHereY(0.0f);
}
// A section of what is seldom needed, folded away until it's opened (Find
// looks in it all the same). `names`: its settings, as changed_among has
// them; how many are changed is said beside its name.
inline bool Fold(const char* label, const char* names) {
    if (g_state.finding()) {
        find_section(label);
        return true;
    }
    const bool here = gone_to(label);
    if (here || g_state.folds_open) ::ImGui::SetNextItemOpen(true);
    std::string words = T(label);
    if (const int n = changed_among(names)) words += " " + fill(T("(changed: {0})"), {std::to_string(n)});
    const bool open = ::ImGui::CollapsingHeader((words + "###" + label).c_str());
    if (here) ::ImGui::SetScrollHereY(0.0f);
    aloud(words, T(open ? "Open" : "Folded"), label);
    return open;
}
// A list to read, folded away among a section's settings. Find has its name
// alone, with the way there, and goes on with the section it is in.
inline bool FoldedList(const char* label) {
    State& g = g_state;
    if (!g.finding()) return Fold(label, "");
    const char* const section = g.section;
    const char* const in_section = g.in_section;
    const bool matches = g.section_matches;
    find_section(label);
    const bool found = g.section_matches;
    if (found) ++g.matches, section_header("");
    g.section = found ? in_section : section, g.in_section = in_section, g.section_matches = matches;
    return false;
}
// A setting that is on its page only with another one: `now` it is. In Find it
// is named all the same, with what it needs.
inline bool offered(bool now, const char* label, const char* needs) {
    if (now) return true;
    if (g_state.finding() && wants(label, needs)) {
        ::ImGui::PushStyleColor(ImGuiCol_Text, ::ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
        ::ImGui::TextWrapped("%s", fill(T("{0}: only with \"{1}\"."), {T(label), T(needs)}).c_str());
        ::ImGui::PopStyleColor();
        g_state.shown = false;
    }
    return false;
}
inline void SameLine(float offset = 0.0f, float spacing = -1.0f) {
    if (!g_state.finding()) ::ImGui::SameLine(offset, spacing);
    else g_state.same_line = true;
}

inline bool Checkbox(const char* label, bool* v) {
    if (!wants(label)) return false;
    const bool changed = ::ImGui::Checkbox(named(label, beside_box()).c_str(), v);
    about(label, T(*v ? "On" : "Off"), T(*v ? "Off" : "On"));
    return changed;
}
inline bool RadioButton(const char* label, int* v, int button) {
    if (!wants(label)) return false;
    const bool changed = ::ImGui::RadioButton(named(label, beside_box()).c_str(), v, button);
    aloud(T(label), *v == button ? T("Chosen") : "", label);
    if (*v == button) mark(label, "");
    return changed;
}
inline bool Button(const char* label) {
    if (!wants(label)) return false;
    const bool pressed = ::ImGui::Button(named(label, beside_words()).c_str());
    about(label);
    return pressed;
}
inline bool SliderInt(const char* label, int* v, int least, int most, const char* format = "%d", ImGuiSliderFlags flags = 0) {
    if (!wants(label)) return false;
    // (A held for a while turns a slider into a box to type in, where a controller has nothing to type with.)
    if (::ImGui::IsKeyDown(ImGuiKey_GamepadFaceDown)) flags |= ImGuiSliderFlags_NoInput;
    bool changed = ::ImGui::SliderInt(named(label, beside_field()).c_str(), v, least, most, format, flags);
    if (const int way = side_step()) {
        // To the next round number that way.
        const int step = most - least <= 30 ? 1 : most - least <= 200 ? 5 : 10;
        const int below = *v / step - (*v % step < 0 ? 1 : 0);
        const int to = std::clamp(way > 0 ? (below + 1) * step : *v == below * step ? *v - step : below * step, least, most);
        changed |= std::exchange(*v, to) != to;
    }
    const auto shown = [&](int number) {
        char text[48];
        std::snprintf(text, sizeof text, format, number);
        return std::string(text);
    };
    const char* names = setting_of(label);
    const auto usual = names && g_state.defaults ? g_state.defaults->find(std::string_view(names)) : decltype(g_state.defaults->end()){};
    const bool number = names && g_state.defaults && usual != g_state.defaults->end() && !usual->second.empty() &&
                        usual->second.find_first_not_of("-0123456789") == std::string::npos;
    about(label, shown(*v), number ? shown(std::atoi(usual->second.c_str())) : std::string());
    return changed;
}
inline bool Selectable(const char* label, bool selected = false) {
    const bool pressed = ::ImGui::Selectable(named(label).c_str(), selected);
    if (selected) ::ImGui::SetItemDefaultFocus();  // (a list opened at its first entry, not at the one chosen)
    aloud(T(label), selected ? T("Chosen") : "");
    return pressed;
}
// A list's ImGui name, its box made wide enough for `widest` where the usual
// is too narrow (at large text sizes only the start of a choice was seen), its
// label then above it if there's no room left beside it.
inline std::string field_name(const char* label, float widest) {
    const ImGuiStyle& style = ::ImGui::GetStyle();
    const float needed = widest + style.FramePadding.x * 2 + ::ImGui::GetFrameHeight(), room = ::ImGui::GetContentRegionAvail().x;
    if (needed <= ::ImGui::CalcItemWidth()) return named(label, beside_field());
    const float width = std::min(needed, room), beside = room - width - style.ItemInnerSpacing.x;
    const bool on_top = beside < room * 0.3f;
    if (on_top) {
        ::ImGui::PushTextWrapPos(0.0f);
        ::ImGui::TextUnformatted(T(label));
        ::ImGui::PopTextWrapPos();
    }
    ::ImGui::SetNextItemWidth(width);  // (after the words, which would have had it)
    if (!on_top) return fitted(T(label), beside) + "###" + label;
    return std::string("###") + label;
}
// (`other`: what is shown where *v is none of them.)
inline bool Combo(const char* label, int* v, const char* const items[], int count, const char* other = "") {
    if (!wants(label)) return false;
    float widest = ::ImGui::CalcTextSize(other).x;
    for (int i = 0; i < count; ++i) widest = std::max(widest, ::ImGui::CalcTextSize(T(items[i])).x);
    const int before = *v;
    const auto preview = [&] { return *v >= 0 && *v < count ? T(items[*v]) : other; };
    // (Not ImGui's own: its entries weren't read aloud as the player went through them.)
    if (::ImGui::BeginCombo(field_name(label, widest).c_str(), preview())) {
        for (int i = 0; i < count; ++i) {
            ::ImGui::PushID(i);
            if (Selectable(items[i], i == *v)) *v = i;
            ::ImGui::PopID();
        }
        ::ImGui::EndCombo();
    } else {
        if (const int way = side_step()) *v = std::clamp(*v + way, 0, std::max(count - 1, 0));
        about(label, preview());
    }
    return *v != before;
}
// `shown`: whether it was drawn, for a caller that asks about the item after it.
inline bool InputTextWithHint(const char* label, const char* hint, char* text, size_t size, bool* shown = nullptr) {
    const bool there = wants(label);
    if (shown) *shown = there;
    if (!there) return false;
    const bool changed = ::ImGui::InputTextWithHint(field_name(label, ::ImGui::CalcTextSize(T(hint)).x).c_str(), T(hint), text, size);
    about(label, text);
    return changed;
}
// (EndCombo after true, as ImGui's. The entries are Selectables, which Find leaves alone.)
inline bool BeginCombo(const char* label, const char* preview) {
    if (!wants(label)) return false;
    const bool open = ::ImGui::BeginCombo(field_name(label, ::ImGui::CalcTextSize(T(preview)).x).c_str(), T(preview));
    if (!open) about(label, T(preview));
    return open;
}
// What Find leaves alone still goes beside the item before it where the page says so.
inline void take_same_line() {
    if (std::exchange(g_state.same_line, false)) ::ImGui::SameLine();
}
inline bool SmallButton(const char* label) {
    take_same_line();
    const bool pressed = low_button(named(label, beside_words()).c_str());
    aloud(T(label));
    return pressed;
}
// The room beside each of these tabs' words: the usual, or less where they wouldn't all fit in `room`
// (large text, a small window: the longest one's words were cut off).
inline float tab_padding(const std::vector<const char*>& labels, float room) {
    const ImGuiStyle& style = ::ImGui::GetStyle();
    for (const char* label : labels) room -= ::ImGui::CalcTextSize(T(label)).x + style.ItemInnerSpacing.x + 1.0f;
    return std::clamp(std::floor(room / (2.0f * float(labels.size()))), std::floor(style.FramePadding.x * 0.4f), style.FramePadding.x);
}
inline bool BeginTabItem(const char* label, bool* open, ImGuiTabItemFlags flags) {
    const bool shown = ::ImGui::BeginTabItem(named(label).c_str(), open, flags);
    aloud(T(label), T("page"));
    return shown;
}
// Words that can be gone to like a setting, so that the keyboard or a
// controller reaches all of a page of them, and they are read aloud.
inline void Reading(const std::string& text) {
    if (!wants(text.c_str())) return;
    const float room = ::ImGui::GetContentRegionAvail().x;
    const ImVec2 at = ::ImGui::GetCursorScreenPos(), size = ::ImGui::CalcTextSize(text.c_str(), nullptr, false, room);
    ::ImGui::PushID(text.c_str());
    ::ImGui::Selectable("##words", false, 0, ImVec2(0, size.y));
    ::ImGui::PopID();
    aloud(text);
    ::ImGui::GetWindowDrawList()->AddText(nullptr, 0.0f, at, ::ImGui::GetColorU32(ImGuiCol_Text), text.c_str(), nullptr, room);
}
inline void OpenPopup(const char* label) { ::ImGui::OpenPopup(named(label).c_str()); }
inline bool BeginPopupModal(const char* label, bool* open, ImGuiWindowFlags flags) {
    if (!::ImGui::BeginPopupModal(named(label).c_str(), open, flags)) return false;
    ::ImGui::SetNavCursorVisible(true);  // (the first answer is highlighted whatever opened it: a hidden highlight takes no key and no button)
    State& g = g_state;
    g.words_aside = std::exchange(g.words_wanted, {}), g.changed_aside = std::exchange(g.changed_only, false), g.shown_aside = g.shown;
    return true;
}
inline void EndPopup() {
    State& g = g_state;
    g.words_wanted = std::exchange(g.words_aside, {}), g.changed_only = std::exchange(g.changed_aside, false), g.shown = g.shown_aside;
    ::ImGui::EndPopup();
}
inline bool BeginTable(const char* id, int columns, ImGuiTableFlags flags) {
    if (g_state.finding() && !g_state.section_matches) return false;
    return wants_words() && ::ImGui::BeginTable(id, columns, flags);
}
inline void TableSetupColumn(const char* label, ImGuiTableColumnFlags flags = 0, float width = 0.0f) { ::ImGui::TableSetupColumn(T(label), flags, width); }

inline void TextUnformatted(const char* text) { ::ImGui::TextUnformatted(T(text)); }
template <class... Args>
void TextWrapped(const char* format, Args... args) {
    if (!wants_words()) return;
    ::ImGui::PushTextWrapPos(0.0f);
    if constexpr (sizeof...(args) == 0) ::ImGui::TextUnformatted(T(format));
    else ::ImGui::Text(T(format), args...);
    ::ImGui::PopTextWrapPos();
}
template <class... Args>
void TextDisabled(const char* format, Args... args) {
    if (!wants_words()) return;
    ::ImGui::PushStyleColor(ImGuiCol_Text, ::ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ::ImGui::PushTextWrapPos(0.0f);
    if constexpr (sizeof...(args) == 0) ::ImGui::TextUnformatted(T(format));
    else ::ImGui::Text(T(format), args...);
    ::ImGui::PopTextWrapPos();
    ::ImGui::PopStyleColor();
}
template <class... Args>
void BulletText(const char* format, Args... args) {
    if (!wants_words()) return;
    ::ImGui::Bullet();
    ::ImGui::SameLine(0.0f, ::ImGui::GetStyle().ItemInnerSpacing.x);
    ::ImGui::PushTextWrapPos(0.0f);
    if constexpr (sizeof...(args) == 0) ::ImGui::TextUnformatted(T(format));
    else ::ImGui::Text(T(format), args...);
    ::ImGui::PopTextWrapPos();
}
template <class... Args>
void TextColored(const ImVec4& colour, const char* format, Args... args) {
    take_same_line();
    ::ImGui::PushStyleColor(ImGuiCol_Text, colour);
    ::ImGui::PushTextWrapPos(0.0f);
    if constexpr (sizeof...(args) == 0) ::ImGui::TextUnformatted(T(format));
    else ::ImGui::Text(T(format), args...);
    ::ImGui::PopTextWrapPos();
    ::ImGui::PopStyleColor();
}

}  // namespace qilin::ui::menu_imgui
