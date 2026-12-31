#include "audio_out.hpp"
#include "path.hpp"
#include "menu.hpp"

#include <array>
#include <SDL3/SDL.h>

#include <algorithm>
#include <bit>
#include <cctype>
#include <cfloat>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <optional>
#include <random>
#include <string_view>
#include <utility>

#include "device_lost.hpp"
#include "gfx.hpp"
#include "goals.hpp"
#include "imgui.h"
#include "imgui_impl_sdl3.h"
#include "imgui_impl_vulkan.h"
#include "input.hpp"
#include "medal_reach.hpp"
#include "menu_rest.hpp"
#include "menu_scale.hpp"
#include "menu_widgets.hpp"
#include "mute_button.hpp"
#include "phone.hpp"
#include "scene_clock.hpp"
#include "speech.hpp"
#include "window.hpp"

#ifndef QILIN_VERSION
#define QILIN_VERSION "?"
#endif

namespace qilin::ui {
// Every ImGui:: below is the menu's own layer over it, which translates the
// labels and finds settings (menu_widgets.hpp): pages are written in English.
namespace ImGui = menu_imgui;
using menu_imgui::T;

namespace {

// A key as the player's keyboard layout names it: the settings keep SDL's
// scancode names (the key's place on a US keyboard), which on AZERTY or
// QWERTZ name another key than the one written on it.
std::string key_label(const std::string& scancode_name) {
    const SDL_Scancode scancode = SDL_GetScancodeFromName(scancode_name.c_str());
    if (scancode == SDL_SCANCODE_UNKNOWN) return T(scancode_name.c_str());  // (the mouse's buttons)
    const char* name = SDL_GetKeyName(SDL_GetKeyFromScancode(scancode, SDL_KMOD_NONE, false));
    if (!name || !*name) return key_words(menu_imgui::g_state.lang, scancode_name);
    // Letters the menu's font doesn't have (a Russian or Greek layout's)
    // showed as "?", the same for every key: the US keyboard's name instead.
    ImFont* font = ImGui::GetIO().Fonts->Fonts.empty() ? nullptr : ImGui::GetIO().Fonts->Fonts[0];
    for (const char* p = name; font && *p;) {
        const Uint32 letter = SDL_StepUTF8(&p, nullptr);
        if (letter > 0xFFFF || !font->IsGlyphInFont(ImWchar(letter))) return key_words(menu_imgui::g_state.lang, scancode_name);
    }
    // ImGui takes "##" for the start of what isn't shown: a German keyboard's
    // # key, with the button's own "##" after it, was a button with no name.
    if (std::string_view(name).ends_with('#')) return std::string(name) + " ";
    return key_words(menu_imgui::g_state.lang, name);
}

// The game's words in the letters the menu's font has.
std::string plain_letters(const std::string& words) {
    std::string out;
    for (const char* p = words.c_str(); *p;) {
        const char* from = p;
        switch (const Uint32 letter = SDL_StepUTF8(&p, nullptr)) {
            case 0x2018: case 0x2019: out += '\''; break;
            case 0x201A: out += ','; break;
            case 0x201C: case 0x201D: case 0x201E: out += '"'; break;
            case 0x2013: case 0x2014: out += '-'; break;
            case 0x2026: out += "..."; break;
            case 0x0152: out += 'O', out += 'E'; break;
            case 0x0153: out += 'o', out += 'e'; break;
            default: if (letter <= 0xFF || letter == 0x2122) out.append(from, p); break;
        }
    }
    return out;
}

// The runtime's controllers, for the names below (the menu's, while there is one).
const platform::Input* g_pads = nullptr;

// What the first controller itself calls the button that is `input`, where
// that isn't what the Xbox's is called: "Cross", or "B" for the bottom one on Nintendo's.
const char* own_button_name(platform::Control input) {
    using namespace platform;
    // (Controller 1, not the first SDL lists: that can be a virtual one, or one put aside.)
    SDL_Gamepad* g = g_pads ? g_pads->first_pad() : nullptr;
    if (!g) return nullptr;
    const SDL_GamepadType type = SDL_GetGamepadType(g);
    const bool sony = type == SDL_GAMEPAD_TYPE_PS3 || type == SDL_GAMEPAD_TYPE_PS4 || type == SDL_GAMEPAD_TYPE_PS5;
    // (A Joy-Con by itself is held sideways: its shoulder buttons are SL and SR.)
    const bool half = type == SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT || type == SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT;
    const bool nintendo = half || type == SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO || type == SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR;
    const bool pair = type == SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR;
    const bool valve = steam_pad(g), cube = gamecube_pad(g);
    const uint32_t vendor = SDL_GetGamepadVendor(g), product = SDL_GetGamepadProduct(g);
    const bool elite = vendor == 0x045e && (product == 0x02e3 || product == 0x0b00 || product == 0x0b05), edge = vendor == 0x054c && product == 0x0df2;
    const auto face = [&](SDL_GamepadButton button, SDL_GamepadButtonLabel xbox) -> const char* {
        const SDL_GamepadButtonLabel label = SDL_GetGamepadButtonLabel(g, button);
        if (label == xbox) return nullptr;
        switch (label) {
            case SDL_GAMEPAD_BUTTON_LABEL_A: return "A";
            case SDL_GAMEPAD_BUTTON_LABEL_B: return "B";
            case SDL_GAMEPAD_BUTTON_LABEL_X: return "X";
            case SDL_GAMEPAD_BUTTON_LABEL_Y: return "Y";
            case SDL_GAMEPAD_BUTTON_LABEL_CROSS: return T("Cross");
            case SDL_GAMEPAD_BUTTON_LABEL_CIRCLE: return T("Circle");
            case SDL_GAMEPAD_BUTTON_LABEL_SQUARE: return T("Square");
            case SDL_GAMEPAD_BUTTON_LABEL_TRIANGLE: return T("Triangle");
            default: return nullptr;
        }
    };
    switch (uint32_t(input)) {
        case kCtlA: return face(SDL_GAMEPAD_BUTTON_SOUTH, SDL_GAMEPAD_BUTTON_LABEL_A);
        case kCtlB: return face(SDL_GAMEPAD_BUTTON_EAST, SDL_GAMEPAD_BUTTON_LABEL_B);
        case kCtlX: return face(SDL_GAMEPAD_BUTTON_WEST, SDL_GAMEPAD_BUTTON_LABEL_X);
        case kCtlY: return face(SDL_GAMEPAD_BUTTON_NORTH, SDL_GAMEPAD_BUTTON_LABEL_Y);
        case kCtlBlack: return sony || valve ? "R1" : half ? "SR" : nintendo ? "R" : cube ? "Z" : nullptr;
        case kCtlWhite: return sony || valve ? "L1" : half ? "SL" : nintendo ? "L" : nullptr;
        case kCtlLeftTrigger: return sony || valve ? "L2" : nintendo ? "ZL" : cube ? "L" : nullptr;
        case kCtlRightTrigger: return sony || valve ? "R2" : nintendo ? "ZR" : cube ? "R" : nullptr;
        case kCtlLeftThumb: return sony || valve ? "L3" : nullptr;
        case kCtlRightThumb: return sony || valve ? "R3" : nullptr;
        // (Which paddle is which: SDL_gamepad.h's comments on the buttons.)
        case kExtraPaddle1: return valve ? "R4" : elite ? "P1" : edge ? "RB" : pair ? "SR (R)" : nullptr;
        case kExtraPaddle2: return valve ? "L4" : elite ? "P3" : edge ? "LB" : pair ? "SL (L)" : nullptr;
        case kExtraPaddle3: return valve ? "R5" : elite ? "P2" : edge ? "Fn (R)" : pair ? "SL (R)" : nullptr;
        case kExtraPaddle4: return valve ? "L5" : elite ? "P4" : edge ? "Fn (L)" : pair ? "SR (L)" : nullptr;
        case kExtraMisc: return type == SDL_GAMEPAD_TYPE_PS5 ? T("Microphone") : nintendo ? T("Capture") : valve ? "..." : nullptr;
        case kCtlStart: return nintendo ? "+" : type == SDL_GAMEPAD_TYPE_XBOXONE || valve ? "Menu" : sony && type != SDL_GAMEPAD_TYPE_PS3 ? "Options" : nullptr;
        case kCtlBack:
            return nintendo                           ? "-"
                   : type == SDL_GAMEPAD_TYPE_XBOXONE ? "View"
                   : valve                            ? "View"
                   : type == SDL_GAMEPAD_TYPE_PS5     ? "Create"
                   : type == SDL_GAMEPAD_TYPE_PS4     ? "Share"
                   : type == SDL_GAMEPAD_TYPE_PS3     ? "Select"
                                                      : nullptr;
        default: return nullptr;
    }
}

// A controller's input in the menu's language, with the controller's own name for it.
std::string pad_label(platform::Control input) {
    std::string label = T(platform::pad_input_label(input));
    if (const char* own = own_button_name(input)) label += std::string(" (") + own + ")";
    return label;
}

// The one word for it where there's no room for two: the controller's own, or the Xbox's.
std::string pad_word(platform::Control input) {
    const char* own = own_button_name(input);
    return own ? own : T(platform::pad_input_label(input));
}

#if !defined(QILIN_IOS) && !defined(__ANDROID__)
// `folder` as an address the system's file manager opens.
std::string folder_url(const std::filesystem::path& folder) {
    std::error_code ec;
    const std::filesystem::path whole = std::filesystem::absolute(folder, ec);
    const std::u8string path = (ec ? folder : whole).generic_u8string();
    std::string url = path.starts_with(u8'/') ? "file://" : "file:///";
    for (const char8_t ch : path) {
        const uint8_t c = uint8_t(ch);
        if (std::isalnum(c) && c < 128) url += char(c);
        else if (std::string_view("/:._-~").contains(char(c))) url += char(c);
        else {
            char hex[4];
            std::snprintf(hex, sizeof hex, "%%%02X", unsigned(c));
            url += hex;
        }
    }
    return url;
}
#endif

VkFormat g_format = VK_FORMAT_UNDEFINED;  // the window's, which ImGui's pipeline is made for
ImGui_ImplVulkan_PipelineInfo pipeline_info() {
    ImGui_ImplVulkan_PipelineInfo info{};
    info.PipelineRenderingCreateInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
    info.PipelineRenderingCreateInfo.colorAttachmentCount = 1;
    info.PipelineRenderingCreateInfo.pColorAttachmentFormats = &g_format;
    return info;
}

// Everything to be drawn, a quarter turn clockwise: what was at the right is at the bottom.
void turn_quarter(ImDrawData& data) {
    const ImVec2 from = data.DisplayPos;
    const float height = data.DisplaySize.y;
    for (ImDrawList* list : data.CmdLists) {
        for (ImDrawVert& v : list->VtxBuffer) v.pos = ImVec2(from.x + height - (v.pos.y - from.y), from.y + (v.pos.x - from.x));
        for (ImDrawCmd& cmd : list->CmdBuffer) {
            const ImVec4 c = cmd.ClipRect;
            cmd.ClipRect = ImVec4(from.x + height - (c.w - from.y), from.y + (c.x - from.x), from.x + height - (c.y - from.y), from.y + (c.z - from.x));
        }
    }
    std::swap(data.DisplaySize.x, data.DisplaySize.y);
    std::swap(data.FramebufferScale.x, data.FramebufferScale.y);
}

void check_vk(VkResult r) {
    if (r == VK_SUCCESS) return;
    std::fprintf(stderr, "qilin: Vulkan error %d in the settings menu\n", int(r));
    gfx::overlay_failed(int(r));
}

#if defined(__ANDROID__)
constexpr const char* kHint = "Back (controller: {0} and {1} together): settings";
#elif defined(QILIN_IOS)
constexpr const char* kHint = "Menu on the screen, or three fingers at once (controller: {0} and {1} together): settings";
#else
constexpr const char* kHint = "F1 or Esc (controller: {0} and {1} together): settings";
#endif
constexpr const char* kUnknownPad = "{0} can't be used yet: its buttons aren't known. The Controls page of the settings says what to do.";

// A controller's input pressed while one is being set: a button, or a trigger
// or stick direction pushed most of the way (as PadMap names them), or -1.
int pad_input(const SDL_Event& e) {
    using namespace platform;
    if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
        switch (e.gbutton.button) {
            case SDL_GAMEPAD_BUTTON_SOUTH: return kCtlA;
            case SDL_GAMEPAD_BUTTON_EAST: return kCtlB;
            case SDL_GAMEPAD_BUTTON_WEST: return kCtlX;
            case SDL_GAMEPAD_BUTTON_NORTH: return kCtlY;
            case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: return kCtlBlack;
            case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: return kCtlWhite;
            case SDL_GAMEPAD_BUTTON_START: return kCtlStart;
            case SDL_GAMEPAD_BUTTON_BACK: return kCtlBack;
            case SDL_GAMEPAD_BUTTON_DPAD_UP: return kCtlUp;
            case SDL_GAMEPAD_BUTTON_DPAD_DOWN: return kCtlDown;
            case SDL_GAMEPAD_BUTTON_DPAD_LEFT: return kCtlLeft;
            case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: return kCtlRight;
            case SDL_GAMEPAD_BUTTON_LEFT_STICK: return kCtlLeftThumb;
            case SDL_GAMEPAD_BUTTON_RIGHT_STICK: return kCtlRightThumb;
            // The ones an Xbox controller has none for, as Input reads them.
            case SDL_GAMEPAD_BUTTON_RIGHT_PADDLE1: return int(kExtraPaddle1);
            case SDL_GAMEPAD_BUTTON_LEFT_PADDLE1: return int(kExtraPaddle2);
            case SDL_GAMEPAD_BUTTON_RIGHT_PADDLE2: return int(kExtraPaddle3);
            case SDL_GAMEPAD_BUTTON_LEFT_PADDLE2: return int(kExtraPaddle4);
            case SDL_GAMEPAD_BUTTON_TOUCHPAD: return int(kExtraTouchpad);
            case SDL_GAMEPAD_BUTTON_MISC1: return int(kExtraMisc);
            case SDL_GAMEPAD_BUTTON_MISC2: return int(kExtraMisc2);
            case SDL_GAMEPAD_BUTTON_MISC3: case SDL_GAMEPAD_BUTTON_MISC4: case SDL_GAMEPAD_BUTTON_MISC5: case SDL_GAMEPAD_BUTTON_MISC6:
                return Input::only_touched(SDL_GetGamepadFromID(e.gbutton.which), e.gbutton.button)
                           ? -1 : int(kExtraMisc3) + int(e.gbutton.button) - int(SDL_GAMEPAD_BUTTON_MISC3);
            default: return -1;
        }
    }
    if (e.type != SDL_EVENT_GAMEPAD_AXIS_MOTION) return -1;
    constexpr int kFar = 24000;
    // The input for the way it's pushed, or -1 short of most of the way.
    const auto way = [v = int(e.gaxis.value)](int positive, int negative) { return v >= kFar ? positive : v <= -kFar ? negative : -1; };
    switch (e.gaxis.axis) {  // SDL's stick y runs positive down
        case SDL_GAMEPAD_AXIS_LEFTX: return way(kCtlLeftStickRight, kCtlLeftStickLeft);
        case SDL_GAMEPAD_AXIS_LEFTY: return way(kCtlLeftStickDown, kCtlLeftStickUp);
        case SDL_GAMEPAD_AXIS_RIGHTX: return way(kCtlRightStickRight, kCtlRightStickLeft);
        case SDL_GAMEPAD_AXIS_RIGHTY: return way(kCtlRightStickDown, kCtlRightStickUp);
        case SDL_GAMEPAD_AXIS_LEFT_TRIGGER: return way(kCtlLeftTrigger, -1);
        case SDL_GAMEPAD_AXIS_RIGHT_TRIGGER: return way(kCtlRightTrigger, -1);
        default: return -1;
    }
}

struct Language {
    uint32_t value;
    const char* name;
};
constexpr Language kLanguages[] = {{1, "English"}, {3, "Deutsch"}, {4, "Fran\xc3\xa7" "ais"}, {5, "Espa\xc3\xb1ol"}, {6, "Italiano"},
                                   {2, "Japanese"}, {7, "Korean"}, {8, "Chinese"}};

// True where the window kept the text smaller than was asked for.
bool apply_menu_style(SDL_Window* window, uint32_t percent, bool contrast) {
#if defined(__ANDROID__)
    // Android's own text size, which the player has set for every app (GameActivity.java).
    static const float system = [] {
        const char* v = std::getenv("QILIN_TEXT_SCALE");
        return std::clamp(v ? std::strtof(v, nullptr) : 1.0f, 0.85f, 2.0f);
    }();
    percent = uint32_t(float(percent) * system);
#endif
    int width = 0, height = 0;
    if (!SDL_GetWindowSize(window, &width, &height) || width <= 0 || height <= 0) return false;
    // The display's own scale, less what the window's units already have of it (macOS, Wayland).
    const float density = SDL_GetWindowPixelDensity(window), display = SDL_GetWindowDisplayScale(window);
    const float scale = menu_scale(float(width), float(height), density > 0 && display > 0 ? display / density : 1.0f, percent);
    auto& current = ImGui::GetStyle();
    static bool contrast_now = false;
    const bool held = percent > 100 && scale >= std::max(float(width) / 490.0f, 0.75f) - 0.001f;
    if (current.FontScaleMain == scale && contrast_now == contrast) return held;
    contrast_now = contrast;
    ImGuiStyle style;
    ImGui::StyleColorsDark(&style);
    // The explanations beside the settings: ImGui's grey for them was hard to
    // read over a bright picture showing through.
    style.Colors[ImGuiCol_TextDisabled] = ImVec4(0.72f, 0.72f, 0.72f, 1.0f);
    if (contrast) {
        // White on black, marks and the chosen one's outline in yellow, and an
        // edge round everything that can be worked.
        const ImVec4 white(1, 1, 1, 1), black(0, 0, 0, 1), yellow(1, 0.9f, 0, 1), dark(0.25f, 0.22f, 0, 1), grey(0.16f, 0.16f, 0.16f, 1);
        style.Colors[ImGuiCol_Text] = style.Colors[ImGuiCol_TextDisabled] = style.Colors[ImGuiCol_Border] = white;
        style.Colors[ImGuiCol_Separator] = white;
        for (const int c : {ImGuiCol_WindowBg, ImGuiCol_ChildBg, ImGuiCol_PopupBg, ImGuiCol_FrameBg, ImGuiCol_Button, ImGuiCol_Tab,
                            ImGuiCol_ScrollbarBg, ImGuiCol_TableRowBg}) style.Colors[c] = black;
        for (const int c : {ImGuiCol_TableRowBgAlt, ImGuiCol_TableHeaderBg}) style.Colors[c] = grey;
        for (const int c : {ImGuiCol_FrameBgHovered, ImGuiCol_FrameBgActive, ImGuiCol_ButtonHovered, ImGuiCol_ButtonActive, ImGuiCol_Header,
                            ImGuiCol_HeaderHovered, ImGuiCol_HeaderActive, ImGuiCol_TabHovered, ImGuiCol_TabSelected}) style.Colors[c] = dark;
        for (const int c : {ImGuiCol_CheckMark, ImGuiCol_SliderGrab, ImGuiCol_SliderGrabActive, ImGuiCol_NavCursor, ImGuiCol_ScrollbarGrab,
                            ImGuiCol_ScrollbarGrabHovered, ImGuiCol_ScrollbarGrabActive, ImGuiCol_TabSelectedOverline}) style.Colors[c] = yellow;
        style.FrameBorderSize = style.TabBorderSize = 1.0f;
    }
    style.ScaleAllSizes(scale);
    style.FontScaleMain = scale;
    current = style;
    return held;
}

// An explanation after a setting: beside it where it fits, else on a line of
// its own, wrapped (it was cut off at the window's side).
void aside(const char* english) {
    const char* text = T(english);
    const float right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
    if (ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x + ImGui::CalcTextSize(text).x <= right) ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TextWrapped("%s", text);
    ImGui::PopStyleColor();
}
// The same, always on its own line.
void remark(const char* text) {
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TextWrapped("%s", T(text));
    ImGui::PopStyleColor();
}

// On the last item's line, where `width` more fits there.
void same_line_if_fits(float width) {
    const float right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
    if (ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x + width <= right) ImGui::SameLine();
}
float small_button_width(const char* text) { return ImGui::CalcTextSize(T(text)).x + ImGui::GetStyle().FramePadding.x * 2; }

float radio_width(const char* text) {  // a checkbox's too
    return ImGui::GetFrameHeight() + ImGui::GetStyle().ItemInnerSpacing.x + ImGui::CalcTextSize(T(text)).x;
}

// A list of a setting's values, by what each is called (translated, where the
// menu has it): true as another is chosen. `other`: what's shown for a value
// that isn't among them (the file can have any).
template <class V>
bool pick(const char* label, V* value, const std::vector<std::pair<V, std::string>>& choices, const std::string& other) {
    std::vector<const char*> names;
    int now = -1;
    for (const auto& [v, name] : choices) {
        if (v == *value) now = int(names.size());
        names.push_back(name.c_str());
    }
    if (!ImGui::Combo(label, &now, names.data(), int(names.size()), other.c_str())) return false;
    *value = choices[size_t(now)].first;
    return true;
}

}  // namespace

Menu::Menu(platform::Window& window, gfx::Renderer& renderer, platform::Settings& settings, std::filesystem::path folder,
           std::function<void(const platform::Settings&)> apply, platform::Input* input)
    : window_(window), renderer_(renderer), s_(settings), folder_(std::move(folder)), apply_(std::move(apply)) {
    input_ = input;
    g_pads = input;
    channels_at_start_ = s_.channels, mods_at_start_ = s_.mods;
    menu_imgui::g_state.lang = menu_lang(s_.menu_language, s_.language);
    if (input_) input_->configure(s_);
    // The player's own mappings, for controllers SDL doesn't know.
    if (input_) input_->add_mappings(folder_ / "gamecontrollerdb.txt");
    window_full_ = window_.fullscreen();
    tell_rate();
    gfx::Overlay o;
    if (!renderer_.overlay(o)) return;
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;  // no layout file: the settings are ghoulies.ini
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    apply_menu_style(window_.sdl(), s_.menu_text_size, s_.menu_contrast);
    if (!ImGui_ImplSDL3_InitForVulkan(window_.sdl())) return;
    sdl_backend_ = true;
    // Every controller works the menu, not only the first one SDL lists
    // (which can be a virtual pad, or a wheel's base).
    ImGui_ImplSDL3_SetGamepadMode(ImGui_ImplSDL3_GamepadMode_AutoAll);
    if (!start_drawing(o)) return;
    ok_ = true;
    // (Longer with only the keyboard, whose keys are still wanted when the title comes.)
    // Only at the first start, and as long as a controller is there that can't be used.
    if (std::exchange(s_.first_start, false) || !unknown_pad().empty())
        hint_until_ = SDL_GetTicks() + reading_ms(input_ && !input_->first_pad() ? 20000 : 10000);
    // (A phone has no F2: its screen reader can't look into the game, so
    // someone who plays with it is told where reading aloud is switched on.)
#if defined(QILIN_IOS) || defined(__ANDROID__)
    if (!s_.read_menu && platform::screen_reader_runs()) speak(T("The Comfort page of this program's menu can read it and the game's messages aloud."), false);
#endif
    if (s_.read_menu) speak(start_hint(), false);
#if !defined(QILIN_IOS) && !defined(__ANDROID__)
    else if (platform::screen_reader_runs()) speak(T("F2: this program's menu and the game's messages read aloud."), false);
#endif
    // What went wrong with the file at the start: it was only in the log,
    // which a start from the launcher doesn't show.
    if (s_.unread)
        banner(T("The settings file couldn't be read: the defaults are used, and changes last until the game closes."));
    else if (s_.restored)
        banner(T("The settings file was damaged (the power went, or the disk was full?): the settings of the last good start are used."));
    else if (s_.lines_refused)
        banner(fill(T("{0} lines of ghoulies.ini couldn't be read and are at their defaults. The file as it was: ghoulies.ini.bak"),
                    {std::to_string(s_.lines_refused)}));
    else if (o.software)  // (a driver that isn't there: only the log said why the game crawls)
        banner(T("The processor draws the game, which is slow: no graphics card's driver was found. The log says what there is."));
}

bool Menu::start_drawing(const gfx::Overlay& o) {
    g_format = VkFormat(o.format);
    ImGui_ImplVulkan_InitInfo info{};
    info.ApiVersion = VK_API_VERSION_1_3;
    info.Instance = static_cast<VkInstance>(o.instance);
    info.PhysicalDevice = static_cast<VkPhysicalDevice>(o.physical_device);
    info.Device = static_cast<VkDevice>(o.device);
    info.QueueFamily = o.queue_family;
    info.Queue = static_cast<VkQueue>(o.queue);
    info.PipelineCache = static_cast<VkPipelineCache>(o.pipeline_cache);  // (the game's own, on disk: the menu's shaders are compiled once)
    info.DescriptorPoolSize = IMGUI_IMPL_VULKAN_MINIMUM_SAMPLED_IMAGE_POOL_SIZE;
    info.MinImageCount = std::max<uint32_t>(2, o.min_images);
    info.ImageCount = std::max(info.MinImageCount, o.images);
    info.UseDynamicRendering = true;
    info.PipelineInfoMain = pipeline_info();
    info.CheckVkResultFn = check_vk;
    vulkan_backend_ = ImGui_ImplVulkan_Init(&info);
    return vulkan_backend_;
}

// ImGui's textures are made again from its own copy of their texels: its
// backend marks them as wanted as it lets them go.
void Menu::let_go() {
    if (!ok_ || gone_) return;
    renderer_.set_overlay({});
    renderer_.finish_overlay();
    drawing_ = textures_waiting_ = false;
    if (vulkan_backend_) ImGui_ImplVulkan_Shutdown();
    vulkan_backend_ = false;
    gone_ = true;
}
bool Menu::take_up() {
    gfx::Overlay o;
    if (!gone_ || !renderer_.overlay(o) || !start_drawing(o)) return false;
    gone_ = false;
    return true;
}
void Menu::card_back(bool another) {
    const char* const said = another ? T("The graphics card stopped or is gone: another one draws now, and the game goes on where it was.")
                                     : T("The graphics card stopped and was started again: the game goes on where it was. If it happens often, update its driver.");
    if (s_.pause_asleep && !open_) pause_for(said);
    else banner(said);
}

Menu::~Menu() {
    g_pads = nullptr;
    platform::stop_saying();
    renderer_.set_overlay({});
    if (vulkan_backend_) {
        gfx::Overlay o;
        if (renderer_.overlay(o)) vkDeviceWaitIdle(static_cast<VkDevice>(o.device));
        ImGui_ImplVulkan_Shutdown();
    }
    if (sdl_backend_) ImGui_ImplSDL3_Shutdown();
    if (ImGui::GetCurrentContext()) ImGui::DestroyContext();
}

void Menu::changed() {
    if (input_) input_->configure(s_);
    if (apply_) apply_(s_);
    tell_rate();
}

// The most frames a second there will be now, for a phone's screen: one of
// 120 Hz left at that for 30 or 60 frames only empties the battery. Never
// under 60, where each frame would wait longer for the screen.
void Menu::tell_rate() {
    using Rate = platform::Settings::FrameRate;
    uint32_t most = s_.frame_rate == Rate::Original ? 30 : s_.frame_rate == Rate::Sixty ? 60 : s_.frame_limit;
    if (s_.cool_when_hot && platform::phone_hot()) most = most ? std::min(most, 30u) : 30u;
    if (most) most = std::max(most, 60u);
    if (std::exchange(rate_told_, most) != most) platform::tell_phone(platform::PhoneMessage::FrameRate, int(most));
}

// What the phone says (phone.hpp).
void Menu::phone(int32_t what) {
    switch (platform::PhoneEvent(what)) {
        case platform::PhoneEvent::Pause: pause_for(T("Paused.")); break;
        case platform::PhoneEvent::Call:
#if defined(QILIN_IOS)
            if (s_.pause_phone) pause_for(T("Paused: a call, an alarm or another app took the sound."));  // (which, it doesn't say)
#else
            if (s_.pause_phone) pause_for(T("Paused: a call."));
#endif
            break;
        case platform::PhoneEvent::Headphones:
            if (s_.pause_phone) pause_for(T("Paused: the headphones were unplugged."));
            break;
        case platform::PhoneEvent::Surface: break;  // (the renderer's: take_new_surface)
        case platform::PhoneEvent::Hot:
            tell_rate();
            banner("The device is hot and may slow the game down. A lower render resolution or frame rate (Display page) keeps it cooler.");
            break;
        case platform::PhoneEvent::Cool: tell_rate(); break;
    }
}

bool Menu::handle(const SDL_Event& e) {
    if (!ok_) return false;
    if (stirs(e, page_ == kControlsPage)) used_at_ = SDL_GetTicks();
    if (e.type == platform::phone_event_type()) return phone(e.user.code), true;
    see_player(e);
#if defined(__ANDROID__)
    // The system's Back is Escape: without a controller or a keyboard
    // nothing else could open the menu.
    if ((e.type == SDL_EVENT_KEY_DOWN || e.type == SDL_EVENT_KEY_UP) && e.key.key == SDLK_AC_BACK) {
        SDL_Event escape = e;
        escape.key.key = SDLK_ESCAPE;
        escape.key.scancode = SDL_SCANCODE_ESCAPE;
        return handle(escape);
    }
#endif
    const bool lost_focus = e.type == SDL_EVENT_WINDOW_FOCUS_LOST || e.type == SDL_EVENT_WILL_ENTER_BACKGROUND ||
                            e.type == SDL_EVENT_DID_ENTER_BACKGROUND;
#if defined(QILIN_IOS)
    // Command and the full stop, iPadOS's own Escape: its smaller keyboards have no other.
    if (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat && e.key.scancode == SDL_SCANCODE_PERIOD && (e.key.mod & SDL_KMOD_GUI)) {
        SDL_Event escape = e;
        escape.key.key = SDLK_ESCAPE, escape.key.scancode = SDL_SCANCODE_ESCAPE, escape.key.mod = SDL_KMOD_NONE;
        const bool taken = handle(escape);
        escape.type = SDL_EVENT_KEY_UP, escape.key.down = false;
        return handle(escape) || taken;
    }
#endif
    if (lost_focus) let_touch_go();
    if (touch(e) || fingers(e)) return true;
    if (e.type == SDL_EVENT_JOYSTICK_BATTERY_UPDATED) battery_low(e);
    // One plugged in later that can't be used did nothing, and only the log said why (at the start, the hint does).
    if (e.type == SDL_EVENT_JOYSTICK_ADDED && !SDL_IsGamepad(e.jdevice.which) && SDL_GetTicks() >= hint_until_)
        if (const std::string name = unknown_pad(); !name.empty()) banner(fill(T(kUnknownPad), {name}));
    if (lost_focus) {
        shortcut().clear();
        preview_input_.clear();
    }
    const bool sync_backend = e.type == SDL_EVENT_MOUSE_BUTTON_UP || e.type == SDL_EVENT_WINDOW_MOUSE_ENTER ||
                              e.type == SDL_EVENT_WINDOW_MOUSE_LEAVE || e.type == SDL_EVENT_WINDOW_FOCUS_GAINED ||
                              e.type == SDL_EVENT_WINDOW_FOCUS_LOST;
    if (sync_backend) ImGui_ImplSDL3_ProcessEvent(&e);
    if (e.type == SDL_EVENT_WILL_ENTER_BACKGROUND || e.type == SDL_EVENT_DID_ENTER_BACKGROUND)
        ImGui::GetIO().AddFocusEvent(false);
    if (e.type == SDL_EVENT_GAMEPAD_REMOVED || e.type == SDL_EVENT_GAMEPAD_REMAPPED)
        shortcut().remove(e.gdevice.which);
    if (e.type == SDL_EVENT_WINDOW_FOCUS_GAINED) take_edited_file();
    // (Before the first picture there is nothing to pause, and the menu would stand on a black screen: tick asks then.)
    if (e.type == SDL_EVENT_WINDOW_FOCUS_LOST && s_.pause_unfocused && started_told_) pause_for(T("Paused: another window took the focus."));
    // (Input has let go of it already, as every event is its first.)
    if (e.type == SDL_EVENT_GAMEPAD_REMOVED && s_.pause_controller_lost && (!input_ || input_->was_playing(e.gdevice.which))) pause_for(T("Paused: a controller was disconnected."));

    bool pad_shortcut = false;
    const bool here = !input_ || input_->focused();  // (a controller's buttons come while another program is played with it too)
    if ((e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || e.type == SDL_EVENT_GAMEPAD_BUTTON_UP) &&
        (e.gbutton.button == SDL_GAMEPAD_BUTTON_BACK || e.gbutton.button == SDL_GAMEPAD_BUTTON_START)) {
        pad_shortcut = shortcut().button(e.gbutton.which, e.gbutton.button == SDL_GAMEPAD_BUTTON_START,
                                             e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN, open_,
                                             here && !peek_ && !preview_input_.waiting() && capture_ < 0 && capture_pad_ < 0, SDL_GetTicks());
    }
    if ((capture_ >= 0 || capture_pad_ >= 0) && lost_focus) {
        capture_ = capture_pad_ = -1;
        note_ = T("Binding cancelled: the window lost focus.");
    }
    const auto preview_event = preview_input_.update(e, peek_);
    if (preview_event.reveal) {
        peek_ = false;
        auto& io = ImGui::GetIO();
        io.ClearEventsQueue();
        io.ClearInputKeys();
        io.ClearInputMouse();
    }
    if (preview_event.consume) return true;
    // Setting a control's controller input: the next button pressed, or
    // trigger or stick direction pushed (Escape gives up). Taken here, before
    // the menu's own use of the controller, so it sees every press.
    if (capture_pad_ >= 0) {
        switch (e.type) {
            case SDL_EVENT_KEY_DOWN:
                if (!e.key.repeat && e.key.scancode == SDL_SCANCODE_ESCAPE) capture_pad_ = -1, note_ = T("Unchanged.");
                return true;
            case SDL_EVENT_KEY_UP:
            case SDL_EVENT_TEXT_INPUT:
            case SDL_EVENT_GAMEPAD_BUTTON_UP: return true;
            case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
            case SDL_EVENT_GAMEPAD_AXIS_MOTION:
                if (SDL_GetTicks() >= capture_until_) capture_pad_ = -1, note_ = T("Nothing was pressed: unchanged.");
                else if (const int input = pad_input(e); input >= 0 && pad_armed_) bind_pad(platform::Control(input));
                else if (pad_armed_ && e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN &&
                         !platform::Input::only_touched(SDL_GetGamepadFromID(e.gbutton.which), e.gbutton.button))  // the guide button and others the system keeps: said, not passed over
                    note_ = T("That button can't be used. Press another, or Esc to cancel.");
                return true;
            default: break;
        }
    }
    // Setting a control's key: the next key pressed (Escape gives up).
    if (capture_ >= 0 && e.type == SDL_EVENT_KEY_DOWN) {
        if (SDL_GetTicks() >= capture_until_) {
            capture_ = -1;
            note_ = T("Nothing was pressed: unchanged.");
            return true;
        }
        if (!e.key.repeat) {
            const char* name = SDL_GetScancodeName(e.key.scancode);
            if (e.key.scancode == SDL_SCANCODE_ESCAPE) {
                capture_ = -1, note_ = T("Unchanged.");
            } else if (name && *name && platform::key_reserved(name)) {
                // Said, rather than the press doing nothing at all: the wait goes on for another key.
                note_ = fill(T("{0} is kept for the program (F1: this menu, F3: frame times, F9: a capture, F11: full screen). "
                               "Press another key, or Esc to cancel."), {name});
            } else if (name && *name) {
                bind_key(name);
            } else {
                // A key SDL has no name for can't be written to the file or
                // read back: said, rather than the press doing nothing.
                note_ = T("That key can't be used (it has no name to keep it by). Press another key, or Esc to cancel.");
            }
        }
        return true;
    }
    // Or the next of the mouse's buttons (not a finger's touch, which the
    // system gives as the mouse's too: that works the menu).
    if (capture_ >= 0 && e.type == SDL_EVENT_MOUSE_BUTTON_DOWN && !platform::Input::on_the_screen(e.button.which)) {
        if (const char* name = platform::mouse_button_name(e.button.button)) bind_key(name);
        return true;
    }
    if (capture_ >= 0 && e.type == SDL_EVENT_MOUSE_WHEEL && !platform::Input::on_the_screen(e.wheel.which) && e.wheel.y != 0) {
        bind_key(platform::mouse_button_name((e.wheel.y > 0) != (e.wheel.direction == SDL_MOUSEWHEEL_FLIPPED) ? platform::kWheelUp : platform::kWheelDown));
        return true;
    }
    if (mute_pressed(e)) {
        s_.muted = !s_.muted;
        changed();
        platform::save_settings_later(folder_, s_);
        banner(s_.muted ? "Sound off" : "Sound on");
        return true;
    }
    switch (e.type) {
        case SDL_EVENT_KEY_DOWN:
            // The pages from the keyboard, as a browser's, and the search.
            if (open_ && (e.key.mod & SDL_KMOD_CTRL) && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup)) {
                if (e.key.key == SDLK_PAGEDOWN || e.key.key == SDLK_PAGEUP) {
                    want_page_ = page_beside(e.key.key == SDLK_PAGEDOWN ? 1 : -1);
                    return true;
                }
                if (!e.key.repeat && e.key.key == SDLK_F) {
                    want_page_ = kFindPage;
                    find_focus_ = true;
                    return true;
                }
            }
            // Give an active editor or popup the first chance to handle Escape.
            if (e.key.key == SDLK_ESCAPE && open_ &&
                (ImGui::GetIO().WantTextInput || ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup))) break;
            if (!e.key.repeat && (e.key.key == SDLK_F1 || e.key.key == SDLK_ESCAPE)) {
                toggle();
                return true;
            }
            if (!e.key.repeat && e.key.key == SDLK_F9) {  // a capture of the next frames, for a report
                capture_frames_ = true;
                return true;
            }
            // A picture of the frame shown, unless the player has a control on
            // the key (not reserved: it was free for one before).
            if (!e.key.repeat && e.key.key == SDLK_F10 && !platform::key_given(s_, "F10")) {
                screenshot_ = true;
                return true;
            }
            // This scene again, and photo mode, unless a control is on the key.
            if (play_tools && !open_ && !e.key.repeat && (e.key.key == SDLK_F6 || e.key.key == SDLK_F8) &&
                !platform::key_given(s_, e.key.key == SDLK_F6 ? "F6" : "F8")) {
                (e.key.key == SDLK_F6 ? again_key_ : photo_asked_) = true;
                return true;
            }
            // Reading aloud, where the system has a voice: a key by itself, as
            // the menu can't be read to find it there.
            if (!e.key.repeat && e.key.key == SDLK_F2 && platform::can_say() && !platform::key_given(s_, "F2")) {
                switch_reading();
                return true;
            }
            if (!e.key.repeat && e.key.key == SDLK_F3) {  // the frame rate counter, kept in the settings
                s_.performance_overlay = !s_.performance_overlay;
                platform::save_settings_later(folder_, s_);
                return true;
            }
            // F11 and Alt+Enter are the window's (full screen), the menu open
            // or not: taken as the menu's keys while it was up, they did
            // nothing there, though its Full screen box names them.
            if (!e.key.repeat && (e.key.key == SDLK_F11 || ((e.key.key == SDLK_RETURN || e.key.key == SDLK_KP_ENTER) && (e.key.mod & SDL_KMOD_ALT)))) return false;
            break;
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN: {
            // Back and Start together (alone they're the game's); with the
            // menu open, Start alone closes it too.
            if (pad_shortcut) {
                toggle();
                return true;
            }
            break;
        }
        default: break;
    }
    // (A key held since before the menu or a question came up only repeats: ImGui would take that for a new press, and
    // answer. It makes its own repeats of the keys it has seen pressed.)
    const bool repeated = e.type == SDL_EVENT_KEY_DOWN && e.key.repeat;
    if (!repeated && !sync_backend && (open_ || e.type == SDL_EVENT_GAMEPAD_ADDED || e.type == SDL_EVENT_GAMEPAD_REMOVED))
        ImGui_ImplSDL3_ProcessEvent(&e);
    if (!open_) return false;
    switch (e.type) {  // the game doesn't see input while the menu is up
        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_KEY_UP:
        case SDL_EVENT_TEXT_INPUT:
        case SDL_EVENT_MOUSE_MOTION:
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP:
        case SDL_EVENT_MOUSE_WHEEL:
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        case SDL_EVENT_GAMEPAD_BUTTON_UP:
        case SDL_EVENT_GAMEPAD_AXIS_MOTION: return true;
        default: return false;
    }
}

const char* Menu::key_row(uint32_t c) {
    if (c < platform::kControlCount) return platform::control_label(platform::Control(c));
    return c == platform::kControlCount ? "Walk (keyboard)" : "Fight the nearest ghoul (keyboard)";
}

void Menu::bind_key(const std::string& key) {
    // (The mouse's buttons are the game's and the menu's: none of them mutes.)
    const bool mute_key = capture_ == kMuteCapture;
    if (mute_key && SDL_GetScancodeFromName(key.c_str()) == SDL_SCANCODE_UNKNOWN) return;
    note_.clear();
    // In any case, as the keys are read ("a = space" written by
    // hand was left on A, and Space then pressed both).
    const auto same = [&](const std::string& k) {
        return std::ranges::equal(k, key, [](char x, char y) { return std::tolower(uint8_t(x)) == std::tolower(uint8_t(y)); });
    };
    for (uint32_t c = 0; c < kKeyRows; ++c)  // a key presses one control
        if (std::erase_if(key_list(c), same) && int(c) != capture_)
            note_ = fill(T("{0} moved here from {1}."),
                         {key_label(key), T(key_row(c))});
    if (mute_key) {
        s_.mute_key = key;
    } else {
        if (same(s_.mute_key)) s_.mute_key.clear(), note_ = fill(T("{0} moved here from {1}."), {key_label(key), T("Mute")});
        key_list(uint32_t(capture_)).push_back(key);
    }
    capture_ = -1;
    changed();
}

// The sound off and on in play, by the player's own key or button (with the
// menu up they are the menu's). The volume stays as it is set.
bool Menu::mute_pressed(const SDL_Event& e) const {
    if (open_ || capture_ >= 0 || capture_pad_ >= 0) return false;
    if (e.type == SDL_EVENT_KEY_DOWN)
        return !e.key.repeat && !s_.mute_key.empty() && e.key.scancode == SDL_GetScancodeFromName(s_.mute_key.c_str());
    if (e.type != SDL_EVENT_GAMEPAD_BUTTON_DOWN || (input_ && !input_->focused())) return false;
    const MuteButton* const b = mute_button(std::string_view(s_.mute_button));
    return b && int(b->button) == int(e.gbutton.button);
}

void Menu::mute_settings() {
    if (ImGui::Checkbox("Mute", &s_.muted)) changed();
#if !defined(QILIN_IOS) && !defined(__ANDROID__)
    ImGui::PushID(kMuteCapture);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(T("Mute with a key:"));
    ImGui::SameLine();
    if (capture_ == kMuteCapture) {
        ImGui::TextColored(ImVec4(1, 0.85f, 0.4f, 1), "Press a key (Esc: cancel)");
    } else {
        if (ImGui::Button(((s_.mute_key.empty() ? std::string(T("Choose")) : key_label(s_.mute_key)) + "##key").c_str()))
            capture_ = kMuteCapture, capture_pad_ = -1, capture_until_ = SDL_GetTicks() + reading_ms(5000), note_.clear();
        if (!s_.mute_key.empty()) {
            ImGui::SameLine();
            if (ImGui::Button("No key")) s_.mute_key.clear(), changed();
        }
    }
    ImGui::PopID();
#endif
    std::vector<std::pair<std::string, std::string>> buttons = {{"", "No button"}};
    for (const MuteButton& b : kMuteButtons) buttons.emplace_back(b.name, b.label);
    const MuteButton* const now = mute_button(std::string_view(s_.mute_button));
    if (pick("Mute with a controller button", &s_.mute_button, buttons, now ? now->label : "No button")) changed();
    if (now && (now->button == SDL_GAMEPAD_BUTTON_LEFT_STICK || now->button == SDL_GAMEPAD_BUTTON_RIGHT_STICK)) aside("(the game sees this button too)");
}

bool Menu::touch_wanted() const { return !open_ && touch_there(); }

bool Menu::touch_there() const {
#if defined(QILIN_IOS)
    using Shown = platform::Settings::TouchShown;
    if (!input_ || s_.touch_controls == Shown::Never) return false;
    return s_.touch_controls == Shown::Always || (!SDL_HasKeyboard() && !input_->first_pad());
#else
    return false;  // (Android's side of the app draws its own)
#endif
}

bool Menu::touch(const SDL_Event& e) {
    if (e.type != SDL_EVENT_FINGER_DOWN && e.type != SDL_EVENT_FINGER_MOTION && e.type != SDL_EVENT_FINGER_UP && e.type != SDL_EVENT_FINGER_CANCELED)
        return false;
    if (!touch_wanted() || SDL_GetTouchDeviceType(e.tfinger.touchID) != SDL_TOUCH_DEVICE_DIRECT) return false;
    int w = 0, h = 0;
    SDL_GetWindowSize(window_.sdl(), &w, &h);
    const float x = e.tfinger.x * float(w), y = e.tfinger.y * float(h);
    const uint64_t finger = e.tfinger.fingerID;
    bool menu = false;
    const bool ours = e.type == SDL_EVENT_FINGER_DOWN     ? touch_controls_.down(finger, x, y, &menu)
                      : e.type == SDL_EVENT_FINGER_MOTION ? touch_controls_.move(finger, x, y)
                                                          : touch_controls_.up(finger);
    if (ours) input_->touch(touch_controls_.inputs());
    if (menu) peek_ = false, toggle();
    return ours;
}

void Menu::let_touch_go() {
    if (touch_controls_.release_all() && input_) input_->touch({});
}

// Three fingers at once on a touch screen open the menu, or close it: an
// iPad without a controller or a keyboard had no way in. (A laptop's
// touchpad, whose fingers SDL gives too, isn't a screen.)
bool Menu::fingers(const SDL_Event& e) {
    const std::pair<uint64_t, uint64_t> finger{e.tfinger.touchID, e.tfinger.fingerID};
    switch (e.type) {
        case SDL_EVENT_FINGER_DOWN:
            if (SDL_GetTouchDeviceType(e.tfinger.touchID) != SDL_TOUCH_DEVICE_DIRECT) return false;
            if (std::ranges::find(fingers_, finger) == fingers_.end()) fingers_.push_back(finger);
            if (fingers_.size() != 3 || capture_ >= 0 || capture_pad_ >= 0) return false;
            peek_ = false;
            toggle();
            return true;
        case SDL_EVENT_FINGER_UP:
        case SDL_EVENT_FINGER_CANCELED: std::erase(fingers_, finger); return false;
        case SDL_EVENT_WINDOW_FOCUS_LOST:
        case SDL_EVENT_DID_ENTER_BACKGROUND: fingers_.clear(); return false;
        default: return false;
    }
}

// A controller's battery nearly empty: said once, while there is time to
// save or to plug it in, and again only after it has been charged.
void Menu::battery_low(const SDL_Event& e) {
    const uint32_t id = e.jbattery.which;
    if (e.jbattery.state != SDL_POWERSTATE_ON_BATTERY || e.jbattery.percent > 20) {
        std::erase(battery_said_, id);
        return;
    }
    if (e.jbattery.percent < 0 || e.jbattery.percent > 10 || std::ranges::find(battery_said_, id) != battery_said_.end()) return;
    if (input_ && !input_->uses(id)) return;
    battery_said_.push_back(id);
    const char* name = SDL_GetJoystickNameForID(id);
    banner(fill(T("{0}: the battery is low ({1}%)"), {name ? name : T("A controller"), std::to_string(e.jbattery.percent)}));
}

// What the player plays with now, from what comes while the game runs.
void Menu::see_player(const SDL_Event& e) {
    if (open_) return;
    // (Android's on-screen controls are a gamepad of SDL's too.)
    const auto pad = [&](SDL_JoystickID id) {
        if (!input_ || input_->uses(id)) played_with_ = input_ && input_->on_screen(id) ? PlayedWith::Touch : PlayedWith::Controller;
    };
    switch (e.type) {
        case SDL_EVENT_KEY_DOWN:
            if (e.key.scancode == SDL_SCANCODE_AC_BACK) break;  // Android's Back, which opens the menu: no keyboard
            if (const char* name = SDL_GetScancodeName(e.key.scancode); name && !platform::key_reserved(name)) played_with_ = PlayedWith::Keyboard;
            break;
        case SDL_EVENT_MOUSE_BUTTON_DOWN: played_with_ = platform::Input::on_the_screen(e.button.which) ? PlayedWith::Touch : PlayedWith::Keyboard; break;
        case SDL_EVENT_FINGER_DOWN: if (touch_wanted()) played_with_ = PlayedWith::Touch; break;
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN: pad(e.gbutton.which); break;
        case SDL_EVENT_GAMEPAD_AXIS_MOTION: if (std::abs(int(e.gaxis.value)) > 16000) pad(e.gaxis.which); break;
        default: break;
    }
}

PlayedWith Menu::played_with() const {
    return ui::played_with(played_with_, input_ && (input_->first_pad() || direct_count()), touch_there() || (input_ && input_->has_on_screen()));
}

ButtonFaces Menu::button_faces() {
    return ui::button_faces(s_, pad_map(), played_with(), pad_names(input_ ? input_->first_pad() : nullptr), menu_lang(s_.menu_language, s_.language));
}

platform::PadMap& Menu::pad_map() {
    if (input_)
        if (const auto own = s_.own_pads.find(input_->pad_kind(input_->first_port())); own != s_.own_pads.end()) return own->second;
    return s_.pad;
}

void Menu::bind_pad(platform::Control input) {
    const int c = capture_pad_;
    capture_pad_ = -1;
    pad_settling_ = true;
    note_.clear();
    // One input to a control: the one that had it takes this control's old one.
    platform::PadMap& pad = pad_map();
    for (uint32_t other = 0; other < platform::kControlCount; ++other) {
        if (int(other) == c || pad[other] != input) continue;
        pad[other] = pad[c];
        note_ = fill(T("{0} moved here from {1}, which has {2} now."),
                     {pad_label(input), T(platform::control_label(platform::Control(other))), pad_label(pad[other])});
    }
    pad[c] = input;
    changed();
}

// Any controller has a button held, or a stick or trigger pushed.
bool Menu::pad_held() const {
    int n = 0;
    SDL_JoystickID* ids = SDL_GetGamepads(&n);
    bool held = false;
    for (int i = 0; ids && i < n && !held; ++i) {
        SDL_Gamepad* g = SDL_GetGamepadFromID(ids[i]);
        if (!g) continue;
        for (int b = 0; b < SDL_GAMEPAD_BUTTON_COUNT && !held; ++b) held = SDL_GetGamepadButton(g, SDL_GamepadButton(b)) && !platform::Input::only_touched(g, b);  // (a thumb resting on a stick holds nothing)
        for (int a = 0; a < SDL_GAMEPAD_AXIS_COUNT && !held; ++a) held = std::abs(int(SDL_GetGamepadAxis(g, SDL_GamepadAxis(a)))) > 8000;
    }
    SDL_free(ids);
    for (const platform::PadInputs& pad : direct_)
        held = held || std::ranges::any_of(pad, [](int32_t v) { return v > 8000; });
    return held;
}

uint32_t Menu::direct_count() const { return uint32_t(std::ranges::count(direct_there_, true)); }

// A controller SDL doesn't list, read through Windows' XInput (seen in the
// field: Windows had it, SDL none for the whole run), plays the game through
// Input; the menu, which saw only SDL's events, couldn't be opened with Back
// and Start or worked with it. Here its inputs are looked at once a frame
// (each few milliseconds while the menu is up) for what SDL's events give.
void Menu::direct_pads() {
    if (!input_) return;
    using namespace platform;
    constexpr int32_t kDown = 16384, kFar = 24000;  // a button pressed; a stick or trigger pushed most of the way (pad_input)
    const bool focused = (SDL_GetWindowFlags(window_.sdl()) & SDL_WINDOW_INPUT_FOCUS) != 0;
    bool toggle_wanted = false;
    for (uint32_t port = 0; port < direct_.size(); ++port) {
        PadInputs now{};
        const bool there = std::exchange(direct_there_[port], input_->direct_pad(port, &now));
        // (Not where SDL has taken the controllers over: it's still there.)
        if (there && !direct_there_[port] && !SDL_HasGamepad() && s_.pause_controller_lost && (port == 0 || !input_->one_plays()))
            pause_for(T("Paused: a controller was disconnected."));
        if (!direct_there_[port] || !focused) now = PadInputs{};  // (without the focus, as let go)
        const PadInputs was = std::exchange(direct_[port], now);
        const uint32_t id = Input::direct_id(port);
        if (!direct_there_[port]) {
            shortcut().remove(id);
            continue;
        }
        const bool allowed = !peek_ && !preview_input_.waiting() && capture_ < 0 && capture_pad_ < 0;
        for (const Control c : {kCtlBack, kCtlStart}) {  // Back first: both in one look are the pair
            const bool down = now[c] >= kDown;
            if (down != (was[c] >= kDown) && shortcut().button(id, c == kCtlStart, down, open_, allowed, SDL_GetTicks())) toggle_wanted = true;
        }
        bool pressed = false;
        for (uint32_t k = 0; k < kControlCount && !pressed; ++k) pressed = now[k] >= kFar && was[k] < kFar;
        if (pressed && !open_) played_with_ = PlayedWith::Controller;
        if (peek_ && pressed) {  // any button comes back from looking at the picture, and isn't also the menu's
            peek_ = false;
            pad_settling_ = true;
            auto& io = ImGui::GetIO();
            io.ClearEventsQueue();
            io.ClearInputKeys();
            io.ClearInputMouse();
        } else if (capture_pad_ >= 0 && pad_armed_ && pressed) {
            for (uint32_t k = 0; k < kControlCount; ++k)
                if (now[k] >= kFar && was[k] < kFar) {
                    bind_pad(Control(k));
                    break;
                }
        }
    }
    if (toggle_wanted) toggle();
}

// The direct controllers' buttons and sticks to ImGui (the strongest of
// them, as SDL's backend merges its controllers), after its own frame.
void Menu::direct_nav() {
    if (!input_ || direct_count() == 0) return;
    using namespace platform;
    ImGuiIO& io = ImGui::GetIO();
    io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
    const auto strongest = [&](Control which, int32_t from) {
        float v = 0.0f;
        for (uint32_t port = 0; port < direct_.size(); ++port)
            if (direct_there_[port]) v = std::max(v, std::clamp(float(direct_[port][which] - from) / float(32767 - from), 0.0f, 1.0f));
        return v;
    };
    static constexpr std::pair<ImGuiKey, Control> kButtons[] = {
        {ImGuiKey_GamepadStart, kCtlStart},     {ImGuiKey_GamepadBack, kCtlBack},       {ImGuiKey_GamepadFaceLeft, kCtlX},
        {ImGuiKey_GamepadFaceRight, kCtlB},     {ImGuiKey_GamepadFaceUp, kCtlY},        {ImGuiKey_GamepadFaceDown, kCtlA},
        {ImGuiKey_GamepadDpadLeft, kCtlLeft},   {ImGuiKey_GamepadDpadRight, kCtlRight}, {ImGuiKey_GamepadDpadUp, kCtlUp},
        {ImGuiKey_GamepadDpadDown, kCtlDown},   {ImGuiKey_GamepadL1, kCtlWhite},        {ImGuiKey_GamepadR1, kCtlBlack},
        {ImGuiKey_GamepadL3, kCtlLeftThumb},    {ImGuiKey_GamepadR3, kCtlRightThumb}};
    for (const auto& [key, control] : kButtons) io.AddKeyEvent(key, strongest(control, 0) >= 0.5f);
    // Triggers from rest, the sticks past SDL's suggested dead zone (8000), as the backend reads SDL's.
    static constexpr std::pair<ImGuiKey, Control> kTriggers[] = {{ImGuiKey_GamepadL2, kCtlLeftTrigger}, {ImGuiKey_GamepadR2, kCtlRightTrigger}};
    static constexpr std::pair<ImGuiKey, Control> kSticks[] = {
        {ImGuiKey_GamepadLStickLeft, kCtlLeftStickLeft},   {ImGuiKey_GamepadLStickRight, kCtlLeftStickRight},
        {ImGuiKey_GamepadLStickUp, kCtlLeftStickUp},       {ImGuiKey_GamepadLStickDown, kCtlLeftStickDown},
        {ImGuiKey_GamepadRStickLeft, kCtlRightStickLeft}, {ImGuiKey_GamepadRStickRight, kCtlRightStickRight},
        {ImGuiKey_GamepadRStickUp, kCtlRightStickUp},     {ImGuiKey_GamepadRStickDown, kCtlRightStickDown}};
    for (const auto& [key, control] : kTriggers) {
        const float v = strongest(control, 0);
        io.AddKeyAnalogEvent(key, v > 0.1f, v);
    }
    for (const auto& [key, control] : kSticks) {
        const float v = strongest(control, 8000);
        io.AddKeyAnalogEvent(key, v > 0.1f, v);
    }
}

// ghoulies.ini as the player has changed it in an editor beside the game: it
// was kept aside as this menu closed, and what they'd written did nothing.
// With the menu open too ("Open the data folder", or a pause as the window was
// left), but for one with something changed in this visit: that is kept, and
// the file put aside.
void Menu::take_edited_file() {
    if (open_ && platform::settings_text(s_) != platform::settings_text(before_)) return;
    std::optional<platform::Settings> edited = platform::take_edited_settings(folder_, s_);
    if (!edited) return;
    edited->fullscreen = s_.fullscreen;  // (the window's, as it is now)
    s_ = std::move(*edited);
    if (open_) before_ = s_;
    changed();
    banner(s_.lines_refused ? fill(T("{0} lines of ghoulies.ini couldn't be read and are at their defaults. The file as it was: ghoulies.ini.bak"),
                                   {std::to_string(s_.lines_refused)})
                            : std::string(T("ghoulies.ini was changed: the game plays with its settings now.")));
}

void Menu::toggle() {
    if (open_) {
        close();
        return;
    }
    take_edited_file();
    open_ = true;
    let_touch_go();
    focus_next_ = true;  // (see draw: the window is focused at each visit's first frame)
    sound_devices_ = platform::AudioOut::playback_devices();  // as they are now, for the Game page
    backups_listed_ = mods_listed_ = false;
    saves_note_.clear();
    hint_until_ = 0;
    before_ = s_, before_full_ = window_.fullscreen();
    screens_ = window_.screens(&screen_), screens_seen_ = window_.screens_changed();
    used_at_ = SDL_GetTicks();
    for (uint32_t n = 1; n <= platform::kProfiles; ++n) {
        std::error_code ec;
        profile_there_[n - 1] = std::filesystem::exists(platform::profile_file(folder_, n), ec);
    }
    profile_asked_ = 0;
    // The game stands still under the menu: the screen may go dark, as it
    // may not while it plays (a paused game kept a laptop awake all night).
    window_.let_sleep(true);
    platform::tell_phone(platform::PhoneMessage::Menu, 1);
    said_page_ = -1, said_words_.clear(), said_value_.clear(), said_note_.clear(), said_quitting_ = false;
#if defined(_WIN32)
    // Said before the player spends time on the settings, not as the menu closes. (Elsewhere such a file can be replaced.)
    std::error_code ec;
    const auto may = std::filesystem::status(platform::settings_file(folder_), ec).permissions();
    if (!ec && may != std::filesystem::perms::unknown && (may & std::filesystem::perms::owner_write) == std::filesystem::perms::none)
        note_ = T("ghoulies.ini is marked read-only: what is changed here lasts until the game closes.");
#endif
    ImGui::GetIO().ClearEventsQueue();
    ImGui::GetIO().ClearInputKeys();
    ImGui::GetIO().ClearInputMouse();
}

// The menu opened for the player (pause_unfocused, pause_asleep, pause_controller_lost).
void Menu::pause_for(const char* why) {
    if (!ok_ || open_) return;
    toggle();
    note_.paused(why);
}

void Menu::computer_slept() {
    if (s_.pause_asleep) pause_for(T("Paused: the computer slept, or its screen went dark."));
}

void Menu::close() {
    // (Saved from the window as it was, a one-off --fullscreen became
    // fullscreen = on for every start after.)
    if (const bool full = window_.fullscreen(); full != window_full_ && !platform::Window::in_game_mode()) window_full_ = full, s_.fullscreen = full;
    platform::save_settings_later(folder_, s_);
    if (open_) ImGui::SetWindowFocus(nullptr);
    window_.let_sleep(false);
    if (open_) platform::tell_phone(platform::PhoneMessage::Menu, 0);
    if (open_ && s_.read_menu) speak(T("Back to the game."));
    open_ = peek_ = false;
    touch_scrolls_ = -1;
    preview_input_.clear();
    stop_waiting();
    pad_settling_ = false;
    note_.clear_all();
}

void Menu::keep() {
    if (open_ && !platform::save_settings(folder_, s_)) std::printf("qilin_run: the settings can't be saved to %s\n", qilin::utf8_path(folder_).c_str());
}

void Menu::tick() {
    if (platform::settings_save_failed()) settings_not_saved();
    if (!std::exchange(started_told_, true)) {
        platform::tell_phone(platform::PhoneMessage::Started);
        if (s_.pause_unfocused && input_ && !input_->focused()) pause_for(T("Paused: another window took the focus."));
    }
    // Full screen as last left with F11 or Alt+Enter, kept for the next
    // start (it was saved only when this menu was closed afterwards).
    if (bool full = false; window_.take_fullscreen_switch(&full) && full != s_.fullscreen) {
        s_.fullscreen = full;
        if (!open_) platform::save_settings_later(folder_, s_);
    }
    window_.keep_pointer(open_ && !peek_);
    window_.hold_mouse((s_.mouse_stick || mouse_turns_camera(s_) || mouse_works_menus(s_)) && !open_ && ok_ && (SDL_GetWindowFlags(window_.sdl()) & SDL_WINDOW_INPUT_FOCUS));
    menu_imgui::g_state.lang = menu_lang(s_.menu_language, s_.language);
    if (!ok_ || gone_) return;
    if (open_ && input_) input_->keep_rumbling();  // (Try it's end)
    // A screen plugged in or out, or the window dragged to another, with the
    // menu open: the list was the old one, and a choice from it another screen.
    if (open_ && screens_seen_ != window_.screens_changed()) screens_ = window_.screens(&screen_), screens_seen_ = window_.screens_changed();
    const uint64_t now = SDL_GetTicks();
    if ((capture_ >= 0 || capture_pad_ >= 0) && now >= capture_until_)
        capture_ = capture_pad_ = -1, note_ = T("Nothing was pressed: unchanged.");
    direct_pads();
    if (s_.menu_hold && !open_ && shortcut().back_held(now, 1000)) toggle();
    // (Three seconds at most: a stick or button that hangs kept every controller out of the menu.)
    if (!pad_settling_ || capture_pad_ >= 0) settling_from_ = now;
    if (pad_settling_ && capture_pad_ < 0 && (!pad_held() || now - settling_from_ >= 3000)) pad_settling_ = false;
    // A capture takes what's pressed after everything held as it began is
    // let go (as Barbie's): a stick still pushed from moving to the button
    // was taken at once, as that stick's direction.
    // (Or after a second and a half: one that hangs is never let go.)
    if (capture_pad_ < 0 || pad_armed_) unarmed_from_ = now;
    if (capture_pad_ >= 0 && !pad_armed_ && (!pad_held() || now - unarmed_from_ >= 1500)) pad_armed_ = true, capture_until_ = now + reading_ms(5000);
    const bool hint = !open_ && (now < hint_until_ || now < banner_until_);
    const bool counter = !open_ && s_.performance_overlay;
    const bool prompt = !open_ && skip_prompt_;
    const bool fast = !open_ && goes_fast_;
    const bool marks = !open_ && !sound_marks_.empty();
    const bool ghouls = !open_ && !ghoul_marks_.empty();
    const bool way = !open_ && (way_mark_ || book_mark_);
    std::string named;
    if (!open_ && s_.own_buttons)
        for (const NamedControl& n : named_)
            if (const std::string own = own_words(n.control); !own.empty()) named += (named.empty() ? "" : "\n") + n.words + (menu_imgui::g_state.lang == Lang::French ? "\xc2\xa0: " : ": ") + own;
    const bool photo = !open_ && photo_words_;
    const bool timed = !open_ && ((s_.room_rules && !rules_.empty()) || !clock_.empty() || medal_.kind != MedalInReach::kNone || !run_.played.empty());
    const bool touch = touch_wanted();
    if (!touch) let_touch_go();  // (a controller connected with a finger on them)
    if (!open_ && !hint && !counter && !prompt && !fast && !marks && !ghouls && !way && !photo && named.empty() && !timed && !touch) {
        if (drawing_) renderer_.set_overlay({}), drawing_ = false;
        return;
    }
    drawing_ = true;
    // ImGui's textures, uploaded by the last frame's overlay at its present
    // (on the render thread), stay as they are until that's done.
    if (std::exchange(textures_waiting_, false)) renderer_.finish_overlay();
    ImGui_ImplVulkan_NewFrame();
    menu_text_held_ = apply_menu_style(window_.sdl(), s_.menu_text_size, s_.menu_contrast);
    // The pointer is ImGui's to show while the menu is up; otherwise the
    // window hides it once the mouse rests (ImGui, drawing the hint or the
    // frame times, showed it again every frame).
    if (open_ && !peek_) ImGui::GetIO().ConfigFlags &= ~ImGuiConfigFlags_NoMouseCursorChange;
    else ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
    ImGui_ImplSDL3_NewFrame();
    direct_nav();
    // (While a controller's input is being set, and until it's let go, the
    // press isn't also the menu's: A would choose again, B go back.)
    if (!((SDL_GetWindowFlags(window_.sdl()) & SDL_WINDOW_INPUT_FOCUS)) || peek_ || preview_input_.waiting() ||
        capture_pad_ >= 0 || pad_settling_)
        ImGui::GetIO().BackendFlags &= ~ImGuiBackendFlags_HasGamepad;
    // Names the player's system gives, in whatever letters.
    if (open_ && !ImGui::GetIO().Fonts->Fonts.empty()) {
        ImFont* font = ImGui::GetIO().Fonts->Fonts[0];
        for (const auto* names : {&sound_devices_, &screens_})
            for (const std::string& name : *names) letters_.need(font, name);
        for (const std::string& name : {s_.sound_device, s_.backup_folder, qilin::utf8_path(folder_)}) letters_.need(font, name);
        for (const ModShown& mod : mods_) letters_.need(font, mod.name);
    }
    ImGui::NewFrame();
    // French's space before a colon (no line breaks at it): the font draws a "?" for it.
    for (ImFont* font : ImGui::GetIO().Fonts->Fonts) font->AddRemapCodepoint(0xA0, ' ');
#if defined(QILIN_IOS) || defined(__ANDROID__)
    // Clear of the screen's rounded corners, a phone's camera and the home indicator's strip:
    // everything here is placed in the main viewport's work area, which
    // keeps to the part of it inside the safe area (in the viewport's
    // coordinates).
    if (SDL_Rect safe{}; SDL_GetWindowSafeArea(window_.sdl(), &safe) && safe.w > 0 && safe.h > 0) {
        const float x = float(safe.x), y = float(safe.y), w = float(safe.w), h = float(safe.h);
        ImGuiViewport* vp = ImGui::GetMainViewport();
        const float x0 = std::max(vp->WorkPos.x, vp->Pos.x + x), y0 = std::max(vp->WorkPos.y, vp->Pos.y + y);
        const float x1 = std::min(vp->WorkPos.x + vp->WorkSize.x, vp->Pos.x + x + w);
        const float y1 = std::min(vp->WorkPos.y + vp->WorkSize.y, vp->Pos.y + y + h);
        if (x1 > x0 && y1 > y0) vp->WorkPos = ImVec2(x0, y0), vp->WorkSize = ImVec2(x1 - x0, y1 - y0);
    }
#endif
    if (touch) {  // under everything else
        const ImGuiViewport* vp = ImGui::GetMainViewport();
        touch_controls_.place(vp->WorkPos.x, vp->WorkPos.y, vp->WorkSize.x, vp->WorkSize.y, s_.touch_size, s_.touch_height);
        touch_controls_.draw(ImGui::GetBackgroundDrawList(), s_.touch_opacity, T("Menu"));
    }
    if (counter) draw_frame_times();
    if (ghouls) draw_ghoul_marks();
    if (way && book_mark_) draw_way_mark(*book_mark_, true);
    if (way && way_mark_) draw_way_mark(*way_mark_, false);
    clock_box_ = {};
    if (timed) place_clock();
    if (marks) draw_sound_marks();
    if (prompt) draw_skip_prompt();
    if (fast) draw_goes_fast();
    if (timed) draw_clock();
    if (!named.empty()) draw_named_controls(named);
    if (hint) draw_hint();
    else if (photo) draw_photo_words();
    else if (open_ && !peek_) draw_menu();
    ImGui::Render();
    // The frame's draw lists, copied: the overlay draws them at the present,
    // on the render thread (gfx::make_threaded), while this thread goes on to
    // the next frame. ImGui's textures are left out unless one has an upload
    // waiting; then the next frame waits for this one's present first.
    struct Snapshot {
        ImDrawData data;
        uint32_t turn = 0;  // given so far (a frame can be shown more than once)
        ~Snapshot() {
            for (ImDrawList* l : data.CmdLists) IM_DELETE(l);
        }
    };
    if (const ImDrawData* live = ImGui::GetDrawData()) {
        auto snap = std::make_shared<Snapshot>();
        snap->data = *live;
        snap->data.CmdLists.resize(0);
        for (ImDrawList* l : live->CmdLists) snap->data.CmdLists.push_back(l->CloneOutput());
        bool uploads = false;
        if (live->Textures)
            for (const ImTextureData* t : *live->Textures) uploads |= t->Status != ImTextureStatus_OK;
        if (!uploads) snap->data.Textures = nullptr;
        textures_waiting_ = uploads;
        renderer_.set_overlay([snap](const gfx::OverlayPass& pass) {
            // Another format, the window's surface made again on another
            // display: ImGui's pipeline was the old one's, which no driver
            // need draw with. (The renderer waited for the GPU as it made the
            // window's images, so the old pipeline is out of use.)
            if (VkFormat(pass.format) != g_format) {
                g_format = VkFormat(pass.format);
                const ImGui_ImplVulkan_PipelineInfo info = pipeline_info();
                ImGui_ImplVulkan_CreateMainPipeline(&info);
            }
            for (; snap->turn != pass.turn % 4; snap->turn = (snap->turn + 1) % 4) turn_quarter(snap->data);
            ImGui_ImplVulkan_RenderDrawData(&snap->data, static_cast<VkCommandBuffer>(pass.command_buffer));
        });
    }
    if (close_asked_) close_asked_ = false, close();
}

// A settings file that can't be written (a full disk, the file held by a
// sync client or a virus scanner): said on screen too, not only on the
// console a player starting from the launcher never sees.
void Menu::settings_not_saved() {
    const std::string where = qilin::utf8_path(platform::settings_file(folder_));
    std::printf("qilin_run: the settings can't be saved to %s\n", where.c_str());
    banner(fill(T("The settings couldn't be saved to {0}: they last until the game closes"), {where}));
}

void Menu::banner(std::string text, const std::string& also) {
    banner_ = translated_message(menu_imgui::g_state.lang, text);
    if (!also.empty()) banner_ += " " + translated_message(menu_imgui::g_state.lang, also);
    banner_until_ = SDL_GetTicks() + reading_ms(6000);
    if (!open_ && s_.read_menu) speak(banner_, false);  // (open: as its note)
    if (open_) note_ = banner_;  // (the banner itself is the game's: under the menu it ran out unseen)
}

bool Menu::banner_up() const { return SDL_GetTicks() < banner_until_; }
void Menu::turned_off(const char* setting) {
    banner(fill(T("{0} is off: the graphics card can't do it or has no memory left for it. A lower render resolution (the menu's Display page) needs less."), {T(setting)}));
}
void Menu::goal_reached(const char* name) { banner(fill(T("Goal reached: {0}"), {T(name)})); }
void Menu::goals_known(uint32_t count) { banner(fill(T("Goals reached already: {0}. The list is on the menu's Extras page."), {std::to_string(count)})); }

void Menu::screenshot_done(const std::string& file, bool written) {
    banner(fill(written ? T("Screenshot: {0}") : T("The screenshot couldn't be written to {0}."), {file}));
}

// The menu drawn again sixty times a second for as long as it was left open
// was a game's worth of work for a still picture. A button held (a list run
// through) has no events of its own, nor has a controller SDL doesn't list; everything
// else that changes comes with one.
uint32_t Menu::idle_ms() const {
    if (SDL_GetTicks() - used_at_ < 1500 || capture_ >= 0 || capture_pad_ >= 0 || pad_settling_ || close_asked_ || direct_count() || pad_held()) return 0;
    return window_.minimized() ? 500 : 100;
}

void Menu::picture_setting() {
    if (menu_imgui::g_state.shown && ImGui::IsItemActive()) see_through_ = true;
}

void Menu::frame_shown(double ms, std::vector<std::string> details) {
    frame_times_.add(ms);
    frame_details_ = std::move(details);
}

// F3: how fast and how evenly frames reach the screen, top left. The lows
// are the frame rates of the slowest 1% and 0.1% of frames over the last
// 20 s (as PunchOutWii--QilinRecomp's counter).
void Menu::draw_frame_times() {
    const FrameTimes::Summary s = frame_times_.summary();
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + 8.0f, vp->WorkPos.y + 8.0f), ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(0.55f);
    ImGui::Begin("##frame times", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                     ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoSavedSettings);
    if (s.frames == 0) {
        ImGui::TextUnformatted("frame times: waiting for frames");
    } else {
        ImGui::Text("%.1f fps  %.2f ms", s.fps, s.average_ms);
        ImGui::Text("1%% low %.1f  0.1%% low %.1f", s.low1_fps, s.low01_fps);
        ImGui::Text(T("worst %.1f ms"), s.worst_ms);
        std::array<float, 240> samples;
        const auto recent = frame_times_.recent(samples);
        ImGui::PlotLines("##ft", recent.data(), int(recent.size()), 0, nullptr, 0.0f, 50.0f,
                         ImVec2(ImGui::GetFontSize() * 15.0f, ImGui::GetFontSize() * 3.0f));
    }
    for (const std::string& line : frame_details_) ImGui::TextUnformatted(line.c_str());
    ImGui::End();
}

// A joystick SDL has no buttons for, while nothing else can be played with.
std::string Menu::unknown_pad() const {
    std::string found;
    if (!input_ || input_->first_pad() || direct_count()) return found;
    SDL_JoystickID* ids = SDL_GetJoysticks(nullptr);
    for (int i = 0; ids && ids[i] && found.empty(); ++i) {
        if (SDL_IsGamepad(ids[i])) continue;
        const char* name = SDL_GetJoystickNameForID(ids[i]);
        found = name && *name ? name : T("A controller");
    }
    SDL_free(ids);
    return found;
}

// What the start says at the bottom. With no controller the game's own words
// ("Press START") name buttons a keyboard doesn't have: which keys they are.
std::string Menu::start_hint() const {
#if !defined(QILIN_IOS) && !defined(__ANDROID__)
    using namespace platform;
    std::string walk;
    for (const Control c : {kCtlLeftStickUp, kCtlLeftStickLeft, kCtlLeftStickDown, kCtlLeftStickRight})
        if (!s_.keys[c].empty()) walk += (walk.empty() ? "" : " ") + key_label(s_.keys[c].front());
    if (input_ && !input_->first_pad() && !direct_count() && !walk.empty() && !s_.keys[kCtlStart].empty() && !s_.keys[kCtlA].empty()) {
        std::string words = fill(T("Without a controller: {0} is Start, {1} is A, {2} walk. F1 or Esc: settings"),
                                 {key_label(s_.keys[kCtlStart].front()), key_label(s_.keys[kCtlA].front()), walk});
        // (A laptop often has no number pad: its player walked into the first fight and couldn't hit.)
        if (!s_.mouse_stick && !plays_with_mouse(s_) && std::ranges::any_of(s_.keys[kCtlRightStickUp], [](const std::string& k) { return k.starts_with("Keypad "); }))
            words += "\n" + std::string(T("Fighting is on the number pad. Without one: \"Keys without a number pad\" on the settings' Controls page."));
        if (const std::string name = unknown_pad(); !name.empty()) words += "\n" + fill(T(kUnknownPad), {name});
        return words;
    }
#endif
    return fill(T(kHint), {pad_word(platform::kCtlBack), pad_word(platform::kCtlStart)});
}

void Menu::draw_hint() {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + 12, vp->WorkPos.y + vp->WorkSize.y - 12 - over_clock()), ImGuiCond_Always, ImVec2(0, 1));
    ImGui::SetNextWindowBgAlpha(0.6f);
    ImGui::Begin("##hint", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                     ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoSavedSettings);
    // (Wrapped: a message naming a file ran off a small window's side.)
    ImGui::PushTextWrapPos(std::max(vp->WorkSize.x - 24 - 2 * ImGui::GetStyle().WindowPadding.x, 1.0f));
    ImGui::TextUnformatted(SDL_GetTicks() < banner_until_ ? banner_.c_str() : start_hint().c_str());
    ImGui::PopTextWrapPos();
    ImGui::End();
}

// Photo mode's controls, at the bottom, where they are the least in the way of
// the picture (they are never in one that is taken).
void Menu::draw_photo_words() {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x * 0.5f, vp->WorkPos.y + vp->WorkSize.y - 12 - over_clock()), ImGuiCond_Always, ImVec2(0.5f, 1));
    ImGui::SetNextWindowBgAlpha(0.6f);
    ImGui::Begin("##photo", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                     ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoSavedSettings);
    // The controller's buttons with one connected or drawn on the screen, else the keys.
    const bool pad = (input_ && (input_->first_pad() || direct_count())) || played_with() == PlayedWith::Touch;
    const auto name = [&](platform::Control c) {
        if (pad && pad_map()[c] != platform::kControlCount) return pad_word(pad_map()[c]);
        return s_.keys[c].empty() ? std::string(T("None")) : key_label(s_.keys[c].front());
    };
    const auto stick = [&](const char* words, platform::Control up) {
        if (pad) return std::string(T(words));
        std::string keys;
        for (uint32_t k = 0; k < 4; ++k) keys += (k ? ", " : "") + name(platform::Control(up + k));
        return keys;
    };
    ImGui::PushTextWrapPos(std::clamp(vp->WorkSize.x - 24 - 2 * ImGui::GetStyle().WindowPadding.x, 1.0f, ImGui::GetFontSize() * 48));
    ImGui::TextUnformatted(fill(T("Photo mode. {0}: move the camera. {1}: turn it. {2} and {3}: down and up. {4} and {5}: farther and nearer."),
                                {stick("Left stick", platform::kCtlLeftStickUp), stick("Right stick", platform::kCtlRightStickUp), name(platform::kCtlLeftTrigger),
                                 name(platform::kCtlRightTrigger), name(platform::kCtlWhite), name(platform::kCtlBlack)}).c_str());
    ImGui::TextUnformatted(fill(T("{0}: a moment on; held, the scene goes on slowly."), {name(platform::kCtlRight)}).c_str());
    ImGui::TextUnformatted(fill(T("{0} takes the picture. {1}: the view as it was. {2}: without these words. {3}: back to the game."),
                                {name(platform::kCtlA), name(platform::kCtlY), name(platform::kCtlX), name(platform::kCtlB)}).c_str());
    ImGui::PopTextWrapPos();
    ImGui::End();
}

std::string Menu::rule_words(const RoomRule& rule) const {
    std::string number = std::to_string(rule.number);
    if (room_rule_timed(rule)) {
        const int32_t seconds = std::max(rule.number, 0);
        number = std::to_string(seconds / 60) + (seconds % 60 < 10 ? ":0" : ":") + std::to_string(seconds % 60);
    }
    return fill(T(room_rule_words(rule)), {number, T(ghoul_name(rule.ghoul))});
}

// What the room asks (room_rules), the scene's clock with the best time under it, or the medal in reach,
// and the run's times: where it goes and its words. Bottom left: the game's own numbers are along the
// top, and the gauge of what Cooper holds is bottom right.
void Menu::place_clock() {
    clock_lines_.assign({clock_, std::string()});
    if (medal_.kind != MedalInReach::kNone) {  // (in a challenge, which has no scene's clock)
        const char* const medal = T(kMedalNames[size_t(medal_.medal)]);
        clock_lines_[0] = medal_.kind == MedalInReach::kAt      ? fill(T("{0} at {1}"), {medal, medal_.at})
                          : medal_.kind == MedalInReach::kUntil ? fill(T("{0} until {1}"), {medal, medal_.at})
                          : medal_.kind == MedalInReach::kBest  ? std::string(medal)
                                                                : std::string(T("No medal in reach"));
        clock_lines_[1] = medal_.kind == MedalInReach::kAt && medal_.has >= 0 ? fill(T("Now: {0} ({1})"), {medal_.value, T(kMedalNames[size_t(medal_.has)])})
                                                                              : fill(T("Now: {0}"), {medal_.value});
    } else if (clock_part_) {
        clock_lines_[1] = T("(not from the start)");
    } else if (!clock_best_.empty()) {
        clock_lines_[1] = fill(T("Best: {0}"), {clock_best_});
    }
    if (!run_.played.empty()) {
        clock_lines_.push_back(fill(T("Run {0}"), {run_.played}) + (run_.behind.empty() ? "" : "  " + run_.behind));
        clock_lines_.push_back(fill(T("Real time {0}"), {run_.real}));
    }
    std::erase(clock_lines_, std::string());
    rule_lines_ = 0;
    if (s_.room_rules) {  // (a long one on a narrow window or in large letters goes on in the next line)
        const float room = ImGui::GetMainViewport()->WorkSize.x * 0.6f;
        for (const RoomRule& rule : rules_) {
            const std::string words = rule_words(rule);
            const char *at = words.c_str(), *const end = at + words.size();
            while (at < end) {
                const char* to = std::max(ImGui::GetFont()->CalcWordWrapPosition(ImGui::GetFontSize(), at, end, room), at + 1);
                clock_lines_.insert(clock_lines_.begin() + ptrdiff_t(rule_lines_++), std::string(at, to));
                for (at = to; at < end && *at == ' ';) ++at;
            }
        }
    }
    float wide = 0;
    for (const std::string& line : clock_lines_) wide = std::max(wide, ImGui::CalcTextSize(line.c_str()).x);
    const ImVec2 pad = ImGui::GetStyle().WindowPadding;
    const float high = 2 * pad.y + ImGui::GetTextLineHeightWithSpacing() * float(clock_lines_.size() - 1) + ImGui::GetTextLineHeight();
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    clock_box_ = {vp->WorkPos.x + 12, vp->WorkPos.y + vp->WorkSize.y - 12 - high, wide + 2 * pad.x, high};
}

// (Drawn, not a window of ImGui's: that has the size its words had a frame
// ago, so longer ones were cut for a frame, and the first weren't there.)
void Menu::draw_clock() {
    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    const ImVec2 at(clock_box_[0], clock_box_[1]), end(at.x + clock_box_[2], at.y + clock_box_[3]), pad = ImGui::GetStyle().WindowPadding;
    dl->AddRectFilled(at, end, ImGui::GetColorU32(ImGuiCol_WindowBg, 0.5f), ImGui::GetStyle().WindowRounding);
    for (size_t k = 0; k < clock_lines_.size(); ++k)
        dl->AddText(ImVec2(at.x + pad.x, at.y + pad.y + ImGui::GetTextLineHeightWithSpacing() * float(k)), ImGui::GetColorU32(k > rule_lines_ ? ImGuiCol_TextDisabled : ImGuiCol_Text),
                    clock_lines_[k].c_str());
}

// The storybook's skip prompt, bottom right: "Skip the story" beside the A
// button as the game's pages show it (a green button, a bat hanging on it),
// drawn rather than taken from the game's textures.
void Menu::draw_skip_prompt() {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    const float r = std::max(14.0f, vp->WorkSize.y * 0.032f);
    const ImVec2 c(vp->WorkPos.x + vp->WorkSize.x - r * 2.2f, vp->WorkPos.y + vp->WorkSize.y - r * 1.9f);
    // The button: a dark rim, the green, a highlight, and its A.
    dl->AddCircleFilled(c, r * 1.08f, IM_COL32(20, 50, 10, 230), 40);
    dl->AddCircleFilled(c, r, IM_COL32(70, 170, 40, 255), 40);
    dl->AddCircleFilled(ImVec2(c.x, c.y + r * 0.12f), r * 0.82f, IM_COL32(110, 205, 60, 255), 40);
    dl->AddCircleFilled(ImVec2(c.x - r * 0.32f, c.y - r * 0.38f), r * 0.3f, IM_COL32(235, 255, 210, 150), 24);
    ImFont* font = ImGui::GetFont();
    const float big = r * 1.25f;
    const ImVec2 a = font->CalcTextSizeA(big, FLT_MAX, 0.0f, "A");
    const ImVec2 at(c.x - a.x * 0.5f, c.y - a.y * 0.5f + r * 0.05f);
    for (int dx = -1; dx <= 1; ++dx)
        for (int dy = -1; dy <= 1; ++dy) dl->AddText(font, big, ImVec2(at.x + dx * 1.5f, at.y + dy * 1.5f), IM_COL32(20, 60, 10, 255), "A");
    dl->AddText(font, big, at, IM_COL32(255, 255, 255, 255), "A");
    // The bat, hanging on the top of the button: wings out, a body, ears.
    const ImU32 bat = IM_COL32(150, 45, 30, 255), dark = IM_COL32(60, 15, 10, 255);
    const ImVec2 b(c.x, c.y - r * 1.02f);
    for (int side : {-1, 1}) {
        const float s = float(side);
        const ImVec2 wing[] = {
            ImVec2(b.x + s * r * 0.12f, b.y - r * 0.18f), ImVec2(b.x + s * r * 0.55f, b.y - r * 0.42f), ImVec2(b.x + s * r * 0.95f, b.y - r * 0.2f),
            ImVec2(b.x + s * r * 0.72f, b.y - r * 0.02f), ImVec2(b.x + s * r * 0.52f, b.y - r * 0.14f), ImVec2(b.x + s * r * 0.36f, b.y + r * 0.02f),
            ImVec2(b.x + s * r * 0.12f, b.y + r * 0.04f)};
        dl->AddConvexPolyFilled(wing, 4, bat);
        dl->AddConvexPolyFilled(&wing[3], 4, bat);
        dl->AddTriangleFilled(wing[0], wing[3], wing[6], bat);
        dl->AddPolyline(wing, 7, dark, 1.5f, ImDrawFlags_Closed);
        const ImVec2 ear[] = {ImVec2(b.x + s * r * 0.05f, b.y - r * 0.3f), ImVec2(b.x + s * r * 0.2f, b.y - r * 0.5f), ImVec2(b.x + s * r * 0.2f, b.y - r * 0.24f)};
        dl->AddTriangleFilled(ear[0], ear[1], ear[2], bat);
    }
    dl->AddEllipseFilled(b, ImVec2(r * 0.2f, r * 0.3f), bat, 0.0f, 20);
    dl->AddEllipse(b, ImVec2(r * 0.2f, r * 0.3f), dark, 0.0f, 20, 1.5f);
    // The words, to its left, in the game's green on a shadow.
    // The A pressed may be a key, or another of the controller's buttons: named then.
    std::string words = T("Skip the story");
    if (!SDL_HasGamepad() && direct_count() == 0) {
        if (!s_.keys[platform::kCtlA].empty()) words += " (" + key_label(s_.keys[platform::kCtlA][0]) + ")";
    } else if (const platform::Control input = pad_map()[platform::kCtlA]; input != platform::kCtlA) {
        words += " (" + pad_label(input) + ")";
    } else if (const char* own = own_button_name(platform::kCtlA)) {  // (a PlayStation controller has no A)
        words += std::string(" (") + own + ")";
    }
    const char* text = words.c_str();
    const float size = r * 0.95f;
    const ImVec2 t = font->CalcTextSizeA(size, FLT_MAX, 0.0f, text);
    const ImVec2 tp(c.x - r * 1.5f - t.x, c.y - t.y * 0.5f);
    dl->AddRectFilled(ImVec2(tp.x - r * 0.4f, tp.y - r * 0.25f), ImVec2(c.x + r * 1.5f, tp.y + t.y + r * 0.25f), IM_COL32(0, 0, 0, 110), r * 0.4f);
    dl->AddText(font, size, ImVec2(tp.x + 2, tp.y + 2), IM_COL32(0, 0, 0, 200), text);
    dl->AddText(font, size, tp, IM_COL32(200, 235, 70, 255), text);
}

// A cutscene runs fast while Start is held: two arrowheads and a word, top right.
void Menu::draw_goes_fast() {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    const char* const words = T("Fast forward");
    const ImVec2 pad = ImGui::GetStyle().WindowPadding, t = ImGui::CalcTextSize(words);
    const float arrow = t.y * 0.55f, wide = 2 * arrow + t.y * 0.45f + t.x;
    const ImVec2 end(vp->WorkPos.x + vp->WorkSize.x - 12, vp->WorkPos.y + 12 + 2 * pad.y + t.y), at(end.x - wide - 2 * pad.x, vp->WorkPos.y + 12);
    dl->AddRectFilled(at, end, ImGui::GetColorU32(ImGuiCol_WindowBg, 0.5f), ImGui::GetStyle().WindowRounding);
    const ImU32 light = ImGui::GetColorU32(ImGuiCol_Text);
    for (int k = 0; k < 2; ++k) {
        const float x = at.x + pad.x + float(k) * arrow, y = at.y + pad.y + t.y * 0.15f;
        dl->AddTriangleFilled(ImVec2(x, y), ImVec2(x + arrow, y + t.y * 0.35f), ImVec2(x, y + t.y * 0.7f), light);
    }
    dl->AddText(ImVec2(end.x - pad.x - t.x, at.y + pad.y), light, words);
}

void Menu::sound_marks(std::vector<SoundMark> marks) {
    sound_marks_ = std::move(marks);
}

// Where the sounds out of view come from: an arrowhead for each at the
// screen's edge, pointing its way (straight up the screen is ahead, down is
// behind), bigger and brighter the louder it is, dark round light so it's
// seen on any picture.
void Menu::draw_sound_marks() {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    const float r = std::max(12.0f, vp->WorkSize.y * 0.028f);
    const ImVec2 middle(vp->WorkPos.x + vp->WorkSize.x * 0.5f, vp->WorkPos.y + vp->WorkSize.y * 0.5f);
    const float half_x = std::max(vp->WorkSize.x * 0.5f - r * 1.8f, 1.0f), half_y = std::max(vp->WorkSize.y * 0.5f - r * 1.8f, 1.0f);
    const float letters = std::max(ImGui::GetFontSize(), vp->WorkSize.y * 0.028f);  // (read at a glance: larger than the menu's smallest)
    std::vector<std::pair<std::string, ImVec4>> named;  // the names drawn, and where: x, y, width, height
    if (clock_box_[3] > 0) named.emplace_back(std::string(), ImVec4(clock_box_[0], clock_box_[1], clock_box_[2], clock_box_[3]));
    for (const SoundMark& m : sound_marks_) {
        const float angle = m.azimuth * 0.01745329252f, dx = std::sin(angle), dy = -std::cos(angle);
        const float reach = std::min(half_x / std::max(std::fabs(dx), 1e-4f), half_y / std::max(std::fabs(dy), 1e-4f));
        ImVec2 at(middle.x + dx * reach, middle.y + dy * reach);
        // (Over the clock in its corner, not under it.)
        if (clock_box_[3] > 0 && at.x - r * 1.4f < clock_box_[0] + clock_box_[2] && at.y + r * 1.4f > clock_box_[1]) at.y = clock_box_[1] - r * 1.4f;
        const float size = r * (0.6f + 0.6f * m.strength);
        const auto point = [&](float along, float across) {
            return ImVec2(at.x + (dx * along - dy * across) * size, at.y + (dy * along + dx * across) * size);
        };
        const int alpha = int(70.0f + 170.0f * m.strength);
        const ImVec2 tip = point(1.0f, 0.0f), left = point(-0.6f, -0.9f), right = point(-0.6f, 0.9f);
        dl->AddTriangleFilled(tip, left, right, IM_COL32(255, 235, 140, alpha));
        dl->AddTriangle(tip, left, right, IM_COL32(20, 15, 10, alpha), std::max(2.0f, size * 0.14f));
        if (!m.who || !*m.who) continue;
        // Its maker's name on the arrow's inner side, whole on the screen,
        // under one another where several come from one side.
        const std::string words = std::string(T(m.who)) + (m.foe ? "!" : "");
        const ImVec2 text = ImGui::GetFont()->CalcTextSizeA(letters, FLT_MAX, 0.0f, words.c_str());
        const float pad = text.y * 0.25f, wide = text.x + 2 * pad, high = text.y + 2 * pad;
        const ImVec2 inner = point(-1.0f, 0.0f);
        ImVec2 box(inner.x - (dx + 1.0f) * 0.5f * wide, inner.y - (dy + 1.0f) * 0.5f * high);
        box.x = std::clamp(box.x, vp->WorkPos.x, std::max(vp->WorkPos.x, vp->WorkPos.x + vp->WorkSize.x - wide));
        box.y = std::clamp(box.y, vp->WorkPos.y, std::max(vp->WorkPos.y, vp->WorkPos.y + vp->WorkSize.y - high));
        // (Beside the game's hearts, butler and counts, toward the middle, not over them.)
        for (const auto& [from, to, top, bottom] : hud_corners_) {
            const float begins = vp->Pos.x + from * vp->Size.x, ends = vp->Pos.x + to * vp->Size.x;
            if (!(to > from) || box.x >= ends || box.x + wide <= begins || box.y >= vp->Pos.y + bottom * vp->Size.y || box.y + high <= vp->Pos.y + top * vp->Size.y) continue;
            box.x = from + to < 1 ? ends + pad : begins - pad - wide;
        }
        bool said = false;
        for (size_t k = 0; k < named.size(); ++k) {
            const auto& [other, there] = named[k];
            if (!(box.x < there.x + there.z && there.x < box.x + wide && box.y < there.y + there.w && there.y < box.y + high)) continue;
            if (other == words) {  // (three zombies on one side are one name)
                said = true;
                break;
            }
            box.y = there.y + (dy > 0.5f || (k == 0 && clock_box_[3] > 0) ? -high : there.w);
        }
        if (said) continue;
        named.emplace_back(words, ImVec4(box.x, box.y, wide, high));
        dl->AddRectFilled(box, ImVec2(box.x + wide, box.y + high), IM_COL32(0, 0, 0, 190), pad);
        dl->AddText(ImGui::GetFont(), letters, ImVec2(box.x + pad, box.y + pad), m.foe ? IM_COL32(255, 220, 90, 255) : IM_COL32(255, 255, 255, 255), words.c_str());
    }
}

// An arrow over each ghoul's head, pointing down at it, light with a dark
// edge so it's seen on any picture; over the Grim Reaper a red one with a
// second above it, told from the others by its shape too. The health a ghoul
// has left (ghoul_health) is a bar between the two: how much is told by its
// length on a dark ground, not by a colour.
void Menu::draw_ghoul_marks() {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    const float r = std::max(9.0f, vp->Size.y * 0.02f), edge = std::max(2.0f, r * 0.2f);
    for (const GhoulMark& m : ghoul_marks_) {
        const bool bar = m.health >= 0;
        const float above = bar ? r * 0.75f + edge : 0, high = above + (m.arrow ? r * (m.reaper ? 2.9f : 1.7f) : 0);  // (a head at the picture's top: still whole)
        const float x = vp->Pos.x + vp->Size.x * m.x, bottom = std::max(vp->Pos.y + vp->Size.y * m.y, vp->Pos.y + high + edge), y = bottom - above;
        if (bar) {
            const float half = r * 2.2f, low = bottom - r * 0.2f, top = low - r * 0.55f;
            dl->AddRectFilled(ImVec2(x - half - edge, top - edge), ImVec2(x + half + edge, low + edge), IM_COL32(15, 10, 15, 220), edge);
            dl->AddRectFilled(ImVec2(x - half, top), ImVec2(x - half + std::max(2 * half * std::min(m.health, 1.0f), edge), low), IM_COL32(255, 190, 80, 245));
        }
        for (int k = 0; k < (!m.arrow ? 0 : m.reaper ? 2 : 1); ++k) {
            const float tip = y - r * 0.2f - float(k) * r * 1.2f;
            const ImVec2 a(x, tip), b(x - r, tip - r * 1.4f), c(x + r, tip - r * 1.4f);
            dl->AddTriangleFilled(a, b, c, m.reaper ? IM_COL32(255, 70, 50, 235) : IM_COL32(120, 255, 110, 235));
            dl->AddTriangle(a, b, c, IM_COL32(15, 10, 15, 255), edge);
        }
    }
}

// To what the scene waits for: a blue arrow over it, or, where it's out of
// the picture, at the window's edge pointing that way, on a disc. (The
// sounds' arrows are there too: this one is told from them by the disc.)
// To the scene's bonus book a yellow one, with an open book over it or on
// the disc, told from the blue one by that too.
void Menu::draw_way_mark(const WayMark& mark, bool book) {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    const float r = std::max(12.0f, vp->Size.y * 0.03f), edge = std::max(2.0f, r * 0.16f);
    const ImU32 colour = book ? IM_COL32(255, 205, 60, 245) : IM_COL32(70, 170, 255, 245);
    constexpr ImU32 kDark = IM_COL32(10, 14, 30, 255);
    // (The point first, then the two behind it.)
    const auto arrow = [&](ImVec2 tip, float dx, float dy, float size) {
        const ImVec2 back(tip.x - dx * size * 1.5f, tip.y - dy * size * 1.5f);
        const ImVec2 b(back.x - dy * size, back.y + dx * size), c(back.x + dy * size, back.y - dx * size);
        dl->AddTriangleFilled(tip, b, c, colour);
        dl->AddTriangle(tip, b, c, kDark, edge);
    };
    // (Two pages, higher at the outside, about `at`.)
    const auto pages = [&](ImVec2 at, float size) {
        for (const float side : {-1.0f, 1.0f}) {
            const ImVec2 page[] = {ImVec2(at.x, at.y - size * 0.45f), ImVec2(at.x + side * size, at.y - size * 0.75f),
                                   ImVec2(at.x + side * size, at.y + size * 0.4f), ImVec2(at.x, at.y + size * 0.7f)};
            dl->AddConvexPolyFilled(page, 4, IM_COL32(255, 245, 215, 250));
            dl->AddPolyline(page, 4, kDark, edge, ImDrawFlags_Closed);
        }
    };
    const ImVec2 middle(vp->Pos.x + vp->Size.x * 0.5f, vp->Pos.y + vp->Size.y * 0.5f);
    const float x = vp->Pos.x + vp->Size.x * mark.x, y = vp->Pos.y + vp->Size.y * mark.y;
    if (!mark.outside) {
        const float sway = r * 0.35f * std::sin(float(SDL_GetTicks() % 1000) * 0.0062832f);  // (it moves, as nothing else over the picture does)
        const float tip = std::max(y - r * 0.3f + (s_.steady_lights ? 0.0f : sway), vp->Pos.y + r * 2.6f);
        if (book) {
            pages(ImVec2(x, tip - r * 2.35f), r * 0.95f);
            return arrow(ImVec2(x, tip), 0, 1, r);
        }
        dl->AddLine(ImVec2(x, tip - r * 2.4f), ImVec2(x, tip - r), kDark, r * 0.8f + 2 * edge);
        dl->AddLine(ImVec2(x, tip - r * 2.4f + edge), ImVec2(x, tip - r), colour, r * 0.8f);
        return arrow(ImVec2(x, tip), 0, 1, r);
    }
    float dx = x - middle.x, dy = y - middle.y;
    const float length = std::max(std::hypot(dx, dy), 1.0f), wide = vp->Size.x * 0.5f - r * 2.6f, high = vp->Size.y * 0.5f - r * 2.6f;
    dx /= length, dy /= length;
    const float far = std::min(wide / std::max(std::abs(dx), 0.001f), high / std::max(std::abs(dy), 0.001f));
    const ImVec2 at(middle.x + dx * far, middle.y + dy * far);
    dl->AddCircleFilled(at, r * 1.7f, IM_COL32(10, 14, 30, 190));
    dl->AddCircle(at, r * 1.7f, colour, 0, edge);
    if (book) {  // (on the disc the book, and the arrow at its rim)
        arrow(ImVec2(at.x + dx * r * 2.5f, at.y + dy * r * 2.5f), dx, dy, r * 0.6f);
        return pages(at, r * 0.95f);
    }
    arrow(ImVec2(at.x + dx * r, at.y + dy * r), dx, dy, r);
}

// What the player presses for a control a message names. A controller's
// sticks and buttons only where they aren't the Xbox's own.
std::string Menu::own_words(platform::Control c) {
    using namespace platform;
    const bool stick = c == kCtlLeftStickUp || c == kCtlRightStickUp;
    const uint32_t count = stick ? 4 : c == kCtlLeftTrigger ? 2 : 1;
    std::string words;
    const auto add = [&](const std::string& more) { words += (words.empty() ? "" : ", ") + more; };
    const PlayedWith with = played_with();
    if (with == PlayedWith::Touch) return {};
    if (with == PlayedWith::Keyboard) {
        const bool camera = mouse_turns_camera(s_);
        if (c == (camera ? kCtlLeftTrigger : kCtlRightStickUp) && (camera || s_.mouse_stick)) return T("the mouse");
        if (c == kCtlRightStickUp && camera && !s_.fight_keys.empty()) return key_label(s_.fight_keys.front());
        for (uint32_t k = 0; k < count; ++k)
            if (const auto& list = s_.keys[c + k]; !list.empty()) add(key_label(list.front()));
        return words;
    }
    const PadMap& pad = pad_map();
    bool own = false;
    for (uint32_t k = 0; k < count; ++k) {
        const auto input = Control(c + k);
        own = own || pad[input] != input || (!stick && own_button_name(input));
    }
    if (!own) return {};
    if (c == kCtlRightStickUp && pad[c] == kControlCount && s_.fight_button != kControlCount) return pad_word(s_.fight_button);
    for (const auto& [up, name] : {std::pair{kCtlLeftStickUp, "Left stick"}, {kCtlRightStickUp, "Right stick"}}) {
        bool whole = stick;
        for (uint32_t k = 0; k < 4; ++k) whole = whole && pad[c + k] >= up && pad[c + k] < up + 4;
        if (whole) return T(name);
    }
    for (uint32_t k = 0; k < count; ++k)
        if (pad[c + k] != kControlCount) add(pad_word(pad[c + k]));
    return words;
}

// A line for each, between the message's words and the button at its foot
// (which has the page's lower quarter in every one), as large as the sounds' names.
void Menu::draw_named_controls(const std::string& words) {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    ImFont* font = ImGui::GetFont();
    const float size = std::max(ImGui::GetFontSize(), vp->Size.y * 0.028f), wrap = vp->Size.x * 0.8f;
    const ImVec2 text = font->CalcTextSizeA(size, FLT_MAX, wrap, words.c_str());
    const float pad = size * 0.4f;
    const ImVec2 at(vp->Pos.x + (vp->Size.x - text.x) * 0.5f, vp->Pos.y + vp->Size.y * 0.735f - pad - text.y);
    dl->AddRectFilled(ImVec2(at.x - pad, at.y - pad), ImVec2(at.x + text.x + pad, at.y + text.y + pad), IM_COL32(0, 0, 0, 190), pad);
    dl->AddText(font, size, at, IM_COL32(255, 235, 140, 255), words.c_str(), nullptr, wrap);
}

const Menu::PageOf Menu::kPages[kPageCount] = {
    {"Controls", &Menu::controls_page, platform::default_controls}, {"Display", &Menu::display_page, platform::default_display},
    {"Game", &Menu::game_page, platform::default_sound}, {"Comfort", &Menu::comfort_page, platform::default_comfort},
    {"Extras", &Menu::extras_page, platform::default_extras}, {"How to play", &Menu::play_page, nullptr}, {"Find", &Menu::find_page, nullptr}};

int Menu::page_beside(int by) const {
    int page = page_;
    do page = (page + by + kPageCount) % kPageCount;
    while (!page_there(page));
    return page;
}

void Menu::draw_menu() {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImVec2 at = vp->WorkPos, size = vp->WorkSize;
    // On an ultrawide screen a 16:9 part in the middle: across all of it, a
    // setting's name was half a metre from its value.
    if (size.x > size.y * 2.0f) {
        const float width = std::min(size.x, std::max(size.y * 16.0f / 9.0f, ImGui::GetStyle().FontScaleMain * 490.0f));  // (menu_scale's least)
        at.x += std::floor((size.x - width) * 0.5f);
        size.x = width;
    }
    ImGui::SetNextWindowPos(at);
    ImGui::SetNextWindowSize(size);
    // While a colour or a CRT setting is moved, the picture it changes is seen through the menu.
    const bool see_through = std::exchange(see_through_, false);
    ImGui::SetNextWindowBgAlpha(see_through ? 0.15f : s_.menu_contrast ? 1.0f : 0.88f);
    menu_imgui::g_state.help.clear();
    menu_imgui::g_state.words.clear();
    menu_imgui::g_state.value.clear();
    menu_imgui::g_state.row.clear();
    menu_imgui::g_state.pointed = false;
    menu_imgui::g_state.is_changed = false;
    menu_imgui::g_state.reset = nullptr;
    find_changed_settings();
    // close() clears ImGui's focus, and ImGui focuses a window by itself only when it is new or missed a frame:
    // with no frames between visits the window would open unfocused, and a controller or the keyboard can't move in it
    // (ToyCommander issue 11). So it is focused at the first frame of every visit.
    if (std::exchange(focus_next_, false)) {
        ImGui::SetNextWindowFocus();
        ImGui::SetNavCursorVisible(true);  // (the first press of a controller's A or Enter counts: a hidden highlight takes none)
    }
    ImGui::Begin("Settings", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
    const bool gamepad = (ImGui::GetIO().BackendFlags & ImGuiBackendFlags_HasGamepad) != 0;
    ImGui::PushTextWrapPos(0.0f);  // (cut off at the side in a small window, or with large text)
    ImGui::TextUnformatted(gamepad ? "Grabbed by the Ghoulies - settings (the game is paused; shoulder buttons: pages)"
                                   : "Grabbed by the Ghoulies - settings (the game is paused)");
    ImGui::PopTextWrapPos();
    // Close and Quit, top right on every page, as in the other recomps.
    const ImGuiStyle& st = ImGui::GetStyle();
    const std::string close_label = fill(T("Close (Esc, {0} or {1})"), {pad_word(platform::kCtlB), pad_word(platform::kCtlStart)});
    const float buttons = ImGui::CalcTextSize(close_label.c_str()).x + ImGui::CalcTextSize(T("Quit the game")).x +
                          4 * st.FramePadding.x + st.ItemSpacing.x;
    const float available = ImGui::GetContentRegionAvail().x;
    const float offset = available - buttons;
    if (offset >= ImGui::GetItemRectMax().x - ImGui::GetCursorScreenPos().x + st.ItemSpacing.x)
        ImGui::SameLine(ImGui::GetCursorPosX() + offset);
    if (::ImGui::Button((close_label + "###close").c_str())) close_asked_ = true;
    menu_imgui::aloud(close_label);
    if (available >= buttons) ImGui::SameLine();
    // Asked first: the button sits beside Close, where a controller's press or a slip of the mouse lands, and
    // quitting at once lost what the game hadn't saved (as Captain Toad's).
    if (ImGui::Button("Quit the game")) ImGui::OpenPopup("Quit the game?");
    if (ImGui::BeginPopupModal("Quit the game?", nullptr,
                               ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove)) {
        ImGui::PushTextWrapPos(std::min(ImGui::GetFontSize() * 45.0f, vp->WorkSize.x * 0.85f));
        ImGui::TextUnformatted("Quit Grabbed by the Ghoulies? Progress since the game last saved is lost.");
        ImGui::PopTextWrapPos();
        if (ImGui::Button("Keep playing") || ImGui::IsKeyPressed(ImGuiKey_Escape, false) ||
            ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false))
            ImGui::CloseCurrentPopup();
        ImGui::SetItemDefaultFocus();  // (the controller's first press keeps playing)
        ImGui::SameLine();
        if (ImGui::Button("Quit")) {
            ImGui::CloseCurrentPopup();
            close();
            quit_ = true;
        }
        ImGui::EndPopup();
    }
    ImGui::Separator();
    // A controller's shoulder buttons turn the pages: from a page's foot its
    // tabs were some fifty presses up. (Not while a slider or a list has
    // them, and `gamepad` is off while a button is being set.)
    if (gamepad && !ImGui::IsAnyItemActive() && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup)) {
        if (ImGui::IsKeyPressed(ImGuiKey_GamepadR1, false)) want_page_ = page_beside(1);
        if (ImGui::IsKeyPressed(ImGuiKey_GamepadL1, false)) want_page_ = page_beside(-1);
        // B goes back, out of the menu: where a list or a slider had it (at
        // the last frame: ImGui has let go of it by now), only out of that.
        if (!busy_ && ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false)) close_asked_ = true;
    }
    const int want = std::exchange(want_page_, -1);
    // The note's room, at the foot: beside the settings' top it was out of
    // view from the rows it's about, and one line, cut off at the side.
    const std::string note = note_.shown();
    const float note_height =
        note.empty() ? 0.0f : ImGui::CalcTextSize(note.c_str(), nullptr, false, ImGui::GetContentRegionAvail().x).y + 2 * st.ItemSpacing.y;
    // Under it, always the same room (so the page doesn't jump), what the
    // setting chosen does. Not in a window too low to spare it.
    const float line = ImGui::GetTextLineHeight();
    // (More once an explanation has needed it, till the page is turned: the longer ones, in German most of all, were cut off.)
    help_lines_ = std::max(help_lines_, size.x >= line * 60 ? 2.0f : 3.0f);
    const float help_height = vp->WorkSize.y >= line * 24 ? line * help_lines_ + 2 * st.ItemSpacing.y : 0.0f;
    std::vector<const char*> tabs;
    for (int k = 0; k < kPageCount; ++k)
        if (page_there(k)) tabs.push_back(kPages[k].name);
    const float tab_padding = menu_imgui::tab_padding(tabs, ImGui::GetContentRegionAvail().x);
    ImGui::PushStyleVarX(ImGuiStyleVar_FramePadding, tab_padding);
    const bool tab_bar = ImGui::BeginTabBar("pages");
    ImGui::PopStyleVar();
    if (tab_bar) {
        for (int k = 0; k < kPageCount; ++k) {
            if (!page_there(k)) continue;
            ImGui::PushStyleVarX(ImGuiStyleVar_FramePadding, tab_padding);
            const bool chosen = ImGui::BeginTabItem(kPages[k].name, nullptr, want == k ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None);
            ImGui::PopStyleVar();
            if (!chosen) continue;
            if (page_ != k) {
                // What was said or waited for was the last page's: a key set
                // from there was taken unseen by the next one pressed here.
                page_ = k;
                note_.clear_all();
                stop_waiting();
                help_lines_ = 0.0f;
            }
            // Each page scrolls by itself, with a bar to say there's more and
            // to drag (a touch screen has no wheel); Close stays in view.
            if (see_through) ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));  // (solid with high contrast)
            const bool drawn = ImGui::BeginChild(kPages[k].name, ImVec2(0, -std::max(note_height + help_height, 0.0f)), ImGuiChildFlags_NavFlattened);
            if (see_through) ImGui::PopStyleColor();
            if (drawn) {
                auto& state = menu_imgui::g_state;
                state.mark_room = ImGui::GetFontSize() * 0.75f;  // (the dots of what is changed)
                ImGui::Indent(state.mark_room);
                ImGui::PushItemWidth(ImGui::GetContentRegionAvail().x * 0.45f);
                ImGui::PushID(k);
                (this->*kPages[k].draw)();
                if (kPages[k].defaults) page_foot(k);
                ImGui::PopID();
                ImGui::PopItemWidth();
                ImGui::Unindent(state.mark_room);
                // Go there, in Find: the page it leads to is the next one drawn.
                if (k != kFindPage) state.go_section = nullptr, state.focus_next = false;
                else if (state.go_section) want_page_ = state.go_page;
                // A finger on the words drags the page (only the bar did).
                const ImGuiIO& io = ImGui::GetIO();
                if (io.MouseSource == ImGuiMouseSource_TouchScreen && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && ImGui::IsWindowHovered() &&
                    !ImGui::IsAnyItemHovered())
                    touch_scrolls_ = k;
                if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) touch_scrolls_ = -1;
                if (const float to = std::exchange(want_scroll_, -1.0f); to >= 0) ImGui::SetScrollY(to);
                page_end_ = ImGui::GetScrollMaxY(), page_view_ = ImGui::GetWindowHeight();
                if (touch_scrolls_ == k) ImGui::SetScrollY(std::max(ImGui::GetScrollY() - io.MouseDelta.y, 0.0f));
            }
            ImGui::EndChild();
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
    if (const std::string said = note_.shown(); !said.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 0.85f, 0.4f, 1));
        ImGui::TextWrapped("%s", said.c_str());
        ImGui::PopStyleColor();
    }
    if (help_height > 0) {
        const char* about = help_for(menu_imgui::g_state.help);
        std::string text = about ? T(about) : "";
        if (const std::string back = way_back(gamepad); !back.empty()) text += (text.empty() ? "" : " ") + back;
        if (!text.empty()) {
            const float high = ImGui::CalcTextSize(text.c_str(), nullptr, false, ImGui::GetContentRegionAvail().x).y;
            help_lines_ = std::clamp(std::ceil(high / line), help_lines_, 6.0f);
            remark(text.c_str());
        }
    }
    if (const char* label = std::exchange(menu_imgui::g_state.reset, nullptr)) set_back(label);
    busy_ = ImGui::IsAnyItemActive() || ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup);
    if (s_.read_menu) read_aloud();
    ImGui::End();
}

void Menu::find_changed_settings() {
    auto& state = menu_imgui::g_state;
    state.defaults = &platform::default_lines();
    state.changed.clear();
    for (const auto& [name, value] : platform::setting_lines(s_))
        if (const auto usual = state.defaults->find(name); usual == state.defaults->end() || usual->second != value) state.changed.insert(name);
}

// What the menu's foot says of a setting that isn't at its default: how it goes back.
std::string Menu::way_back(bool gamepad) const {
    const auto& state = menu_imgui::g_state;
    if (!state.is_changed) return {};
    const std::string how = ImGui::GetIO().MouseSource == ImGuiMouseSource_TouchScreen ? T("the dot before it")
                            : gamepad                                                  ? pad_word(platform::kCtlY)
                                                                                       : T("Delete, or a right click");
    return state.default_value.empty() ? fill(T("Changed. Back to the default: {0}."), {how})
                                       : fill(T("Changed; the default is {0}. Back to it: {1}."), {state.default_value, how});
}

void Menu::set_back(const char* label) {
    std::vector<std::string> names;
    for (const std::string& name : menu_imgui::g_state.changed)
        if (menu_imgui::named_in(name, setting_of(label))) names.push_back(name);
    if (names.empty()) return;
    platform::reset_settings(s_, names);
    changed();
    backups_listed_ = false;  // (their folder may be the one)
    note_ = fill(T("\"{0}\" is back at its default."), {T(label)});
}

void Menu::speak(const std::string& text, bool now) {
    if (SDL_GetWindowFlags(window_.sdl()) & SDL_WINDOW_HIDDEN) return;
    platform::say(text, now ? platform::Say::Now : platform::Say::After, s_.menu_language ? s_.menu_language : s_.language, s_.reading_speed);
}

void Menu::switch_reading() {
    const bool on = !s_.read_menu;
    s_.read_menu = s_.read_messages = on;
    if (!open_) platform::save_settings_later(folder_, s_);
    const std::string said = T(on ? "Reading aloud is on: this menu and the game's messages. F1 opens the menu; F2 turns it off." : "Reading aloud is off.");
    said_page_ = -1, said_words_.clear();
    if (open_) note_ = said;
    else banner(said);
    if (!on) speak(said);
}

// What a player who can't see it needs of a change: the page turned to, then
// the item come to with its value and explanation, or the value alone when
// only that changed, and what the menu said at its foot.
void Menu::read_aloud() {
    const auto& state = menu_imgui::g_state;
    std::string text;
    const auto add = [&](std::string_view words) {
        if (words.empty()) return;
        if (!text.empty()) text += std::string_view(".!?:").contains(text.back()) ? " " : ". ";
        text += words;
    };
    if (std::exchange(said_page_, page_) != page_) {
        add(T("Settings, page:"));
        add(T(kPages[page_].name));
        said_words_.clear();
    }
    const bool quitting = ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId) && state.words == T("Keep playing");
    if (std::exchange(said_quitting_, quitting) != quitting && quitting) add(T("Quit Grabbed by the Ghoulies? Progress since the game last saved is lost."));
    if (const std::string note = note_.shown(); note != said_note_) {
        add(note);
        said_note_ = note;
    }
    if (!state.words.empty() && state.words != said_words_) {
        add(state.words);
        add(state.value);
        if (state.is_changed) add(T("changed"));
        if (const char* help = help_for(state.help)) add(T(help));
        said_words_ = state.words, said_value_ = state.value;
    } else if (!state.words.empty() && state.value != said_value_) {
        add(state.value);
        said_value_ = state.value;
    }
    if (!text.empty()) speak(text);
}

bool Menu::scroll_page(int part) {
    const float step = page_view_ * 0.9f, to = step * float(part);
    if (part && to - step >= page_end_ - 1.0f) return false;
    want_scroll_ = std::min(to, page_end_);
    return true;
}

void Menu::look_for(const std::string& word) {
    std::snprintf(find_, sizeof find_, "%s", word.c_str());
    want_page_ = kFindPage;
}

// Every page's settings with the word looked for in their names, or in
// their section's, in the menu's language or in English.
void Menu::find_page() {
    if (ImGui::IsWindowAppearing() && !(ImGui::GetIO().BackendFlags & ImGuiBackendFlags_HasGamepad)) find_focus_ = true;
    if (std::exchange(find_focus_, false)) ImGui::SetKeyboardFocusHere();
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize(T("(Ctrl+F)")).x - ImGui::GetStyle().ItemSpacing.x * 2);
    ImGui::InputTextWithHint("##find", T("a word: shadow, volume, stick ..."), find_, sizeof find_);
    menu_imgui::aloud(T("Find"), find_);
    aside("(Ctrl+F)");
    // With only a controller nothing could be typed there: letters to choose.
    if (ImGui::GetIO().BackendFlags & ImGuiBackendFlags_HasGamepad) {
        const size_t length = std::strlen(find_);
        const float key = ImGui::GetFrameHeight() * 1.3f;
        ImGui::PushID("letters");
        for (char letter = 'a'; letter <= 'z'; ++letter) {
            const char name[2] = {letter, 0};
            if (letter != 'a') same_line_if_fits(key);
            if (::ImGui::Button(name, ImVec2(key, 0)) && length + 1 < sizeof find_) find_[length] = letter, find_[length + 1] = 0;
            menu_imgui::aloud(name, find_);
        }
        same_line_if_fits(small_button_width("Space"));
        if (ImGui::Button("Space") && length && length + 1 < sizeof find_) find_[length] = ' ', find_[length + 1] = 0;
        same_line_if_fits(small_button_width("Delete"));
        if (ImGui::Button("Delete") && length) {  // (a whole letter: one typed on a keyboard can be two bytes)
            size_t at = length - 1;
            while (at && (uint8_t(find_[at]) & 0xC0) == 0x80) --at;
            find_[at] = 0;
        }
        ImGui::PopID();
    }
    auto& state = menu_imgui::g_state;
    int changed_count = 0;
    for (const std::string& name : state.changed)
        changed_count += std::ranges::any_of(kSettingOf, [&](const SettingOf& k) { return menu_imgui::named_in(name, k.names); });
    ImGui::Checkbox("Only what I have changed", &find_changed_);
    aside(fill(T("(settings not at their defaults: {0})"), {std::to_string(changed_count)}).c_str());
    const std::vector<std::string> words = search_words(find_);
    if (words.empty() && !find_changed_) {
        remark("Type a word to see the settings with it in their names or explanations, from every page.");
        remark("A setting that isn't at its default has a dot before it.");
        return;
    }
    if (find_changed_ && !changed_count) {
        remark("Everything is at its default.");
        return;
    }
    state.words_wanted = words;
    state.changed_only = find_changed_;
    state.matches = 0;
    for (int k = 0; k < kFindPage; ++k) {
        if (!page_there(k)) continue;
        state.section = nullptr;
        state.section_matches = state.shown = state.same_line = false;
        state.page = kPages[k].name, state.page_number = k;
        ImGui::PushID(k);
        (this->*kPages[k].draw)();
        ImGui::PopID();
    }
    state.words_wanted.clear();
    state.changed_only = false;
    state.section = nullptr;
    if (!state.matches) remark("No setting has that in its name or explanation.");
    if (s_.enhanced_display) remark("The Display page's settings aren't among these while Original is ticked there.");
}

void Menu::page_foot(int page) {
    ImGui::Spacing();
    ImGui::Separator();
    if (ImGui::Button("This page's defaults")) {
        kPages[page].defaults(s_);
        stop_waiting();
        changed();
        note_ = page == kGamePage ? T("The sound is at its defaults; the rest of this page is as it was. \"Undo this visit's changes\" brings back what was set before.")
                          : T("This page is at its defaults. \"Undo this visit's changes\" brings back what was set before.");
    }
    same_line_if_fits(small_button_width("Undo this visit's changes"));
    if (ImGui::Button("Undo this visit's changes")) {
        s_ = before_;
        if (window_.fullscreen() != before_full_) window_.set_fullscreen(before_full_);
        stop_waiting();
        changed();
        note_ = T("The settings are as they were when this menu was opened.");
    }
}

// Which screen the window is on, and its size without bars round the picture.
void Menu::window_place_settings() {
    if (screens_.size() > 1) {
        if (ImGui::BeginCombo("Screen", screen_ >= 0 ? screens_[size_t(screen_)].c_str() : "?")) {
            for (int k = 0; k < int(screens_.size()); ++k)
                if (ImGui::Selectable(screens_[size_t(k)].c_str(), k == screen_)) {
                    if (window_.move_to_screen(k)) screen_ = k;
                    else note_ = T("The system refused the switch.");
                }
            ImGui::EndCombo();
        }
    }
    const float aspect = renderer_.picture().aspect;
    if (const uint32_t most = window_.fullscreen() ? 0 : window_.most_multiples(aspect); most) {
        uint32_t w = 0, h = 0;
        window_.pixel_size(&w, &h);
        const auto size_of = [&](uint32_t n) { return std::to_string(int(480.0f * float(n) * aspect + 0.5f)) + "x" + std::to_string(480 * n); };
        if (ImGui::BeginCombo("Window size", (std::to_string(w) + "x" + std::to_string(h)).c_str())) {
            for (uint32_t n = 1; n <= std::min(most, 9u); ++n)
                if (ImGui::Selectable((std::to_string(n) + "x, " + size_of(n)).c_str(), h == 480 * n) && !window_.size_to_picture(n, aspect))
                    note_ = T("The system refused the switch.");
            ImGui::EndCombo();
        }
    }
}

// The picture's shape (the game's cameras widen to it: host/aspect.cpp), and
// how finely it is drawn, with the size that gives at the shape shown.
void Menu::shape_settings() {
    using Shape = std::pair<uint32_t, uint32_t>;
    static const std::vector<std::pair<Shape, std::string>> kShapes = {
        {{0, 0}, "Auto (the screen's shape)"}, {{4, 3}, "4:3 (the original)"}, {{16, 10}, "16:10"},
        {{16, 9}, "16:9 (the console's widescreen)"}, {{64, 27}, "21:9 ultrawide"}, {{32, 9}, "32:9 super ultrawide"},
    };
    Shape shape{s_.aspect_w, s_.aspect_h};
    if (pick("Aspect ratio", &shape, kShapes, std::to_string(s_.aspect_w) + ":" + std::to_string(s_.aspect_h)))
        s_.aspect_w = shape.first, s_.aspect_h = shape.second, changed();
    aside("(wider: more at the sides)");

    const float aspect = renderer_.picture().aspect;
    int view = int(s_.view_width);
    if (ImGui::SliderInt("Width of the view", &view, 100, 150, "%d%%", ImGuiSliderFlags_AlwaysClamp)) s_.view_width = uint32_t(view), changed();
    aside(aspect < 1.34f ? "(the picture is 4:3 now: no difference)" : "(100%: as the game has it)");
    auto size_of = [&](uint32_t lines) {
        platform::Settings t = s_;
        t.resolution = lines;
        uint32_t sx = 1, sy = 1;
        platform::resolution_scale(t, aspect, 480 * lines, &sx, &sy);
        return std::to_string(640 * sx) + "x" + std::to_string(480 * sy);
    };
    const std::string now = std::to_string(640 * renderer_.resolution_scale_x()) + "x" + std::to_string(480 * renderer_.resolution_scale_y());
    if (pick<uint32_t>("Render resolution", &s_.resolution,
                       {{0, fill(T("Auto (the window's size: {0})"), {now})}, {1, fill(T("1x, {0} (the original)"), {size_of(1)})},
                        {2, "2x, " + size_of(2)}, {3, "3x, " + size_of(3)}, {4, "4x, " + size_of(4)}}, now))
        changed();
    int beside = int(s_.beside);
    if (ImGui::SliderInt("Soft colours beside the pages", &beside, 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp)) s_.beside = uint32_t(beside), changed();
    aside("(0%: black, the original)");
}

// The characters' shadows on the floor (shadow_*). The game reads the
// settings themselves as it draws, so a change shows from its next frame.
void Menu::shadow_settings() {
    if (!s_.shadow_strength) remark("Shadow strength is at 0%: there are no shadows, and the rest here changes nothing.");
    static const char* const kResolutions[] = {"Auto (follows the render resolution)", "1x, 256x256 (the original)", "2x, 512x512",
                                               "4x, 1024x1024", "8x, 2048x2048"};
    int resolution = s_.shadow_resolution ? 1 + std::countr_zero(s_.shadow_resolution) : 0;
    if (ImGui::Combo("Shadow resolution", &resolution, kResolutions, 5))
        s_.shadow_resolution = resolution ? 1u << (resolution - 1) : 0, changed();
    aside("(costs speed)");
    int softness = int(s_.shadow_softness), strength = int(s_.shadow_strength), limit = int(s_.shadow_limit);
    if (ImGui::SliderInt("Shadow softness", &softness, 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp))
        s_.shadow_softness = uint32_t(softness), changed();
    aside("(0%: the original; costs speed)");
    if (ImGui::SliderInt("Shadow strength", &strength, 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp))
        s_.shadow_strength = uint32_t(strength), changed();
    aside("(100%: the original; 0%: none)");
    static const char* const kDistances[] = {"1x (original)", "2x", "4x"};
    int distance = std::countr_zero(s_.shadow_distance);
    if (ImGui::Combo("Shadow distance", &distance, kDistances, 3)) s_.shadow_distance = 1u << distance, changed();
    aside("(costs speed)");
    if (ImGui::Checkbox("Fade out with distance (off: they vanish at it, as the original)", &s_.shadow_fade)) changed();
    if (ImGui::SliderInt("Most shadows at once", &limit, 5, 25, "%d", ImGuiSliderFlags_AlwaysClamp))
        s_.shadow_limit = uint32_t(limit), changed();
    aside("(5: the original; costs speed)");
    if (ImGui::Checkbox("Waver by candles and fires (as the original)", &s_.shadow_waver)) changed();
    // (Never greyed out: a controller's place in the menu would be lost with the button.)
    if (ImGui::Button("Shadows as the console")) platform::console_shadows(s_), changed();
    ImGui::SameLine();
    if (ImGui::Button("Default shadows")) platform::default_shadows(s_), changed();
    if (platform::shadows_are_console(s_)) {
        ImGui::SameLine();
        ImGui::TextDisabled("(as the console now)");
    }
    if (!play_tools) remark("With the Japan/Asia disc, only their resolution, softness and strength can be changed.");
    remark("Shadows update when play resumes.");
}

void Menu::display_page() {
    bool original = bool(s_.enhanced_display);
    const auto as_the_console = [&] {
        if (!ImGui::Button("As on the console")) return;
        platform::apply_setup(s_, platform::Setup::Console);
        changed();
        note_ = T("The picture is the console's now, and stays so. \"Undo this visit's changes\" brings back what was set before.");
    };
    if (ImGui::Checkbox("Original", &original)) {
        set_original_display(s_, original);
        changed();
    }
    if (original) {
        ImGui::TextWrapped("Resume the game to compare. Untick Original to use your display settings.");
        remark("Original is off again at the game's next start. To keep the console's picture:");
        as_the_console();
        return;
    }
#if !defined(QILIN_IOS) && !defined(__ANDROID__)  // there: always the whole screen
    ImGui::SeparatorText("Window");
    const bool game_mode = platform::Window::in_game_mode();  // (the box is the desktop's there)
    bool full = game_mode ? s_.fullscreen : window_.fullscreen();
    if (ImGui::Checkbox("Full screen (F11 or Alt+Enter)", &full)) {
        // Saved only as the window is: a switch the system refused isn't
        // kept as full screen for the next start.
        if (game_mode || window_.set_fullscreen(full)) s_.fullscreen = full;
        else note_ = T("The system refused the switch.");
    }
#if defined(_WIN32)
    if (ImGui::Checkbox("The graphics driver may take over the whole screen", &s_.exclusive_fullscreen)) changed();
#endif
    window_place_settings();
#endif
    if (ImGui::Checkbox("Pause when another window takes the focus", &s_.pause_unfocused)) changed();
#if !defined(QILIN_IOS) && !defined(__ANDROID__)
    if (ImGui::Checkbox("Pause when the computer sleeps", &s_.pause_asleep)) changed();
#endif

    ImGui::SeparatorText("Picture");
    {
        // (Its own settings below follow; one of them changed makes it a choice of the player's. Not changed with
        // left and right, as other lists are: a press past the player's own would have lost it.)
        static const char* const kPresets[] = {"For a slow computer", "The defaults", "A finer picture", "Your own"};
        const int preset = int(platform::preset_of(s_));
        if (ImGui::BeginCombo("Quality", kPresets[preset])) {
            for (int k = 0; k < int(platform::Preset::None); ++k)
                if (ImGui::Selectable(kPresets[k], k == preset)) platform::apply_preset(s_, platform::Preset(k)), changed();
            ImGui::EndCombo();
        }
        as_the_console();
        same_line_if_fits(small_button_width("For a handheld"));
        if (ImGui::Button("For a handheld")) {
            platform::apply_setup(s_, platform::Setup::Handheld);
            changed();
            note_ = T("Several settings are changed, on this page and others. \"Undo this visit's changes\" brings back what was set before.");
        }
    }
    shape_settings();
    {
        // Anti-aliasing: one of SMAA and FSR 3 (in its mode), or neither.
        using Fsr3 = platform::Settings::Fsr3;
        static const char* const kAa[] = {"Off", "SMAA", "AMD FSR 3: native", "AMD FSR 3: quality (1.5x)", "AMD FSR 3: balanced (1.7x)",
                                          "AMD FSR 3: performance (2x)"};
        int aa = s_.fsr3 != Fsr3::Off ? 1 + int(s_.fsr3) : s_.smaa ? 1 : 0;
        if (ImGui::Combo("Anti-aliasing", &aa, kAa, 6)) s_.smaa = aa == 1, s_.fsr3 = aa >= 2 ? Fsr3(aa - 1) : Fsr3::Off, changed();
        aside(aa >= 3   ? "(the 3D scene smoothed over frames, drawn smaller and upscaled)"
              : aa == 2 ? "(the 3D scene smoothed over frames)"
                        : "(smooths jagged edges; with a higher render resolution, smoother still)");
    }
    static const std::vector<std::pair<uint32_t, std::string>> kDistances = {{1, "1x (original)"}, {2, "2x"}, {4, "4x"}, {8, "8x"}, {16, "16x"}};
    if (pick("Draw distance", &s_.draw_distance, kDistances, std::to_string(s_.draw_distance) + "x")) changed();
    if (const uint32_t most = renderer_.max_anisotropy(); most > 1) {
        // A level from the file past what this GPU does is drawn at the GPU's most: said so.
        std::vector<std::pair<uint32_t, std::string>> levels = {{1, "Off (the console's)"}};
        for (uint32_t level = 2; level <= most; level *= 2) levels.emplace_back(level, std::to_string(level) + "x");
        std::string other = std::to_string(s_.anisotropy) + "x";
        if (s_.anisotropy > most) other += " " + fill(T("(this GPU: {0}x at most)"), {std::to_string(most)});
        if (pick("Anisotropic filtering", &s_.anisotropy, levels, other)) changed();
    } else {
        ImGui::TextDisabled("Anisotropic filtering: this GPU doesn't have it.");
    }
    if (renderer_.takes_blocks()) {
        int v = int(s_.sharp_textures);
        if (ImGui::SliderInt("Sharper textures", &v, 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp)) s_.sharp_textures = uint32_t(v), changed();
        aside("(0%: the original; for a render resolution of 2x and more)");
    } else {
        ImGui::TextDisabled("Sharper textures: this GPU doesn't have the compressed textures (BC) it needs.");
    }
    {
        static const char* const kHud[] = {"At the screen's edges", "In the middle 4:3 (as on a 4:3 TV)", "Stretched (as the game draws it)"};
        int hud = int(s_.hud);
        if (ImGui::Combo("HUD (wider than 4:3)", &hud, kHud, 3)) s_.hud = platform::Settings::Hud(hud), changed();
        if (renderer_.picture().aspect < 1.34f) aside("(the picture is 4:3 now: no difference)");
    }
    remark("The shape, the view, the render resolution, FSR 3, the draw distance, sharper textures and the HUD change when play resumes.");
    if (ImGui::Button("Look at the picture")) peek_ = true;
    aside("(any key or button comes back)");
    if (ImGui::Button("Take a screenshot (F10)")) screenshot_ = true;

    ImGui::SeparatorText("Frame rate and delay");
    frame_rate_settings();

    ImGui::SeparatorText("Colours");
    {
        // In percent of the game's.
        auto percent = [&](const char* label, uint32_t& value, int least, int most) {
            int v = int(value);
            if (ImGui::SliderInt(label, &v, least, most, "%d%%", ImGuiSliderFlags_AlwaysClamp)) value = uint32_t(v), changed();
            picture_setting();
        };
        percent("Brightness", s_.brightness, 50, 150);
        percent("Contrast", s_.contrast, 50, 150);
        percent("Gamma (the dark parts' light)", s_.gamma, 50, 200);
        percent("Saturation", s_.saturation, 0, 200);
        // (Never greyed out: a controller's place in the menu would be lost with the button.)
        if (ImGui::Button("Colours as the game's")) s_.brightness = s_.contrast = s_.gamma = s_.saturation = 100, changed();
        static const char* const kAids[] = {"Off", "Red and green (protanopia)", "Red and green (deuteranopia)", "Blue and yellow (tritanopia)"};
        int aid = int(s_.colour_aid);
        if (ImGui::Combo("Colour blindness aid", &aid, kAids, 4)) s_.colour_aid = platform::Settings::ColourAid(uint8_t(aid)), changed();
        aside("(moves apart the colours that are easily confused)");
    }

    // What fewer players need, folded away.
    if (ImGui::Fold("Scaling and television look", "display.scaling,display.smooth,display.fsr,display.sharpness,display.look,display.scanlines,display.mask"))
        scaling_settings();
    if (ImGui::Fold("HUD", "display.hud_*,display.smooth_hud")) hud_settings();
    if (ImGui::Fold("Shadows", "display.shadow_*")) shadow_settings();
    if (ImGui::Fold("Shade and glow", "display.ambient_occlusion,display.glow")) {
        const auto percent = [&](const char* label, uint32_t& value) {
            int v = int(value);
            if (ImGui::SliderInt(label, &v, 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp)) value = uint32_t(v), changed();
            aside("(0%: the original; costs speed)");
        };
        percent("Shade in corners (ambient occlusion)", s_.ambient_occlusion);
        percent("Glow around lights", s_.glow);
        remark("Shade and glow update when play resumes.");
    }
    if (ImGui::Fold("Texture packs and graphics device", "display.texture_pack*,display.dump_textures,display.graphics_card")) {
        if (ImGui::Checkbox("Texture packs", &s_.texture_packs)) changed();
        ImGui::SameLine();
        if (ImGui::Button("Reload")) reload_textures_ = true, note_ = T("Texture packs are read again when play resumes.");
        same_line_if_fits(radio_width("Save the textures drawn"));
        if (ImGui::Checkbox("Save the textures drawn", &s_.dump_textures)) changed();
        static const std::vector<std::pair<uint32_t, std::string>> kLargest = {{0, "Any size"}, {512, "512"}, {1024, "1024"}, {2048, "2048"}, {4096, "4096"}, {8192, "8192"}};
        if (pick("Largest replacement", &s_.texture_pack_size, kLargest, std::to_string(s_.texture_pack_size))) changed();
        aside("(larger ones are made smaller, to save graphics memory)");
        remark("(textures/load and textures/dump in the data folder: <width>x<height>_<hash>.png or .dds)");
        ImGui::TextDisabled("Graphics device: %s.", renderer_.device_name().c_str());
        // Which of several draws. (One chosen that is gone is there to be changed too, or the screen said so at every start.)
        if (const std::vector<std::string>& cards = renderer_.cards(); cards.size() > 1 || !s_.graphics_card.empty()) {
            std::vector<std::pair<std::string, std::string>> choices = {{"", "The best one"}};
            for (const std::string& card : cards) choices.emplace_back(card, card);
            if (pick("Graphics card", &s_.graphics_card, choices, s_.graphics_card + " " + T("(can't be used now)"))) changed();
            if (renderer_.config().gpu >= 0) remark("The option --gpu chooses the graphics card in this run, not this setting.");
            else if (s_.graphics_card != renderer_.config().card) remark("The graphics card changes at the game's next start.");
            else if (gfx::g_other_card)
                remark(std::ranges::find(cards, s_.graphics_card) == cards.end() ? "The graphics card chosen isn't there or can't draw the game, so the best one draws it."
                                                                                : "The graphics card chosen couldn't be started, so another one draws the game. Its driver may need an update.");
        }
    }
}

// How often the picture is drawn, and how soon it is seen.
void Menu::frame_rate_settings() {
    using Rate = platform::Settings::FrameRate;
    const float hz = window_.refresh_rate();
    const std::string display = std::string(T("The display's refresh rate")) + (hz > 0 ? " (" + std::to_string(int(hz + 0.5f)) + " Hz)" : std::string());
    const char* const kRates[] = {"30 (original)", "60", display.c_str(), s_.vsync ? "Unlimited (with vsync: the display's)" : "Unlimited"};
    int rate = int(s_.frame_rate);
    if (ImGui::Combo("Frame rate", &rate, kRates, 4)) s_.frame_rate = Rate(rate), changed();
    if (ImGui::Checkbox("Vsync (off: the lowest latency, may tear)", &s_.vsync)) changed();
    if (ImGui::offered(s_.vsync, "Adaptive vsync (a late frame at once, may tear)", "Vsync (off: the lowest latency, may tear)") &&
        ImGui::Checkbox("Adaptive vsync (a late frame at once, may tear)", &s_.adaptive_vsync)) changed();
#if !defined(QILIN_IOS) && !defined(__ANDROID__)
    if (ImGui::offered(s_.vsync && s_.frame_rate <= Rate::Sixty, "Full screen at a multiple of 60 Hz", "Frame rate") &&
        ImGui::Checkbox("Full screen at a multiple of 60 Hz", &s_.match_refresh)) changed();
#endif
    if (ImGui::Checkbox("Low latency (with vsync: at most one frame waiting)", &s_.low_latency)) changed();
    // No picture waits for the screen, and none is held for one made in between.
    ImGui::BeginDisabled(!s_.vsync && s_.low_latency && !s_.fsr3_fg);
    if (ImGui::Button("Least delay")) s_.vsync = false, s_.low_latency = true, s_.fsr3_fg = false, changed();
    ImGui::EndDisabled();
    if (ImGui::offered(s_.frame_rate != Rate::Original, "Shortest delay (sooner on the screen, may stutter more)", "Frame rate") &&
        ImGui::Checkbox("Shortest delay (sooner on the screen, may stutter more)", &s_.shortest_delay)) changed();
    // `under`: a rate a little below the display's, for one that follows
    // the game's (at its own rate and above, vsync makes frames wait again).
    const auto limit = [&](const char* label, uint32_t* value, std::initializer_list<uint32_t> rates, uint32_t under = 0) {
        std::vector<std::pair<uint32_t, std::string>> choices;
        for (const uint32_t v : rates) choices.emplace_back(v, v ? std::to_string(v) : std::string("No limit"));
        if (under) {
            std::erase_if(choices, [&](const auto& c) { return c.first == under; });
            choices.emplace_back(under, fill(T("{0}, for a display with G-Sync or FreeSync"), {std::to_string(under)}));
        }
        if (pick(label, value, choices, std::to_string(*value))) changed();
    };
    // (The limit counts the game's own frames: with one generated between each two the display gets twice as many.)
    const bool between = s_.fsr3 != platform::Settings::Fsr3::Off && s_.fsr3_fg;
    if (ImGui::offered(s_.frame_rate == Rate::Display || s_.frame_rate == Rate::Unlimited, "Frame rate limit", "Frame rate"))
        limit("Frame rate limit", &s_.frame_limit, {0, 30, 40, 48, 60, 72, 75, 90, 100, 120, 144, 165, 200, 240},
              hz >= 48 ? std::min(uint32_t(hz - hz * hz / 3600.0f), 500u) / (between ? 2 : 1) : 0);
    const bool above = s_.frame_rate != Rate::Original;  // (at 30 there's nothing to save)
    if (ImGui::offered(above, "Limit on battery", "Frame rate")) limit("Limit on battery", &s_.battery_limit, {0, 30, 40, 45, 60, 90, 120});
    if (ImGui::offered(above, "Limit in the background", "Frame rate")) {
        limit("Limit in the background", &s_.unfocused_limit, {0, 15, 30, 60});
        if (s_.pause_unfocused && s_.unfocused_limit) aside("(the game is paused there: \"Pause when another window takes the focus\" is on)");
    }
#if defined(QILIN_IOS) || defined(__ANDROID__)
    if (ImGui::Checkbox("At most 30 frames a second while the device is hot", &s_.cool_when_hot)) changed();
#endif
    if (ImGui::offered(s_.fsr3 != platform::Settings::Fsr3::Off, "FSR 3 frame generation", "Anti-aliasing")) {
        if (ImGui::Checkbox("FSR 3 frame generation", &s_.fsr3_fg)) changed();
        aside("(a frame made between each two; best with vsync)");
    }
    if (ImGui::Checkbox("Frame times (F3)", &s_.performance_overlay)) changed();
#if defined(__ANDROID__)
    if (ImGui::Checkbox("Draw the way round the screen is built", &s_.own_rotation)) changed();
    aside("(less work for the device; untick it if the picture is the wrong way up)");
#endif
}

// How the picture is made as large as the window, and the television's look.
void Menu::scaling_settings() {
    using Scaling = platform::Settings::Scaling;
    using Look = platform::Settings::Look;
    int scaling = int(s_.scaling);
    bool any = false;
    any |= ImGui::RadioButton("Whole multiples (sharpest)", &scaling, int(Scaling::Integer));
    same_line_if_fits(radio_width("Fit (keeps its shape)"));
    any |= ImGui::RadioButton("Fit (keeps its shape)", &scaling, int(Scaling::Fit));
    same_line_if_fits(radio_width("Fill the window"));
    any |= ImGui::RadioButton("Fill the window", &scaling, int(Scaling::Stretch));
    if (any) s_.scaling = Scaling(scaling), changed();
    if (ImGui::Checkbox("Smooth (bilinear; off: sharp pixels)", &s_.smooth)) changed();
    if (s_.look == Look::Crt || (s_.fsr && s_.scaling != Scaling::Integer)) aside("(changes nothing where AMD FSR 1 enlarges, or with the CRT television)");
    if (ImGui::Checkbox("AMD FSR 1 upscaling", &s_.fsr)) changed();
    aside(s_.scaling == Scaling::Integer ? "(not at whole multiples)" : "(where the picture is shown larger than it's drawn)");
    const auto percent = [&](const char* label, uint32_t* value) {
        int v = int(*value);
        if (ImGui::SliderInt(label, &v, 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp)) *value = uint32_t(v), changed();
        picture_setting();
    };
    if (ImGui::offered(s_.fsr || s_.fsr3 != platform::Settings::Fsr3::Off, "FSR sharpness", "AMD FSR 1 upscaling"))  // FSR 1's and FSR 3's
        percent("FSR sharpness", &s_.sharpness);
    int look = int(s_.look);
    any = ImGui::RadioButton("Plain", &look, int(Look::Plain));
    ImGui::SameLine();
    any |= ImGui::RadioButton("CRT television", &look, int(Look::Crt));
    if (any) s_.look = Look(look), changed();
    if (ImGui::offered(s_.look == Look::Crt, "Scanlines", "CRT television")) percent("Scanlines", &s_.scanlines);
    if (ImGui::offered(s_.look == Look::Crt, "Phosphor stripes", "CRT television")) percent("Phosphor stripes", &s_.mask);
}

// Where the HUD's corners are, and how large.
void Menu::hud_settings() {
    using Placement = platform::Settings::HudPlacement;
    static const char* const kPlacement[] = {"Original", "Custom"};
    int placement = int(s_.hud_placement);
    if (ImGui::Combo("HUD placement", &placement, kPlacement, 2)) s_.hud_placement = Placement(placement), changed();
    const auto percent = [&](const char* label, uint32_t* value, int least, int most) {
        int v = int(*value);
        if (ImGui::offered(s_.hud_placement == Placement::Custom, label, "HUD placement") &&
            ImGui::SliderInt(label, &v, least, most, "%d%%", ImGuiSliderFlags_AlwaysClamp)) *value = uint32_t(v), changed();
    };
    percent("Horizontal inset", &s_.hud_inset_x, 0, 25);
    percent("Vertical inset", &s_.hud_inset_y, 0, 25);
    percent("HUD size", &s_.hud_size, 50, 200);
    if (ImGui::Button("Reset to original")) {
        s_.hud_placement = Placement::Original;
        s_.hud_inset_x = s_.hud_inset_y = 0;
        s_.hud_size = 100;
        s_.smooth_hud = false;
        changed();
    }
    if (ImGui::Checkbox("Smooth HUD and text", &s_.smooth_hud)) changed();
    aside("(rounder outlines at a render resolution of 2x and more)");
    remark("The HUD's corners move and change size together; messages in the middle stay as they are.");
    remark("Placement updates when play resumes.");
}

// The controllers, each with the port it plays as (Input's), and what's
// connected but isn't used, with why. `count`: those whose buttons can be set.
void Menu::controller_list(int* count) {
    SDL_JoystickID* ids = SDL_GetJoysticks(nullptr);
    bool unknown = false, others = false;
    if (input_)
        for (uint32_t port = 0; port < platform::Input::kPorts; ++port)
            if (const std::string name = input_->pad_name(port); !name.empty()) {
                const int battery = input_->battery(port);
                if (battery >= 0) ImGui::BulletText("Controller %u: %s, battery %d%%", port + 1, name.c_str(), battery);
                else ImGui::BulletText("Controller %u: %s", port + 1, name.c_str());
                // The game is played with controller 1: another may have taken
                // that place (a virtual one, a wheel's base, one put aside).
                others = others || port > 0;
                if (port > 0 && !input_->one_plays()) {
                    ImGui::PushID(int(port));
                    same_line_if_fits(small_button_width("Make it controller 1"));
                    if (ImGui::Button("Make it controller 1")) input_->make_first(port);
                    ImGui::PopID();
                }
            }
    for (int i = 0; ids && ids[i]; ++i) {
        const char* name = SDL_GetJoystickNameForID(ids[i]);
        if (!name) name = T("A controller");
        if (SDL_IsGamepad(ids[i])) {
            ++*count;
            if (!input_) ImGui::BulletText("%s", name);
            else if (!input_->uses(ids[i])) ImGui::BulletText("%s: not used (the Xbox has four ports)", name);
        } else {
            unknown = true;
            remark(fill(T("{0}: connected, but its buttons aren't known. A gamecontrollerdb.txt with its mapping, in the settings "
                          "file's folder, makes it work."), {name}).c_str());
        }
    }
    SDL_free(ids);
    if (others && input_->one_plays()) remark("Press a button on another one to play with it.");
#if defined(__linux__) && !defined(__ANDROID__)
    if (input_)
        for (const std::string& name : input_->refused_pads())
            remark(fill(T("{0}: connected, but this account may not read it. Install the steam-devices package (or its udev rules), then connect "
                          "it again."), {name}).c_str());
#endif
    // (SDL takes a controller up as its mapping comes: no new start needed.)
    if (unknown && input_ && ImGui::Button("Read gamecontrollerdb.txt again")) {
        const int read = input_->add_mappings(folder_ / "gamecontrollerdb.txt");
        note_ = read < 0 ? T("There is no gamecontrollerdb.txt that can be read in the settings file's folder.")
                         : fill(T("gamecontrollerdb.txt read. Controllers in it for this system: {0}."), {std::to_string(read)});
    }
}

// The first controller's sticks and triggers, as they are (grey) and as the
// game reads them (yellow), the dead zone round the middle: the sliders
// under it could only be judged by going back to play.
void Menu::controller_view() {
    if (!input_ || !menu_imgui::wants_words()) return;
    platform::PadInputs own{};
    platform::PadState read;
    uint32_t port = 0;
    while (port < platform::Input::kPorts && !input_->look(port, &own, &read)) ++port;
    if (port == platform::Input::kPorts) return;
    using namespace platform;
    const float line = ImGui::GetFontSize(), radius = line * 2.4f, gap = line;
    const ImVec2 at = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImU32 edge = IM_COL32(200, 200, 200, 255), grey = IM_COL32(150, 150, 150, 255), yellow = IM_COL32(255, 217, 102, 255);
    const auto stick = [&](float left, Control up, uint32_t zone, const int16_t* thumbs) {
        const ImVec2 c(at.x + left + radius, at.y + radius);
        const auto dot = [&](float x, float y, float size, ImU32 colour) {
            const float length = std::max(1.0f, std::sqrt(x * x + y * y));  // (kept in the circle)
            const ImVec2 place(c.x + x / length * radius, c.y - y / length * radius);
            // (A ring and a dot: grey and yellow alone aren't told apart by everyone.)
            if (colour == grey) dl->AddCircle(place, size, colour, 0, line * 0.12f);
            else dl->AddCircleFilled(place, size, colour);
        };
        dl->AddCircle(c, radius, edge);
        if (zone) dl->AddCircleFilled(c, radius * float(zone) / 100.0f, IM_COL32(120, 60, 60, 160));
        dot(float(own[up + 3] - own[up + 2]) / 32767.0f, float(own[up] - own[up + 1]) / 32767.0f, line * 0.35f, grey);
        dot(float(thumbs[0]) / 32767.0f, float(thumbs[1]) / 32767.0f, line * 0.25f, yellow);
    };
    stick(0, kCtlLeftStickUp, s_.stick_deadzone, &read.thumbs[0]);
    stick(radius * 2 + gap, kCtlRightStickUp, s_.right_stick_deadzone.value_or(s_.stick_deadzone), &read.thumbs[2]);
    const auto trigger = [&](float left, Control c, PadAnalog a) {
        const ImVec2 from(at.x + left, at.y), to(from.x + line, at.y + radius * 2);
        const auto level = [&](float v) { return to.y - (to.y - from.y) * std::clamp(v, 0.0f, 1.0f); };
        dl->AddRectFilled(ImVec2(from.x, level(float(own[c]) / 32767.0f)), ImVec2(from.x + line * 0.5f, to.y), grey);
        dl->AddRectFilled(ImVec2(from.x + line * 0.5f, level(float(read.analog[a]) / 255.0f)), to, yellow);
        dl->AddRect(from, to, edge);
    };
    trigger((radius * 2 + gap) * 2, kCtlLeftTrigger, kPadLeftTrigger);
    trigger((radius * 2 + gap) * 2 + line * 2, kCtlRightTrigger, kPadRightTrigger);
    ImGui::Dummy(ImVec2((radius * 2 + gap) * 2 + line * 3, radius * 2));
    std::string pressed;
    for (uint32_t input = 0; input < kPadInputCount; ++input)
        if (own[input] >= 16384) pressed += (pressed.empty() ? "" : ", ") + pad_label(Control(input));
    remark("Sticks and triggers: grey (a ring, or the left half) as they are, yellow (a dot, or the right half) as the game reads them.");
    remark(pressed.empty() ? "Pressed: nothing" : fill(T("Pressed: {0}"), {pressed}).c_str());
}

// "Outer dead zone from the sticks' edges", while its six seconds run: the
// shorter stick of controller 1 decides, one not turned round doesn't count.
// (Only looked at while its page is up: left for a second, it is given up, or
// the little seen before that was judged on coming back.)
void Menu::measure_reach() {
    using namespace platform;
    if (!reach_until_ || !input_) return;
    const uint64_t now = SDL_GetTicks();
    if (now - std::exchange(reach_seen_, now) > 1000) {
        reach_until_ = 0;
        return;
    }
    PadInputs own{};
    if (input_->look(input_->first_port(), &own, nullptr))
        for (size_t k = 0; k < reach_.size(); ++k) {
            const uint32_t up = k ? kCtlRightStickUp : kCtlLeftStickUp;  // (each up, down, left, right)
            reach_[k].look(float(own[up + 3] - own[up + 2]) / 32767.0f, float(own[up] - own[up + 1]) / 32767.0f);
        }
    if (now < reach_until_) return;
    reach_until_ = 0;
    float least = 0;
    for (const StickReach& r : reach_)
        if (const float reached = r.least(); reached > 0 && (least <= 0 || reached < least)) least = reached;
    if (least <= 0) {
        note_ = T("Neither stick went all the way round: choose this again and turn them along their edges.");
        return;
    }
    s_.stick_outer = outer_for(least);
    changed();
    note_ = fill(T("The sticks reach {0}%: the outer dead zone is {1}% now."), {std::to_string(std::min(int(least * 100.0f + 0.01f), 100)), std::to_string(s_.stick_outer)});
}

void Menu::pad_input_choice(const char* label, platform::Control* input) {
    using namespace platform;
    if (!ImGui::BeginCombo(label, pad_label(*input).c_str())) return;
    for (uint32_t c = 0; c <= kPadInputCount; ++c) {  // none first
        const Control choice = c ? Control(c - 1) : kControlCount;
        if ((c && choice == kControlCount) || (choice < kControlCount && !can_hold(choice))) continue;  // (not a stick's directions)
        ImGui::PushID(int(c));
        if (::ImGui::Selectable(pad_label(choice).c_str(), *input == choice)) *input = choice, changed();
        ImGui::PopID();
    }
    ImGui::EndCombo();
}

void Menu::controls_page() {
    ImGui::SeparatorText("Controllers");
    int n = 0;
    controller_list(&n);
    // (One read through Windows' XInput, which SDL didn't list, was left out:
    // "None connected" with a controller in the hand, and its buttons couldn't be set.)
    for (uint32_t port = 0; port < direct_there_.size(); ++port)
        if (direct_there_[port]) ImGui::BulletText("Controller %u (read through Windows' XInput)", port + 1);
    n += int(direct_count());
    if (n == 0) ImGui::TextDisabled("None connected: the keyboard plays controller 1.");
    if (ImGui::Checkbox("Pause when a controller is disconnected", &s_.pause_controller_lost)) changed();
    if (ImGui::Checkbox("The controller in your hands plays", &s_.any_controller)) changed();
    if (s_.any_controller && s_.frame_rate == platform::Settings::FrameRate::Original) aside("(not with the console's frame rate)");
    if (ImGui::Checkbox("All controllers play as controller 1", &s_.shared_controllers)) changed();
#if defined(QILIN_IOS) || defined(__ANDROID__)
    if (ImGui::Checkbox("Pause for a call, and when the headphones are unplugged", &s_.pause_phone)) changed();
#endif
#if defined(QILIN_IOS)
    {
        static constexpr const char* kShown[] = {"While no controller or keyboard is connected", "Always", "Never"};
        int shown = int(s_.touch_controls);
        if (ImGui::Combo("On-screen controls", &shown, kShown, 3)) s_.touch_controls = platform::Settings::TouchShown(uint8_t(shown)), changed();
        if (s_.touch_controls != platform::Settings::TouchShown::Never) {
            const auto slider = [&](const char* name, uint32_t* value, int least, int most) {
                int now = int(*value);
                if (ImGui::SliderInt(name, &now, least, most, "%d%%", ImGuiSliderFlags_AlwaysClamp)) *value = uint32_t(now), changed();
            };
            slider("Size of the on-screen controls", &s_.touch_size, 50, 200);
            slider("Opacity of the on-screen controls", &s_.touch_opacity, 10, 100);
            slider("Height of the on-screen controls", &s_.touch_height, 0, 100);
        }
    }
#endif
#if defined(__ANDROID__)
    if (ImGui::Button("Arrange the on-screen controls")) platform::tell_phone(platform::PhoneMessage::Arrange);
#endif
    if (ImGui::Checkbox("Rumble", &s_.rumble)) changed();
    if (s_.rumble && input_ && n > 0) {
        ImGui::SameLine();
        if (ImGui::Button("Try it")) input_->test_rumble();
    }
    const auto slider = [&](const char* label, uint32_t value, uint32_t least, uint32_t most, auto set) {
        int v = int(value);
        if (ImGui::SliderInt(label, &v, int(least), int(most), "%d%%", ImGuiSliderFlags_AlwaysClamp)) set(uint32_t(v)), changed();
    };
    if (ImGui::offered(s_.rumble, "Rumble strength", "Rumble")) slider("Rumble strength", s_.rumble_strength, 0, 100, [&](uint32_t v) { s_.rumble_strength = v; });
    if (ImGui::Checkbox("Holding Back for a second opens this menu", &s_.menu_hold)) changed();
    if (ImGui::Checkbox("The game's button pictures show my own", &s_.own_buttons)) changed();

    if (ImGui::Fold("Sticks and triggers", "controls.stick_deadzone,controls.right_stick_deadzone,controls.stick_outer,controls.stick_curve,controls.trigger_deadzone,controls.trigger_full,controls.stick_direct,controls.dpad_walks")) {
        slider("Stick dead zone", s_.stick_deadzone, 0, 50, [&](uint32_t v) { s_.stick_deadzone = v; });
        aside("(0: the game's own only)");
        if (n > 0 && input_ && ImGui::Button("Dead zone from the sticks at rest")) {
            const uint32_t rest = input_->sticks_rest_at();
            if (rest > 45) {
                note_ = T("A stick is being pushed: let go of both, then choose this again.");
            } else {
                s_.stick_deadzone = rest > 1 ? rest + 3 : 0;  // (a little more than it is now: it doesn't rest at the same place each time)
                s_.right_stick_deadzone.reset();
                changed();
                note_ = fill(T("The sticks rest {0}% from the middle: the dead zone is {1}% now."),
                             {std::to_string(rest), std::to_string(s_.stick_deadzone)});
            }
        }
        controller_view();
        bool own = s_.right_stick_deadzone.has_value();
        if (ImGui::Checkbox("The right stick has its own dead zone", &own))
            s_.right_stick_deadzone = own ? std::optional<uint32_t>(s_.stick_deadzone) : std::nullopt, changed();
        if (ImGui::offered(s_.right_stick_deadzone.has_value(), "Right stick dead zone", "The right stick has its own dead zone"))
            slider("Right stick dead zone", s_.right_stick_deadzone.value_or(0), 0, 50, [&](uint32_t v) { s_.right_stick_deadzone = v; });
        slider("Stick outer dead zone", s_.stick_outer, 0, 30, [&](uint32_t v) { s_.stick_outer = v; });
        if (n > 0 && input_ && !reach_until_ && ImGui::Button("Outer dead zone from the sticks' edges")) {
            reach_ = {}, reach_seen_ = SDL_GetTicks(), reach_until_ = reach_seen_ + 6000;
            note_ = T("Turn both sticks round their edges, slowly, for six seconds.");
        }
        measure_reach();
        slider("Stick curve", s_.stick_curve, 50, 200, [&](uint32_t v) { s_.stick_curve = v; });
        slider("Trigger dead zone", s_.trigger_deadzone, 0, 50, [&](uint32_t v) { s_.trigger_deadzone = v; });
        slider("Trigger fully pressed at", s_.trigger_full, 10, 100, [&](uint32_t v) { s_.trigger_full = v; });
        if (ImGui::Checkbox("Sticks without the game's own dead zone", &s_.stick_direct)) changed();
        if (ImGui::Checkbox("The D-pad walks too", &s_.dpad_walks)) changed();
    }
    if (ImGui::Fold("Light and triggers (some controllers)", "controls.light_bar,controls.trigger_rumble,controls.trigger_resistance")) {
        if (ImGui::Checkbox("The controller's light shows Cooper's health", &s_.light_bar)) changed();
        aside(play_tools ? "(PlayStation 4 and 5)" : "(not with the Japan/Asia disc)");
        if (ImGui::offered(s_.rumble, "Rumble in the triggers", "Rumble")) {
            slider("Rumble in the triggers", s_.trigger_rumble, 0, 100, [&](uint32_t v) { s_.trigger_rumble = v; });
            aside("(Xbox One and later)");
        }
        slider("Resistance of the triggers", s_.trigger_resistance, 0, 100, [&](uint32_t v) { s_.trigger_resistance = v; });
        aside("(DualSense)");
    }
    if (ImGui::Fold("For one hand, or a hand that trembles", "controls.stick_shift,controls.stick_shift_stays,controls.stick_keep,controls.shortest_press,controls.ignore_repeats,controls.steady_sticks")) {
        pad_input_choice("Held: the left stick is the right one", &s_.stick_shift);
        if (ImGui::offered(s_.stick_shift != platform::kControlCount, "One press changes it over, the next back", "Held: the left stick is the right one") &&
            ImGui::Checkbox("One press changes it over, the next back", &s_.stick_shift_stays)) changed();
        pad_input_choice("Keeps the left stick pushed until pressed again", &s_.stick_keep);
        // One button on two of these does both at once.
        const bool gyro_held = s_.gyro != platform::Settings::Gyro::Off;
        for (const auto& [one, other] : {std::pair{s_.stick_shift, s_.stick_keep}, {s_.stick_shift, gyro_held ? s_.gyro_button : platform::kControlCount},
                                         {s_.stick_keep, gyro_held ? s_.gyro_button : platform::kControlCount}})
            if (one != platform::kControlCount && one == other)
                remark(fill(T("{0} is chosen for two of these at once: it does both."), {pad_label(one)}).c_str());
        const auto wait = [&](const char* label, uint32_t* value, int most) {
            int v = int(*value);
            if (ImGui::SliderInt(label, &v, 0, most, "%d ms", ImGuiSliderFlags_AlwaysClamp)) *value = uint32_t(v), changed();
        };
        wait("A button counts once held for", &s_.shortest_press, 500);
        wait("Pressed again too soon doesn't count, within", &s_.ignore_repeats, 1000);
        slider("Steadier sticks", s_.steady_sticks, 0, 100, [&](uint32_t v) { s_.steady_sticks = v; });
    }
    if (ImGui::Fold("Turning the controller (gyroscope)", "controls.gyro*")) {
        using Gyro = platform::Settings::Gyro;
        static const char* const kGyro[] = {"Off", "Right stick", "Left stick"};
        int gyro = int(s_.gyro);
        if (ImGui::Combo("Turning the controller moves", &gyro, kGyro, 3)) s_.gyro = Gyro(uint8_t(gyro)), changed();
        aside("(controllers with a gyroscope)");
        if (ImGui::offered(s_.gyro != Gyro::Off, "Turning speed", "Turning the controller moves"))
            slider("Turning speed", s_.gyro_speed, 10, 400, [&](uint32_t v) { s_.gyro_speed = v; });
        if (ImGui::offered(s_.gyro != Gyro::Off, "Only while held", "Turning the controller moves")) {
            pad_input_choice("Only while held", &s_.gyro_button);
            aside("(None: always)");
        }
    }
    ImGui::SeparatorText("Mouse");
    // (With the Japan/Asia disc nothing it sets up works: no camera, no button that fights.)
    if (play_tools && ImGui::Button("Play with keyboard and mouse")) {
        platform::play_with_mouse(s_, folder_);
        capture_ = capture_pad_ = -1;
        changed();
        note_ = platform::plays_with_mouse(s_) ? T("The mouse turns the camera, its left button fights and its right one uses things. The same button again puts your keys back.")
                                               : T("Your keys are as they were.");
    }
    if (ImGui::Checkbox("The mouse turns the camera", &s_.mouse_camera)) changed();
    if (s_.mouse_camera && !mouse_turns_camera(s_)) aside("(not with the console's frame rate)");
    else if (s_.mouse_camera && !play_tools) aside("(with the Japan/Asia disc it moves the right stick instead)");
    if (ImGui::offered(s_.mouse_camera, "Turn it the other way", "The mouse turns the camera") &&
        ImGui::Checkbox("Turn it the other way", &s_.mouse_invert)) changed();
    if (ImGui::Checkbox("The mouse works the game's menus", &s_.mouse_menus)) changed();
    if (s_.mouse_menus && (!play_tools || !mouse_works_menus(s_))) aside(play_tools ? "(not with the console's frame rate)" : "(not with the Japan/Asia disc)");
    if (ImGui::Checkbox("The mouse moves the right stick", &s_.mouse_stick)) changed();
    if (ImGui::offered(s_.mouse_stick || s_.mouse_camera, "Mouse speed", "The mouse turns the camera"))
        slider("Mouse speed", s_.mouse_speed, 10, 400, [&](uint32_t v) { s_.mouse_speed = v; });
    ImGui::SeparatorText("Keys and buttons");
    if (menu_imgui::g_state.changed_only) {  // (the whole table for a key or two would hide the rest found)
        if (menu_imgui::wants("Keys and buttons", "")) remark("Some keys or buttons aren't the default ones.");
        return;
    }
    ImGui::TextWrapped("Controllers use the Xbox controller's layout (Black and White are the shoulder buttons). "
                       "The keyboard is controller 1; choose Add to give a control another key or mouse button, or choose a key to remove it. "
                       "Choose a control's controller button (a click, or A on a controller), then press the button, trigger or "
                       "stick direction to use for it.");
    remark("Back and Start are View and Menu on newer Xbox controllers, Create (or Share) and Options on PlayStation's, "
           "- and + on Nintendo's.");
    // A key on two controls (a hand edit; the menu moves a key it's given)
    // presses both: said here, not only in the log.
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 0.85f, 0.4f, 1));
    for (const auto& [key, controls] : platform::shared_key_list(s_)) {
        std::string names;
        for (const platform::Control c : controls) names += (names.empty() ? "" : ", ") + std::string(T(platform::control_label(c)));
        ImGui::TextWrapped("%s", fill(T("{0} presses all of these: {1} (choose it under one of them to remove it there)."),
                                      {key_label(key), names}).c_str());
    }
    ImGui::PopStyleColor();
    {
        // Whole layouts in one press; what was there comes back with Undo.
        static constexpr std::pair<const char*, platform::KeyLayout> kLayouts[] = {
            {"The default keys", platform::KeyLayout::Default}, {"Keys without a number pad", platform::KeyLayout::NoKeypad},
            {"Keys for moving with the arrows", platform::KeyLayout::LeftHanded}, {"Keys with the mouse", platform::KeyLayout::Mouse}};
        for (size_t k = 0; k < std::size(kLayouts); ++k) {
            if (k) same_line_if_fits(small_button_width(kLayouts[k].first));
            if (ImGui::Button(kLayouts[k].first)) {
                platform::apply_key_layout(s_, kLayouts[k].second);
                capture_ = capture_pad_ = -1;
                changed();
                note_ = T("The keys below are changed. \"Undo this visit's changes\" brings yours back.");
            }
        }
        static constexpr std::pair<const char*, platform::PadChange> kChanges[] = {
            {"Swap the sticks", platform::PadChange::SwapSticks}, {"Swap A with B, X with Y", platform::PadChange::SwapFaces},
            {"Invert the right stick up and down", platform::PadChange::InvertRightY},
            {"Invert the right stick left and right", platform::PadChange::InvertRightX}};
        const auto pad_changed = [&] {
            capture_ = capture_pad_ = -1;
            changed();
            note_ = T("The controller's column below is changed. The same button again changes it back.");
        };
        for (size_t k = 0; k < std::size(kChanges); ++k) {
            if (k) same_line_if_fits(small_button_width(kChanges[k].first));
            if (ImGui::Button(kChanges[k].first)) {
                platform::change_pad(pad_map(), kChanges[k].second);
                pad_changed();
            }
        }
        if (play_tools) {  // (with the Japan/Asia disc no button would fight in the stick's place)
            same_line_if_fits(small_button_width("Turn the camera with the right stick"));
            if (ImGui::Button("Turn the camera with the right stick")) platform::turn_with_stick(s_, pad_map()), pad_changed();
        }
    }
    // The layout below for controller 1's kind only: another kind (a Nintendo
    // one, whose letters are placed otherwise) keeps the one for all.
    if (const std::string kind = input_ ? input_->pad_kind(input_->first_port()) : std::string(); !kind.empty()) {
        bool own = s_.own_pads.contains(kind);
        if (ImGui::Checkbox("This kind of controller has its own buttons", &own)) {
            if (own) s_.own_pads[kind] = s_.pad;
            else platform::forget_own_pad(s_, kind);
            capture_ = capture_pad_ = -1;
            changed();
        }
        aside(input_->pad_name(input_->first_port()).c_str());
    }
    if (ImGui::BeginTable("keys", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH)) {
        ImGui::TableSetupColumn("Control", ImGuiTableColumnFlags_WidthFixed, ImGui::GetContentRegionAvail().x * 0.22f);
        ImGui::TableSetupColumn("Keys");
        ImGui::TableSetupColumn("Controller", ImGuiTableColumnFlags_WidthFixed, ImGui::GetContentRegionAvail().x * 0.26f);
        ImGui::TableSetupColumn("While held", ImGuiTableColumnFlags_WidthFixed, ImGui::GetContentRegionAvail().x * 0.2f);
        ImGui::TableHeadersRow();
        for (uint32_t c = 0; c < kKeyRows; ++c) {  // (the last two: the walk and the fighting keys)
            const char* const control = key_row(c);
            menu_imgui::g_state.row = T(control);  // (read aloud before each cell)
            ImGui::PushID(int(c));
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::PushTextWrapPos(0.0f);
            ImGui::TextUnformatted(control);
            ImGui::PopTextWrapPos();
            ImGui::TableSetColumnIndex(1);
            auto& list = key_list(c);
            for (size_t k = 0; k < list.size(); ++k) {
                ImGui::PushID(int(k));
                // Chosen (a click, Enter, or the controller's A) or right-clicked: removed. Right-click
                // alone left a player on the keyboard or a controller no way to take a key off.
                // Shown as the keyboard's layout names the key (AZERTY's "Z"
                // for the key saved by its US position, "W"); saved as before.
                const std::string shown = key_label(list[k]);
                if (k) same_line_if_fits(small_button_width(shown.c_str()));  // (else under it: past the column they couldn't be reached)
                const bool chosen = ImGui::SmallButton((shown + "##key").c_str());
                menu_imgui::aloud(shown, T("remove this key"));
                ImGui::SetItemTooltip("%s", fill(T("Remove {0} from {1}"), {shown, T(control)}).c_str());
                if (chosen || ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
                    list.erase(list.begin() + long(k));
                    changed();
                    ImGui::PopID();
                    break;
                }
                ImGui::PopID();
            }
            if (!list.empty()) same_line_if_fits(small_button_width(capture_ == int(c) ? "Press a key or mouse button (Esc: cancel)" : "Add"));
            if (capture_ == int(c)) {
                ImGui::TextColored(ImVec4(1, 0.85f, 0.4f, 1), "Press a key or mouse button (Esc: cancel)");
            } else if (ImGui::SmallButton("Add")) {
                capture_ = int(c);
                capture_pad_ = -1;
                capture_until_ = SDL_GetTicks() + reading_ms(5000);
                note_.clear();
            }
            if (c >= platform::kControlCount) {
                ImGui::TableSetColumnIndex(2);
                if (c == platform::kControlCount) remark("(held: the left stick half way)");
                else remark(play_tools ? "(a controller's button for it: on the Comfort page)" : "(not with the Japan/Asia disc)");
                ImGui::PopID();
                continue;
            }
            ImGui::TableSetColumnIndex(3);
            if (platform::can_hold(platform::Control(c))) {
                static constexpr const char* kHolds[] = {"Pressed", "Stays on", "Repeats"};
                int hold = int(s_.hold[c]);
                // (Named apart from its words, which change under the player's place.)
                ImGui::PushID("hold");
                if (::ImGui::Selectable((menu_imgui::fitted(T(kHolds[hold]), ImGui::GetContentRegionAvail().x) + "###hold").c_str())) s_.hold[c] = platform::Hold((hold + 1) % 3), changed();
                menu_imgui::aloud(T("While held"), T(kHolds[int(s_.hold[c])]));
                ImGui::PopID();
            }
            ImGui::TableSetColumnIndex(2);
            if (capture_pad_ == int(c)) {
                ImGui::TextColored(ImVec4(1, 0.85f, 0.4f, 1), pad_armed_ ? "Press a button (Esc: cancel)" : "Let go of the controller");
            } else if (menu_imgui::low_button((menu_imgui::fitted(pad_label(pad_map()[c]), ImGui::GetContentRegionAvail().x - menu_imgui::beside_words()) + "###pad").c_str())) {
                if (n == 0) {
                    // Nothing could be pressed: said, rather than five seconds' wait for it.
                    note_ = T("No controller is listed above: connect one first (its buttons are set by pressing them).");
                } else {
                    capture_pad_ = int(c);
                    pad_armed_ = false;
                    capture_ = -1;
                    capture_until_ = SDL_GetTicks() + reading_ms(5000);
                    note_.clear();
                }
            }
            if (capture_pad_ != int(c)) menu_imgui::aloud(T("Controller"), pad_label(pad_map()[c]));
            ImGui::PopID();
        }
        menu_imgui::g_state.row.clear();
        ImGui::EndTable();
        remark("While held: choose it to change between Pressed (as it is), Stays on (pressed once, on until pressed again) and Repeats "
               "(pressed over and over).");
    }
    if (ImGui::Button("Default keys and buttons")) {
        platform::default_keys_and_buttons(s_, folder_);
        capture_ = capture_pad_ = -1;
        note_.clear();
        changed();
    }
}

// What a player may want beside the game itself (host/play_tools.cpp): the
// scene they are in, books and goals, times and medals. Its settings are
// default_extras'.
void Menu::extras_page() {
    if (!play_tools) return;
    ImGui::SeparatorText("While playing");
    if (ImGui::Button("Start this scene again")) ImGui::OpenPopup("Start this scene again?");
    if (ImGui::BeginPopupModal("Start this scene again?", nullptr,
                               ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove)) {
        ImGui::PushTextWrapPos(std::min(ImGui::GetFontSize() * 45.0f, ImGui::GetMainViewport()->WorkSize.x * 0.85f));
        ImGui::TextUnformatted("What was done here since the scene began is lost, as after a defeat.");
        ImGui::PopTextWrapPos();
        if (ImGui::Button("Keep playing") || ImGui::IsKeyPressed(ImGuiKey_Escape, false) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false))
            ImGui::CloseCurrentPopup();
        ImGui::SetItemDefaultFocus();  // (the controller's first press keeps playing)
        ImGui::SameLine();
        if (ImGui::Button("Start again")) {
            ImGui::CloseCurrentPopup();
            again_ = close_asked_ = true;
        }
        ImGui::EndPopup();
    }
    same_line_if_fits(ImGui::CalcTextSize(T("Photo mode")).x + 2 * ImGui::GetStyle().FramePadding.x);
    if (ImGui::Button("Photo mode")) photo_asked_ = !photo_on_, close_asked_ = true;  // (on already: on with it)
    if (ImGui::FoldedList("What this room asks")) rules_list();
    if (last_messages && ImGui::FoldedList("The game's last messages")) {
        const auto messages = last_messages();
        if (messages.empty()) remark("None since the game started.");
        for (const std::string& m : messages) menu_imgui::Reading(plain_letters(m));
    }
    if (ImGui::Checkbox("Play the story as Amber", &s_.play_as_amber)) changed();
    if (s_.play_as_amber) aside(s_.frame_rate == platform::Settings::FrameRate::Original ? "(not at 30 frames a second, the original)" : "(from the next scene on)");
    if (ImGui::Checkbox("Other ghouls in the rooms", &s_.other_ghouls)) changed();
    if (s_.other_ghouls) {
        aside(s_.frame_rate == platform::Settings::FrameRate::Original ? "(not at 30 frames a second, the original)" : "(from the room after the next on)");
        int mansion = int(s_.mansion);
        const auto pick = [&](int number) { s_.mansion = uint32_t(std::clamp(number, 1, 999)), changed(); };
        if (ImGui::SliderInt("Number of the mansion", &mansion, 1, 999, "%d", ImGuiSliderFlags_AlwaysClamp)) pick(mansion);
        if (ImGui::Button("One lower")) pick(int(s_.mansion) - 1);
        same_line_if_fits(ImGui::CalcTextSize(T("One higher")).x + 2 * ImGui::GetStyle().FramePadding.x);
        if (ImGui::Button("One higher")) pick(int(s_.mansion) + 1);
        same_line_if_fits(ImGui::CalcTextSize(T("Roll a new number")).x + 2 * ImGui::GetStyle().FramePadding.x);
        if (ImGui::Button("Roll a new number")) pick(1 + int(std::random_device()() % 999));
    }
    ImGui::SeparatorText("Books and goals");
    if (ImGui::FoldedList("Bonus books found")) books_list();
    if (ImGui::Checkbox("Show the scene's bonus book", &s_.show_book)) changed();
    if (ImGui::Checkbox("Goals to reach", &s_.goals)) changed();
    if (s_.goals && goals && ImGui::FoldedList("The goals")) goals_list();
    ImGui::SeparatorText("Times and medals");
    if (ImGui::Checkbox("Clock for each scene", &s_.scene_clock)) changed();
    if (s_.scene_clock && scene_times) best_times();
    run_section();
    if (ImGui::Checkbox("Medal in reach in challenges", &s_.medal_in_reach)) changed();
}

// What the locked room the player is in asks, as the menu was opened.
void Menu::rules_list() {
    if (rules_.empty()) remark("Nothing now. A room asks something while its doors are locked.");
    for (const RoomRule& rule : rules_) menu_imgui::Reading(rule_words(rule));
    if (std::ranges::any_of(rules_, room_rule_forbids)) remark("Breaking a rule or running out of time brings the Grim Reaper.");
}

// The best time for each scene, and all of them forgotten.
void Menu::best_times() {
    const auto times = scene_times();
    if (times.empty()) {
        if (!menu_imgui::g_state.finding()) remark("No best times yet: a scene counts when it is played from its start to its end.");
        return;
    }
    if (!ImGui::FoldedList("Best times")) return;
    for (const auto& [scene, time] : times) {
        const auto [chapter, number] = chapter_and_scene(scene);
        ImGui::TextUnformatted(fill(T(time.helped ? "Chapter {0}, scene {1}: {2}, with help" : "Chapter {0}, scene {1}: {2}"), {chapter, number, clock_words(time.ms)}).c_str());
    }
    if (!times_forgotten_) {
        if (ImGui::Button("Forget these times")) times_forgotten_ = true;
    } else if (ImGui::Button("Yes, forget them all")) {
        times_forgotten_ = false;
        if (forget_times && !forget_times()) note_ = T("The best times couldn't be removed.");
    }
}

// Every goal: reached, and when, or how far the player is.
void Menu::goals_list() {
    const std::vector<GoalShown> list = goals();
    ImGui::TextUnformatted(fill(T("{0} of {1} goals reached."), {std::to_string(std::ranges::count_if(list, &GoalShown::reached)), std::to_string(list.size())}).c_str());
    remark("They are kept on this device, for all its saved games together.");
    for (const GoalShown& shown : list) {
        const Goal& goal = *shown.goal;
        if (goal.group) ImGui::SeparatorText(goal.group);
        std::string line = std::string(shown.reached ? "[x] " : "[  ] ") + T(goal.name) + " - " + T(goal.what);
        if (shown.reached) line += " " + (shown.when.empty() ? std::string(T("Reached before.")) : fill(T("Reached on {0}."), {shown.when}));
        else if (goal.needs > 1) line += " " + fill(T("So far: {0} of {1}."), {std::to_string(shown.have), std::to_string(goal.needs)});
        if (const char* fair = shown.reached ? nullptr : fair_words(goal.fair)) line += std::string(" ") + T(fair);
        menu_imgui::Reading(line);
    }
}

// How many of the story's bonus books are found, and in which scenes one still is.
void Menu::books_list() {
    if (books_.empty()) return remark("Shown once a saved game is chosen.");
    uint32_t found = 0;
    for (const ChapterBooks& b : books_) found += b.found();
    ImGui::TextUnformatted(fill(T("{0} of {1} found. Every five open a bonus challenge."), {std::to_string(found), std::to_string(kBooks)}).c_str());
    for (const ChapterBooks& b : books_) {
        std::string scenes;
        for (const uint32_t scene : b.missing) scenes += (scenes.empty() ? "" : ", ") + std::to_string(scene);
        const std::string line = b.missing.empty() ? fill(T("Chapter {0}: all found"), {b.chapter.name})
                                                   : fill(T("Chapter {0}: {1} of {2}, missing in scene {3}"),
                                                          {b.chapter.name, std::to_string(b.found()), std::to_string(b.chapter.scenes), scenes});
        ImGui::TextWrapped("%s", line.c_str());
    }
}

void Menu::game_page() {
    ImGui::SeparatorText("Sound");
    int volume = int(s_.volume);
    if (ImGui::SliderInt("Volume", &volume, 0, 200, "%d%%", ImGuiSliderFlags_AlwaysClamp)) s_.volume = uint32_t(volume), changed();
    if (s_.volume > 100) remark("Louder than the console: the loudest moments are held back so they don't distort.");
    mute_settings();
    for (const auto& [label, value] : {std::pair{"Music", &s_.music_volume}, {"Effects", &s_.effects_volume}, {"Voices", &s_.speech_volume},
                                      {"Movies and cutscenes", &s_.movie_volume}}) {
        int part = int(*value);
        if (ImGui::SliderInt(label, &part, 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp)) *value = uint32_t(part), changed();
    }
    // (What each sound is, is read from the game's own lists, which aren't known there: dsound.cpp, listener_gain.)
    if (!play_tools) remark("With the Japan/Asia disc, Effects changes the voices too, and Movies and cutscenes only the films.");
    if (ImGui::Checkbox("Night mode (quiet sounds louder, loud ones quieter)", &s_.night_mode)) changed();
    if (ImGui::Checkbox("Headphones (speaker sounds as from a room)", &s_.headphones)) changed();
    // (The device's own layout is the usual setting, and many a headset says it has six or eight speakers.)
    if (s_.headphones && (s_.channels == 6 || (!s_.channels && sound_now && sound_now().channels >= 4))) remark("Headphones takes effect with stereo output.");
    if (ImGui::Checkbox("Mute when another window has the focus", &s_.mute_unfocused)) changed();
    if (ImGui::Fold("Speakers and sound device", "sound.balance,sound.delay,sound.channels,sound.device,sound.mono")) speaker_settings();

    ImGui::SeparatorText("Language");
    pick<uint32_t>("Language (from the next start)", &s_.language, [&] {
        std::vector<std::pair<uint32_t, std::string>> spoken;
        for (const Language& l : kLanguages)
            if (s_.supports_language(l.value)) spoken.emplace_back(l.value, l.name);
        return spoken;
    }(), "English");

    ImGui::SeparatorText("This menu");
    {
        // Its own language, at once: by default the game's.
        std::vector<std::pair<uint32_t, std::string>> spoken = {{0, "The game's language"}};
        for (const Language& l : kLanguages)
            if (l.value == 1 || (l.value >= 3 && l.value <= 6)) spoken.emplace_back(l.value, l.name);
        if (pick("Menu language", &s_.menu_language, spoken, "The game's language")) changed();
        static const std::vector<std::pair<uint32_t, std::string>> kSizes = {{75, "75%"}, {100, "100%"}, {125, "125%"}, {150, "150%"}, {175, "175%"}, {200, "200%"}};
        if (pick("Menu text size", &s_.menu_text_size, kSizes, std::to_string(s_.menu_text_size) + "%")) changed();
        if (menu_text_held_) aside("(this window has no room for larger text)");
        if (ImGui::Checkbox("High contrast menu", &s_.menu_contrast)) changed();
        remark("How to work it: at the foot of the How to play page. Read aloud: on the Comfort page.");
    }

    ImGui::SeparatorText("Profiles");
    kept_settings();
    saves_section();
    mods_section();
    about_section();
}

// Which speakers and device, and how the sound is made for them.
void Menu::speaker_settings() {
    if (test_sound && ImGui::Button("Test the speakers")) test_sound();
    static const char* kChannels[] = {"The device's own (5.1 where it has six speakers)", "Stereo", "5.1"};
    int channels = s_.channels == 2 ? 1 : s_.channels == 6 ? 2 : 0;
    if (ImGui::Combo("Sound output", &channels, kChannels, 3)) s_.channels = channels == 1 ? 2 : channels == 2 ? 6 : 0, changed();
    // The speakers follow at once; the console's own setting (stereo or
    // surround) the game reads only as it starts.
    if (s_.channels != channels_at_start_) remark("The game places its sounds for the new speakers from the next start.");
    // The playback device: the system's default (followed when it changes:
    // a controller with a headset socket, a streaming app or a monitor can
    // take the default over while the game runs), or one by name.
    // A chosen device that isn't there now (unplugged, renamed) is said so:
    // the sound goes to the system's default meanwhile (audio_out.cpp).
    const bool missing = !s_.sound_device.empty() &&
                         std::ranges::find(sound_devices_, s_.sound_device) == sound_devices_.end();
    const std::string device_label = s_.sound_device.empty() ? std::string("The system's default")
                                     : missing ? s_.sound_device + " " + T("(not connected: the system's default plays)")
                                               : s_.sound_device;
    if (ImGui::BeginCombo("Sound device", device_label.c_str())) {
        if (ImGui::IsWindowAppearing()) sound_devices_ = platform::AudioOut::playback_devices();
        if (ImGui::Selectable("The system's default", s_.sound_device.empty())) s_.sound_device.clear(), changed();
        for (const std::string& name : sound_devices_)
            if (ImGui::Selectable(name.c_str(), s_.sound_device == name)) s_.sound_device = name, changed();
        ImGui::EndCombo();
    }
    if (sound_now) {
        // Said here, since nothing else tells a device that's gone, or a computer too slow, from a quiet game.
        const SoundNow now = sound_now();
        if (now.device.empty()) {
            remark("No sound device is playing: it's tried again until one does.");
        } else {
            const auto known = [](uint32_t x) { return x ? std::to_string(x) : std::string("?"); };
            const std::string line = fill(T("Playing on {0}: {1} Hz, speakers: {2}. Kept ready: {3} ms. Times the sound ran out: {4}."),
                                          {now.device, known(now.rate), known(now.channels), std::to_string(now.kept_ms), std::to_string(now.ran_dry)});
            remark(line.c_str());
        }
    }
    if (ImGui::Checkbox("Mono (the same in both ears)", &s_.mono)) changed();
    int balance = s_.balance;
    if (ImGui::SliderInt("Balance (left to right)", &balance, -100, 100, "%d", ImGuiSliderFlags_AlwaysClamp)) s_.balance = balance, changed();
    int delay = int(s_.sound_delay);
    if (ImGui::SliderInt("Sound kept ready", &delay, 20, 200, "%d ms", ImGuiSliderFlags_AlwaysClamp)) s_.sound_delay = uint32_t(delay), changed();
    remark("Less for a shorter delay; more if the sound breaks up. 60 ms is the usual.");
}

void Menu::about_section() {
    ImGui::SeparatorText("About");
    ImGui::TextWrapped("Grabbed by the Ghoulies QilinRecomp %s: a static recompilation, the game's own code compiled for this computer.",
                       QILIN_VERSION);
    ImGui::TextWrapped("Graphics: Vulkan. Window, sound and input: SDL3 (zlib). Menu: Dear ImGui (MIT).");
    ImGui::TextWrapped("Settings file: %s", qilin::utf8_path(platform::settings_file(folder_)).c_str());
#if !defined(QILIN_IOS) && !defined(__ANDROID__)
    if (ImGui::Button("Open the data folder") && !SDL_OpenURL(folder_url(folder_).c_str()))
        note_ = T("The system couldn't open the folder.");
    same_line_if_fits(small_button_width("Copy details for a report"));
#endif
    if (ImGui::Button("Copy details for a report")) {
        // The program, the computer and the settings that aren't the
        // defaults. No names of folders or of the player's own devices.
        std::string text = std::string("Grabbed by the Ghoulies QilinRecomp ") + QILIN_VERSION + "\nSystem: " + SDL_GetPlatform() +
                           "\nGraphics: " + renderer_.device_name() + "\n";
        uint32_t w = 0, h = 0;
        window_.pixel_size(&w, &h);
        text += "Window: " + std::to_string(w) + "x" + std::to_string(h) + (window_.fullscreen() ? ", full screen, " : ", ") +
                std::to_string(int(window_.refresh_rate() + 0.5f)) + " Hz\nSettings not at their defaults:\n";
        platform::Settings shown = s_;
        shown.sound_device.clear();
        shown.backup_folder.clear();
        shown.unknown.clear();
        // (By name: line against line, one kind of controller's own buttons made every line after them another.)
        const platform::SettingLines& defaults = platform::default_lines();
        for (const auto& [name, value] : platform::setting_lines(shown))
            if (const auto usual = defaults.find(name); usual == defaults.end() || usual->second != value) text += "  " + name + " = " + value + "\n";
        note_ = SDL_SetClipboardText(text.c_str()) ? T("Copied: paste it into your report.") : T("The system refused the copy.");
    }
}

// Settings kept aside, and taken up again: for two players, or a computer
// and a television, and a file to carry to another computer.
void Menu::kept_settings() {
    for (uint32_t n = 1; n <= platform::kProfiles; ++n) {
        const std::string number = std::to_string(n), save = fill(T("Save as profile {0}"), {number}), load = fill(T("Load profile {0}"), {number});
        ImGui::PushID(int(n));
        if (ImGui::Button(save.c_str())) {
            if (profile_there_[n - 1] && profile_asked_ != n) {  // one there already isn't lost to one press
                profile_asked_ = n;
                note_ = fill(T("Profile {0} has settings already. Choose it again to replace them."), {number});
            } else {
                profile_asked_ = 0;
                const bool saved = platform::save_profile(folder_, n, s_);
                profile_there_[n - 1] = profile_there_[n - 1] || saved;
                note_ = fill(saved ? T("Saved as profile {0}.") : T("Profile {0} couldn't be saved."), {number});
            }
        }
        if (profile_there_[n - 1]) {
            ImGui::SameLine();
            if (ImGui::Button(load.c_str())) {
                profile_asked_ = 0;
                if (auto kept = platform::load_profile(folder_, n, s_)) {
                    s_ = std::move(*kept);
                    changed();
                    note_ = fill(T("Profile {0} is loaded. \"Undo this visit's changes\" brings back what was set before."), {number});
                } else {
                    note_ = fill(T("Profile {0} couldn't be read."), {number});
                }
            }
        }
        ImGui::PopID();
    }
    remark("(ghoulies-1.ini to ghoulies-3.ini beside the settings file: copy one to take it to another computer)");
}

// [comfort], which the game reads as it plays (host/comfort.cpp): a change
// shows from its next frame.
void Menu::comfort_page() {
    const auto percent = [&](const char* label, uint32_t* value, int least, int most) {
        int v = int(*value);
        if (ImGui::SliderInt(label, &v, least, most, "%d%%", ImGuiSliderFlags_AlwaysClamp)) *value = uint32_t(v), changed();
    };
    const auto read_aloud = [&] {
        if (!platform::can_say()) return;
        ImGui::SeparatorText("Read aloud");
        if (ImGui::Checkbox("Read this menu aloud (F2)", &s_.read_menu)) changed();
        if (play_tools && ImGui::Checkbox("Read the game's messages aloud", &s_.read_messages)) changed();
        percent("Reading speed", &s_.reading_speed, 50, 300);
    };
    if (!play_tools) {  // comfort.cpp's hooks are in the other releases' code only: every setting here did nothing, without a word
        remark("The settings of this page change the game of the USA and Europe discs. With the Japan/Asia disc they would do nothing, and aren't shown.");
        return read_aloud();
    }
    remark("As the console played it: every slider at 100%, only these ticked: wrong buttons, failing, red flash, health and score.");
    ImGui::SeparatorText("Several at once");
    {
        static constexpr std::pair<const char*, platform::Ease> kEases[] = {{"Easier to see", platform::Ease::See}, {"Play without hearing", platform::Ease::Hear},
                                                                            {"Easier to press", platform::Ease::Press}, {"Calmer for the eyes", platform::Ease::Calm}};
        for (size_t k = 0; k < std::size(kEases); ++k) {
            if (k) same_line_if_fits(small_button_width(kEases[k].first));
            if (!ImGui::Button(kEases[k].first)) continue;
            platform::apply_ease(s_, kEases[k].second);
            changed();
            note_ = T("Several settings are changed, on this page and others. \"Undo this visit's changes\" brings back what was set before.");
        }
    }
    read_aloud();
    ImGui::SeparatorText("Easier play");
    percent("Game speed in play", &s_.game_speed, 50, 100);
    percent("Damage from hits", &s_.damage_taken, 0, 100);
    percent("Less damage after each defeat", &s_.defeat_help, 0, 50);
    aside("(0%: as the console played it)");
    percent("Damage ghouls take", &s_.damage_dealt, 100, 300);
    percent("Grim Reaper's countdown", &s_.reaper_time, 100, 1000);
    aside("(higher: longer)");
    if (ImGui::Checkbox("Hold the stick to shake a ghoul off", &s_.hold_to_shake)) changed();
    if (ImGui::Checkbox("Cooper fights by himself", &s_.fight_auto)) changed();
    pad_input_choice("Held: fights the nearest ghoul", &s_.fight_button);
    aside("(a key for it: at the foot of the Controls page)");
    if (s_.fight_button != platform::kControlCount && (s_.fight_button == s_.stick_shift || s_.fight_button == s_.stick_keep || (s_.gyro != platform::Settings::Gyro::Off && s_.fight_button == s_.gyro_button)))
        remark(fill(T("{0} is chosen for two of these at once: it does both."), {pad_label(s_.fight_button)}).c_str());
    if (ImGui::Checkbox("It hits where the camera looks", &s_.fight_ahead)) changed();
    if (s_.fight_ahead && s_.frame_rate == platform::Settings::FrameRate::Original) aside("(not with the console's frame rate)");
    ImGui::SeparatorText("Scary scenes' buttons");
    if (ImGui::Checkbox("Press the buttons for me", &s_.button_auto)) changed();
    if (s_.button_auto) remark("They are pressed in time and right: the three settings below change nothing now.");
    percent("Time to press each button", &s_.button_time, 100, 400);
    if (ImGui::Checkbox("A wrong button locks the right one for a second", &s_.button_penalty)) changed();
    if (ImGui::Checkbox("Too slow: thrown back and hurt", &s_.button_fail)) changed();
    ImGui::SeparatorText("Camera and lights");
    percent("Camera shake", &s_.camera_shake, 0, 100);
    percent("Camera turning speed", &s_.camera_turn_speed, 25, 200);
    percent("Camera swinging round by itself", &s_.camera_follow, 0, 100);
    percent("Camera distance", &s_.camera_distance, 75, 150);
    percent("Camera height", &s_.camera_height, 75, 200);
    if (ImGui::Checkbox("Steady lights (no flicker, faint lightning)", &s_.steady_lights)) changed();
    if (ImGui::Checkbox("Red flash at a scare", &s_.scare_flash)) changed();
    ImGui::SeparatorText("On the screen");
    if (ImGui::Checkbox("Show health, score and countdowns", &s_.show_hud)) changed();
    if (ImGui::Checkbox("Keep the health on the screen", &s_.show_health)) changed();
    if (s_.show_health && !s_.show_hud) aside("(nothing to keep: \"Show health, score and countdowns\" is off)");
    if (ImGui::Checkbox("Mark the ghouls", &s_.mark_ghouls)) changed();
    static const char* const kBars[] = {"Never", "Once they are hurt", "Always"};
    int ghoul_health = int(s_.ghoul_health);
    if (ImGui::Combo("Show the ghouls' health", &ghoul_health, kBars, 3)) s_.ghoul_health = platform::Settings::GhoulHealth(ghoul_health), changed();
    if (ImGui::Checkbox("What a locked room asks, in words", &s_.room_rules)) changed();
    static const char* const kWays[] = {"Never", "When I am stuck for a minute", "Always"};
    int show_way = int(s_.show_way);
    if (ImGui::Combo("Show the way", &show_way, kWays, 3)) s_.show_way = platform::Settings::ShowWay(show_way), changed();
    ImGui::SeparatorText("Reading and waiting");
    percent("Messages that close by themselves", &s_.message_time, 100, 400);
    aside("(higher: longer)");
    if (ImGui::Checkbox("Start skips the book's story pages, new ones too", &s_.skip_cutscenes)) changed();
    if (ImGui::Checkbox("Holding Start plays the rooms' cutscenes fast", &s_.fast_cutscenes)) changed();
    if (ImGui::Checkbox("Quicker screens between scenes", &s_.quick_transitions)) changed();
    if (ImGui::Checkbox("Start at the book, without the opening", &s_.skip_intro)) changed();
    ImGui::SeparatorText("Seeing sounds");
    if (ImGui::Checkbox("Show where sounds come from", &s_.show_sounds)) changed();
    remark("An arrow at the screen's edge for each sound to the side or behind: bigger, the louder it is.");
    if (ImGui::offered(s_.show_sounds, "... with the name of who makes them", "Show where sounds come from") &&
        ImGui::Checkbox("... with the name of who makes them", &s_.name_sounds)) changed();
    if (ImGui::Checkbox("Rumble for foes heard to the side or behind", &s_.rumble_sounds)) changed();
    if (s_.rumble_sounds && (!s_.rumble || !s_.rumble_strength)) aside("(nothing is felt: rumble is off on the Controls page)");
}

// What the game shows once, at its start, or not at all: the controls by the
// names of the player's own keys and buttons, and what the signs mean that a
// room's challenge begins with.
void Menu::play_page() {
    const auto name = [&](platform::Control c) {
        std::string words;
        if (c < platform::kControlCount && pad_map()[c] != platform::kControlCount) words = pad_word(pad_map()[c]);
        if (!s_.keys[c].empty()) words += (words.empty() ? "" : " / ") + key_label(s_.keys[c].front());
        return words.empty() ? std::string(T("None")) : words;
    };
    const auto keys = [&](platform::Control up) {  // a stick's four keys, or none
        std::string words;
        for (uint32_t k = 0; k < 4; ++k)
            if (const auto& list = s_.keys[up + k]; !list.empty()) words += (words.empty() ? "" : ", ") + key_label(list.front());
        return words.empty() ? std::string(T("None")) : words;
    };
    using menu_imgui::Reading;
    ImGui::SeparatorText("Moving and fighting");
    Reading(fill(T("Walk: the left stick (keys: {0}). Pushed a little, Cooper tiptoes."), {keys(platform::kCtlLeftStickUp)}));
    const bool camera_by_mouse = play_tools && mouse_turns_camera(s_);
    if (camera_by_mouse && !s_.fight_keys.empty()) Reading(fill(T("Fight: hold {0}. Cooper turns and hits by himself."), {key_label(s_.fight_keys.front())}));
    else Reading(fill(T("Fight: hold the right stick towards a ghoul (keys: {0}). Cooper turns and hits by himself; no button is needed."), {keys(platform::kCtlRightStickUp)}));
    Reading(T("With something in his hands, the right stick uses it: a tap swings it, and held it goes on firing."));
    Reading(fill(T("Pick up, open, use: {0}, when its sign shows."), {name(platform::kCtlA)}));
    if (camera_by_mouse) Reading(T("Turn the camera: move the mouse."));
    else Reading(fill(T("Turn the camera: {0} and {1}."), {name(platform::kCtlLeftTrigger), name(platform::kCtlRightTrigger)}));
    Reading(T("A ghoul hangs on to Cooper: move the left stick quickly from side to side to shake it off. The Comfort page can make holding it enough."));
    Reading(T("A scary scene: press each button as it is shown, before its time runs out. The Comfort page can give more time, or press them for you."));
    ImGui::SeparatorText("The signs of a room's challenge");
    ImGui::TextWrapped("The doors stay locked until the challenge is done. Breaking one of its rules brings the Grim Reaper, whose touch ends the attempt.");
    Reading(T("A gravestone: defeat every ghoul. With a number, that many."));
    Reading(T("A key: it is hidden in something in the room. Break or search things to find it."));
    Reading(T("A clock: be done before the time runs out."));
    Reading(T("A door with a counter: hold out until it reaches zero."));
    Reading(T("A bruised Cooper: don't get hit."));
    Reading(T("A number of attacks: no more than that many."));
    Reading(T("A weapon: only weapons may hurt the ghouls. Crossed out: only bare hands may."));
    Reading(T("Broken furniture crossed out: don't damage the room."));
    ImGui::SeparatorText("Shortcuts");
    Reading(T("F1 or Esc (controller: Back + Start): this menu. F3: frame times. F2: read aloud. F6 twice: this scene again. F8: photo mode. F9: capture frames for a report. F10: screenshot. F11 or Alt+Enter: full screen. "
              "In this menu, Ctrl+Page Up and Ctrl+Page Down: pages. Ctrl+F: find a setting. Three fingers on a touch screen: this menu."));
    if (!play_tools) Reading(T("With the Japan/Asia disc F6 and F8 do nothing, and the Comfort page can't change the game."));
    Reading(fill(T("Left and Right (on a controller, the D-pad) change the slider or list chosen. Delete (on a controller, {0}) puts a changed one back at its default; so does a right click, or the dot before it."),
                 {pad_word(platform::kCtlY)}));
}

}  // namespace qilin::ui
