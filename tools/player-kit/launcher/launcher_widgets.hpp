// Dear ImGui's functions that show words, for main.cpp: the words translated
// (launcher_text.hpp), and a label too long for the window broken in lines.
// A widget keeps its English label as its ImGui name. TextUnformatted and
// InputText are ImGui's own: a game's title, a log's lines, a typed path.
#pragma once

#include <algorithm>
#include <cstdio>
#include <string>

#include "imgui.h"
#include "launcher_text.hpp"
#include "read_aloud.hpp"

namespace qilin::launcher::widgets {

using namespace ::ImGui;

inline ImVec2 CalcTextSize(const char* text, const char* end = nullptr) {
    return end ? ::ImGui::CalcTextSize(text, end) : ::ImGui::CalcTextSize(tr(text).c_str());
}

// `label` translated, in lines no wider than the window (`padding`: the widget's own share of it).
inline std::string label_in_lines(const char* label, float padding) {
    std::string words = tr(label);
    const float room = ::ImGui::GetContentRegionAvail().x - padding;
    // Each space the text up to the next one doesn't fit after becomes a line's end.
    std::size_t line = 0;
    for (std::size_t at = words.find(' '); room > 0 && at != std::string::npos; at = words.find(' ', at + 1)) {
        const std::size_t end = std::min(words.find(' ', at + 1), words.size());
        if (at > line && ::ImGui::CalcTextSize(words.c_str() + line, words.c_str() + end).x > room) words[at] = '\n', line = at + 1;
    }
    return words + "###" + label;
}
// The last item, for a voice (read_aloud.hpp) while the keyboard or controller is on it: `words` as they are shown.
inline void read_item(const std::string& words, const std::string& value = {}) {
    if (g_reading.on() && ::ImGui::IsItemFocused()) g_reading.item(words, value);
}
inline bool Button(const char* label, const ImVec2& size = ImVec2(0, 0)) {
    const bool pressed = ::ImGui::Button(label_in_lines(label, ::ImGui::GetStyle().FramePadding.x * 2).c_str(), size);
    read_item(tr(label));
    return pressed;
}
inline bool SmallButton(const char* label) {
    const bool pressed = ::ImGui::SmallButton(label_in_lines(label, ::ImGui::GetStyle().FramePadding.x * 2).c_str());
    read_item(tr(label));
    return pressed;
}
inline bool Checkbox(const char* label, bool* on) {
    const bool changed = ::ImGui::Checkbox(label_in_lines(label, ::ImGui::GetFrameHeight() + ::ImGui::GetStyle().ItemInnerSpacing.x).c_str(), on);
    read_item(tr(label), tr(*on ? "on" : "off"));
    return changed;
}
inline bool Selectable(const char* label, bool selected = false) {  // (its words are names, or translated by the caller)
    const bool pressed = ::ImGui::Selectable(label, selected);
    const std::string_view words(label);
    read_item(std::string(words.substr(0, words.find("##"))));
    return pressed;
}
inline void SeparatorText(const char* label) {
    g_reading.line(tr(label));
    ::ImGui::SeparatorText(tr(label).c_str());
}
// (In lines, no wider than the window has room for.)
inline void SetTooltip(const char* text) {
    if (!::ImGui::BeginTooltip()) return;
    ::ImGui::PushTextWrapPos(std::min(::ImGui::GetFontSize() * 24.0f, ::ImGui::GetMainViewport()->WorkSize.x * 0.9f));
    ::ImGui::TextUnformatted(tr(text).c_str());
    ::ImGui::PopTextWrapPos();
    ::ImGui::EndTooltip();
}
// Its words in the bar where they fit, else in lines above it: a long language or large text had them cut off at the side.
inline void ProgressBar(float fraction, const ImVec2& size, const char* overlay) {
    const std::string words = tr(overlay);
    g_reading.progress(fraction, words);
    const float width = size.x > 0 ? size.x : ::ImGui::GetContentRegionAvail().x + (size.x < -1 ? size.x : 0);
    const bool fits = ::ImGui::CalcTextSize(words.c_str()).x + ::ImGui::GetStyle().FramePadding.x * 2 <= width;
    if (!fits) {
        ::ImGui::PushTextWrapPos(0.0f);
        ::ImGui::TextUnformatted(words.c_str());
        ::ImGui::PopTextWrapPos();
    }
    ::ImGui::ProgressBar(fraction, size, fits ? words.c_str() : "");
}

// The text is put together first: its phrase is the whole of it.
template <class... Args>
std::string put_together(const char* format, Args... args) {
    if constexpr (sizeof...(Args) == 0) return format;
    else {
        std::string out(static_cast<std::size_t>(std::max(std::snprintf(nullptr, 0, format, args...), 0)), '\0');
        std::snprintf(out.data(), out.size() + 1, format, args...);
        return out;
    }
}
template <class... Args>
void Text(const char* format, Args... args) {
    const std::string words = tr(put_together(format, args...));
    g_reading.line(words);
    ::ImGui::PushTextWrapPos(0.0f);
    ::ImGui::TextUnformatted(words.c_str());
    ::ImGui::PopTextWrapPos();
}
template <class... Args>
void TextColored(const ImVec4& colour, const char* format, Args... args) {
    const std::string words = tr(put_together(format, args...));
    g_reading.line(words);
    ::ImGui::PushStyleColor(ImGuiCol_Text, colour);
    ::ImGui::PushTextWrapPos(0.0f);
    ::ImGui::TextUnformatted(words.c_str());
    ::ImGui::PopTextWrapPos();
    ::ImGui::PopStyleColor();
}

}  // namespace qilin::launcher::widgets
