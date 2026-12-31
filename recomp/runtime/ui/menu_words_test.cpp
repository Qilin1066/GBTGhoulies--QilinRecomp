// The settings menu's words in the menu's own font, measured without a
// window: in every language, at the sizes with the least room (640x480, and
// 200% text), no label, button or table cell runs past the window's side,
// and the font has every letter.
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "foot_note.hpp"
#include "imgui.h"
#include "menu_scale.hpp"
#include "menu_widgets.hpp"
#include "platform/settings.hpp"
#include "system_letters.hpp"

using namespace qilin::ui;

namespace {

int failures = 0;
void too_wide(const char* what, const char* words, float by) {
    std::fprintf(stderr, "past the side by %.0f: %s \"%s\" (language %d)\n", double(by), what, words, int(menu_imgui::g_state.lang));
    ++failures;
}

void frame(float width, float height, uint32_t percent, bool list) {
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(width, height);
    io.DeltaTime = 1.0f / 60.0f;
    const float scale = menu_scale(width, height, 1.0f, percent);
    ImGuiStyle style;
    style.ScaleAllSizes(scale);
    style.FontScaleMain = scale;
    ImGui::GetStyle() = style;
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(io.DisplaySize);
    ImGui::Begin("Settings", nullptr, ImGuiWindowFlags_NoDecoration);
    if (ImGui::BeginChild("page")) {
        ImGui::Indent(ImGui::GetFontSize() * 0.75f);  // (menu.cpp's margin for the dots)
        const float side = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x + 1.0f;
        const auto check = [&](const char* what, const char* words) {
            if (const float over = ImGui::GetItemRectMax().x - side; over > 0) too_wide(what, words, over);
        };
        ImGui::PushItemWidth(ImGui::GetContentRegionAvail().x * 0.45f);
        int n = 0;
        for (const Phrase& p : kPhrases) {
            // (Which of them are labels isn't known here: every short one is tried as each kind.)
            if (std::strlen(p.english) > 90 || std::strchr(p.english, '{') || std::strchr(p.english, '%')) continue;
            bool box = false;
            int value = 0;
            ImGui::PushID(n++);
            menu_imgui::Checkbox(p.english, &box);
            check("box", menu_imgui::T(p.english));
            menu_imgui::SliderInt(p.english, &value, 0, 100);
            check("slider", menu_imgui::T(p.english));
            menu_imgui::Button(p.english);
            check("button", menu_imgui::T(p.english));
            const char* const choices[] = {p.english};
            menu_imgui::Combo("Shadow resolution", &value, choices, 1);
            check("list", menu_imgui::T(p.english));
            ImGui::PopID();
        }
        ImGui::PopItemWidth();
        // The table of keys (menu.cpp's columns): each control's name and the controller's button for it.
        const float room = ImGui::GetContentRegionAvail().x;
        const auto cell = [&](float share, const std::string& words, bool button) {
            const float inside = room * share - ImGui::GetStyle().CellPadding.x * 2 - (button ? menu_imgui::beside_words() : 0.0f);
            const std::string lines = menu_imgui::fitted(words, inside);
            if (const float wide = ImGui::CalcTextSize(lines.c_str()).x; wide > inside + 1.0f) too_wide("cell", words.c_str(), wide - inside);
        };
        using namespace qilin::platform;
        for (uint32_t c = 0; c < kPadInputCount; ++c) {
            if (c < kControlCount) cell(0.22f, menu_imgui::T(control_label(Control(c))), false);
            cell(0.26f, menu_imgui::T(pad_input_label(Control(c))), true);
        }
        for (const char* hold : {"Pressed", "Stays on", "Repeats", "While held"}) cell(0.2f, menu_imgui::T(hold), false);
        const std::vector<const char*> pages = {"Controls", "Display", "Game", "Comfort", "Extras", "How to play", "Find"};
        float tabs = 0;
        for (const char* tab : pages) tabs += ImGui::CalcTextSize(menu_imgui::T(tab)).x + 2 * menu_imgui::tab_padding(pages, room) + 1.0f + ImGui::GetStyle().ItemInnerSpacing.x;
        if (tabs > room) too_wide("tabs", menu_imgui::T("Controls"), tabs - room);
        if (list) {  // --list: what a list's box shows only the beginning of, for whoever words them
            const float shown = room * 0.45f - ImGui::GetFrameHeight() - ImGui::GetStyle().FramePadding.x * 2;
            for (const Phrase& p : kPhrases)
                if (const char* words = menu_imgui::T(p.english); std::strlen(p.english) < 60 && ImGui::CalcTextSize(words).x > shown)
                    std::printf("%4.0fx%-4.0f %3u%%  %4.0f of %4.0f  %s\n", double(width), double(height), percent, double(ImGui::CalcTextSize(words).x), double(shown), words);
        }
    }
    ImGui::EndChild();
    ImGui::End();
    ImGui::Render();
    for (ImTextureData* t : ImGui::GetPlatformIO().Textures) {  // (nothing is drawn: as if uploaded)
        if (t->Status == ImTextureStatus_WantDestroy) t->SetTexID(ImTextureID_Invalid), t->SetStatus(ImTextureStatus_Destroyed);
        else t->SetTexID(ImTextureID(1)), t->SetStatus(ImTextureStatus_OK);
    }
}

// A page of three settings, worked with keys: what each press does to them.
struct Page {
    int size = 47, shape = 1;
    bool shadows = true;
    bool folded = true;
    std::string put_back;

    void draw(ImGuiKey key = ImGuiKey_None) {
        namespace W = menu_imgui;
        ImGuiIO& io = ImGui::GetIO();
        for (const bool down : {true, false}) {
            if (key != ImGuiKey_None) io.AddKeyEvent(key, down);
            W::g_state.help.clear(), W::g_state.words.clear();
            W::g_state.pointed = W::g_state.is_changed = false;
            W::g_state.reset = nullptr;
            ImGui::NewFrame();
            ImGui::SetNextWindowSize(ImVec2(600, 400));
            ImGui::Begin("one page", nullptr, ImGuiWindowFlags_NoDecoration);
            W::SeparatorText("Picture");
            W::SliderInt("HUD size", &size, 0, 200, "%d%%");
            const char* const shapes[] = {"Off", "Red", "Blue"};
            W::Combo("Colour blindness aid", &shape, shapes, 3);
            folded = !W::Fold("Shadows", "display.shadow_*");
            if (!folded) W::Checkbox("Waver by candles and fires (as the original)", &shadows);
            ImGui::End();
            ImGui::Render();
            if (W::g_state.reset) put_back = W::g_state.reset;
        }
    }
};

#define CHECK(cond) \
    do { \
        if (!(cond)) std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond), ++failures; \
    } while (0)

// A question's first answer takes the first press of a key or of a controller's button, though a mouse opened it.
void test_first_press() {
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
    int kept = 0, gone = 0;
    const auto frames = [&](int count, bool ask = false) {
        for (; count; --count) {
            io.DeltaTime = 1.0f / 60;
            ImGui::NewFrame();
            ImGui::SetNextWindowPos(ImVec2(0, 0));
            ImGui::Begin("Asking", nullptr, ImGuiWindowFlags_NoDecoration);
            ImGui::Button("Beside");
            if (ask) menu_imgui::OpenPopup("Quit the game?");
            if (menu_imgui::BeginPopupModal("Quit the game?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
                if (ImGui::Button("Keep")) ++kept, ImGui::CloseCurrentPopup();
                ImGui::SetItemDefaultFocus();
                ImGui::SameLine();
                if (ImGui::Button("Go")) ++gone, ImGui::CloseCurrentPopup();
                menu_imgui::EndPopup();
            }
            ImGui::End();
            ImGui::Render();
            for (ImTextureData* t : ImGui::GetPlatformIO().Textures)
                if (t->Status != ImTextureStatus_OK && t->Status != ImTextureStatus_Destroyed)
                    t->SetTexID(t->Status == ImTextureStatus_WantDestroy ? ImTextureID_Invalid : ImTextureID(1)), t->SetStatus(t->Status == ImTextureStatus_WantDestroy ? ImTextureStatus_Destroyed : ImTextureStatus_OK);
        }
    };
    for (const ImGuiKey press : {ImGuiKey_Enter, ImGuiKey_GamepadFaceDown})
        for (const bool beside : {false, true}) {
            const auto click = [&](float x, float y) {
                io.AddMousePosEvent(x, y), frames(2);
                io.AddMouseButtonEvent(0, true), frames(2), io.AddMouseButtonEvent(0, false), frames(2);
            };
            click(12, 12);  // (a mouse at work: no highlight)
            kept = gone = 0;
            frames(1, true), frames(3);
            if (beside) click(3, 350);
            io.AddKeyEvent(press, true), frames(2), io.AddKeyEvent(press, false), frames(2);
            CHECK(kept == 1 && gone == 0);
        }
}

void worked_with_keys() {
    auto& g = menu_imgui::g_state;
    g.lang = Lang::English;
    ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_HasGamepad;
    const auto& defaults = qilin::platform::default_lines();
    g.defaults = &defaults;
    Page page;
    // As Find's "Go there": the section unfolded and its setting chosen.
    g.go_section = "Shadows", g.go_item = "Waver by candles and fires (as the original)";
    page.draw(), page.draw();
    CHECK(!page.folded && !g.focus_next && g.help == "Waver by candles and fires (as the original)" && g.value == "On");
    g.go_section = "Picture", g.go_item = "HUD size";
    page.draw(), page.draw();
    CHECK(g.help == "HUD size" && g.value == "47%");
    // Right goes to the next round number, left back past it; the choice stays where it is.
    page.draw(ImGuiKey_RightArrow);
    CHECK(page.size == 50 && g.help == "HUD size");
    page.draw(ImGuiKey_GamepadDpadLeft);
    CHECK(page.size == 45 && g.help == "HUD size");
    // Delete, or a controller's Y, for one that is changed; nothing for one that isn't.
    page.draw(ImGuiKey_Delete);
    CHECK(page.put_back.empty() && !g.is_changed);
    g.changed = {"display.hud_size", "display.shadow_waver", "display.shadow_limit"};
    page.draw(ImGuiKey_GamepadFaceUp);
    CHECK(page.put_back == "HUD size" && g.is_changed && g.default_value == "100%");
    CHECK(menu_imgui::changed_among("display.shadow_*") == 2 && menu_imgui::changed_among("display.hud_size,display.gamma") == 1 && !menu_imgui::changed_among("display.shadow"));
    page.draw(ImGuiKey_DownArrow);
    CHECK(g.help == "Colour blindness aid" && g.value == "Red");
    page.draw(ImGuiKey_RightArrow), page.draw(ImGuiKey_RightArrow);
    CHECK(page.shape == 2 && g.value == "Blue" && g.help == "Colour blindness aid");
    // Opened, a list begins at what is chosen, and its entries are said.
    page.draw(ImGuiKey_Enter), page.draw();
    CHECK(g.words == "Blue" && g.value == "Chosen");
    page.draw(ImGuiKey_UpArrow);
    CHECK(g.words == "Red" && page.shape == 2);
    page.draw(ImGuiKey_Escape), page.draw();
    // Find, on the same page: by a word, by another word for one, and by what is changed.
    const auto found = [&](const char* words, bool changed_only) {
        g.words_wanted = search_words(words), g.changed_only = changed_only, g.matches = 0;
        g.page = "Display";
        page.folded = true;
        page.draw();
        g.words_wanted.clear(), g.changed_only = false, g.section = nullptr;
        return g.matches / 2;  // (two frames)
    };
    CHECK(g.finding() == false && found("hud", false) == 1 && found("overscan", false) == 0 && found("daltonism", false) == 1);
    CHECK(found("shadows", false) == 1 && found("no such words", false) == 0 && found("", true) == 2 && found("hud", true) == 1);
    g.changed.clear();
    // A list folded away in a section: found by its name, the setting after it still under the section's; and "Go there" opens it.
    const auto listed = [&](const char* words) {
        g.words_wanted = search_words(words), g.matches = 0, g.section = g.in_section = nullptr;
        bool open = false, box = false;
        ImGui::NewFrame();
        ImGui::SetNextWindowSize(ImVec2(600, 400));
        ImGui::Begin("one page", nullptr, ImGuiWindowFlags_NoDecoration);
        menu_imgui::SeparatorText("Times and medals");
        open = menu_imgui::FoldedList("Best times");
        const char* const after = g.section;
        menu_imgui::Checkbox("Medal in reach in challenges", &box);
        ImGui::End();
        ImGui::Render();
        g.words_wanted.clear(), g.section_matches = false;
        return std::pair{open, after && std::string_view(after) == "Times and medals"};
    };
    CHECK(listed("best times") == std::pair(false, true) && g.matches >= 1);
    CHECK(listed("medal") == std::pair(false, true) && g.matches == 1);
    CHECK(!listed("").first);
    g.go_section = "Best times", g.go_item.clear();
    CHECK(listed("").first && !g.focus_next && listed("").first);
    // A question asked from the page found: its buttons are there, whatever word was looked for.
    int answers = 0;
    g.words_wanted = search_words("hud");
    for (int k = 0; k < 2; ++k) {
        ImGui::NewFrame();
        ImGui::Begin("one page", nullptr, ImGuiWindowFlags_NoDecoration);
        if (k == 0) menu_imgui::OpenPopup("Quit the game?");
        if (menu_imgui::BeginPopupModal("Quit the game?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
            answers += menu_imgui::wants("Keep playing");
            menu_imgui::Button("Keep playing");
            menu_imgui::EndPopup();
        }
        CHECK(g.finding() && !menu_imgui::wants("Keep playing"));
        ImGui::End();
        ImGui::Render();
    }
    CHECK(answers == 2);
    g.words_wanted.clear();
}

}  // namespace

int main(int argc, char** argv) {
    const bool list = argc > 1 && std::string_view(argv[1]) == "--list";
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = io.LogFilename = nullptr;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    for (const Lang lang : {Lang::English, Lang::German, Lang::French, Lang::Spanish, Lang::Italian}) {
        menu_imgui::g_state.lang = lang;
        frame(640, 480, 100, false);  // (each size's first frame: ImGui's window takes its size)
        frame(640, 480, 100, false);
        frame(640, 480, 200, false);
        frame(640, 480, 200, list);
        frame(1280, 720, 200, false);
        frame(1280, 720, 200, false);
    }
    worked_with_keys();
    test_first_press();
    {   // Why the game is paused, and what else is said meanwhile: neither takes the other away.
        FootNote note;
        note = "read-only";
        note.paused("Paused.");
        CHECK(note.shown() == "Paused.\nread-only");
        note = "hot";
        CHECK(note.shown() == "Paused.\nhot");
        note.clear();
        CHECK(note.shown() == "Paused.");
        note.clear_all(), note = "hot";
        CHECK(note.shown() == "hot");
    }
    ImFont* font = io.Fonts->Fonts[0];
    const auto drawable = [&](const Phrase& p) {
        for (const char* text : p.other)
            for (const char* c = text; *c; ++c) {
                const uint8_t byte = uint8_t(*c);
                const ImWchar letter = byte < 0x80 ? ImWchar(byte) : ImWchar((byte & 0x1F) << 6 | (uint8_t(*++c) & 0x3F));
                if (letter != '\n' && !font->IsGlyphInFont(letter)) {
                    std::fprintf(stderr, "the menu's font has no letter %04X: %s\n", unsigned(letter), text);
                    ++failures;
                }
            }
    };
    for (const Phrase& p : kPhrases) drawable(p);
    for (const Phrase& p : kKeyWords) drawable(p);
    // A device's name in Russian: with one of the system's fonts, where it has one, and none read for Latin's.
    SystemLetters letters;
    const int own = font->Sources.Size;
    letters.need(font, "Lautsprecher (H\xC3\xB6rer)");
    if (font->Sources.Size != own) std::fprintf(stderr, "a font was read for letters the menu's has\n"), ++failures;
    letters.need(font, "\xD0\x94\xD0\xB8\xD0\xBD\xD0\xB0\xD0\xBC\xD0\xB8\xD0\xBA\xD0\xB8");
    if (font->Sources.Size == own) std::printf("no font of the system's with Russian letters: not tried\n");
    else if (!font->IsGlyphInFont(0x0414)) std::fprintf(stderr, "a font of the system's was read, and Russian letters still lack\n"), ++failures;
    frame(640, 480, 100, false);
    for (ImTextureData* t : ImGui::GetPlatformIO().Textures) t->SetTexID(ImTextureID_Invalid), t->SetStatus(ImTextureStatus_Destroyed);
    ImGui::DestroyContext();
    if (failures) std::fprintf(stderr, "%d failed\n", failures);
    return failures ? 1 : 0;
}
