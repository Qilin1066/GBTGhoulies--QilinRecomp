#include "audio_out.hpp"
#include "path.hpp"
#include "menu.hpp"

#include <array>
#include <SDL3/SDL.h>

#include <algorithm>
#include <bit>
#include <cctype>
#include <cfloat>
#include <cstdlib>
#include <cstdio>
#include <iterator>
#include <memory>
#include <utility>

#include "gfx.hpp"
#include "imgui.h"
#include "imgui_impl_sdl3.h"
#include "imgui_impl_vulkan.h"
#include "input.hpp"
#include "menu_scale.hpp"
#include "window.hpp"
#if defined(QILIN_IOS)
#include "ios.hpp"
#endif

#ifndef QILIN_VERSION
#define QILIN_VERSION "?"
#endif

namespace qilin::ui {
namespace {

// A key as the player's keyboard layout names it: the settings keep SDL's
// scancode names (the key's place on a US keyboard), which on AZERTY or
// QWERTZ name another key than the one written on it.
std::string key_label(const std::string& scancode_name) {
    const SDL_Scancode scancode = SDL_GetScancodeFromName(scancode_name.c_str());
    if (scancode == SDL_SCANCODE_UNKNOWN) return scancode_name;
    const char* name = SDL_GetKeyName(SDL_GetKeyFromScancode(scancode, SDL_KMOD_NONE, false));
    if (!name || !*name) return scancode_name;
    // Letters the menu's font doesn't have (a Russian or Greek layout's)
    // showed as "?", the same for every key: the US keyboard's name instead.
    ImFont* font = ImGui::GetIO().Fonts->Fonts.empty() ? nullptr : ImGui::GetIO().Fonts->Fonts[0];
    for (const char* p = name; font && *p;) {
        const Uint32 letter = SDL_StepUTF8(&p, nullptr);
        if (letter > 0xFFFF || !font->IsGlyphInFont(ImWchar(letter))) return scancode_name;
    }
    return name;
}

VkFormat g_format = VK_FORMAT_UNDEFINED;  // the window's, which ImGui's pipeline info points at while it lives

void check_vk(VkResult r) {
    if (r != VK_SUCCESS) std::fprintf(stderr, "qilin: Vulkan error %d in the settings menu\n", int(r));
}

#if defined(__ANDROID__)
constexpr const char* kHint = "Back (controller: Back + Start): settings";
#else
constexpr const char* kHint = "F1 or Esc (controller: Back + Start): settings";
#endif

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

void apply_menu_size(SDL_Window* window, uint32_t percent) {
    int width = 0, height = 0;
    if (!SDL_GetWindowSize(window, &width, &height) || width <= 0 || height <= 0) return;
    // The display's own scale, less what the window's units already have of it (macOS, Wayland).
    const float density = SDL_GetWindowPixelDensity(window), display = SDL_GetWindowDisplayScale(window);
    const float scale = menu_scale(float(width), float(height), density > 0 && display > 0 ? display / density : 1.0f, percent);
    auto& current = ImGui::GetStyle();
    if (current.FontScaleMain == scale) return;
    ImGuiStyle style;
    ImGui::StyleColorsDark(&style);
    // The explanations beside the settings: ImGui's grey for them was hard to
    // read over a bright picture showing through.
    style.Colors[ImGuiCol_TextDisabled] = ImVec4(0.72f, 0.72f, 0.72f, 1.0f);
    style.ScaleAllSizes(scale);
    style.FontScaleMain = scale;
    current = style;
}

// An explanation after a setting: beside it where it fits, else on a line of
// its own, wrapped (it was cut off at the window's side).
void aside(const char* text) {
    const float right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
    if (ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x + ImGui::CalcTextSize(text).x <= right) ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TextWrapped("%s", text);
    ImGui::PopStyleColor();
}
// The same, always on its own line.
void remark(const char* text) {
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TextWrapped("%s", text);
    ImGui::PopStyleColor();
}

// On the last item's line, where `width` more fits there.
void same_line_if_fits(float width) {
    const float right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
    if (ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x + width <= right) ImGui::SameLine();
}
float small_button_width(const char* text) { return ImGui::CalcTextSize(text).x + ImGui::GetStyle().FramePadding.x * 2; }

float radio_width(const char* text) {  // a checkbox's too
    return ImGui::GetFrameHeight() + ImGui::GetStyle().ItemInnerSpacing.x + ImGui::CalcTextSize(text).x;
}

}  // namespace

Menu::Menu(platform::Window& window, gfx::Renderer& renderer, platform::Settings& settings, std::filesystem::path folder,
           std::function<void(const platform::Settings&)> apply, platform::Input* input)
    : window_(window), renderer_(renderer), s_(settings), folder_(std::move(folder)), apply_(std::move(apply)) {
    input_ = input;
    channels_at_start_ = s_.channels;
    // The player's own mappings, for controllers SDL doesn't know.
    if (input_) input_->add_mappings(folder_ / "gamecontrollerdb.txt");
    window_full_ = window_.fullscreen();
    gfx::Overlay o;
    if (!renderer_.overlay(o)) return;
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;  // no layout file: the settings are ghoulies.ini
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    apply_menu_size(window_.sdl(), s_.menu_text_size);
    if (!ImGui_ImplSDL3_InitForVulkan(window_.sdl())) return;
    sdl_backend_ = true;
    // Every controller works the menu, not only the first one SDL lists
    // (which can be a virtual pad, or a wheel's base).
    ImGui_ImplSDL3_SetGamepadMode(ImGui_ImplSDL3_GamepadMode_AutoAll);
    g_format = VkFormat(o.format);
    ImGui_ImplVulkan_InitInfo info{};
    info.ApiVersion = VK_API_VERSION_1_3;
    info.Instance = static_cast<VkInstance>(o.instance);
    info.PhysicalDevice = static_cast<VkPhysicalDevice>(o.physical_device);
    info.Device = static_cast<VkDevice>(o.device);
    info.QueueFamily = o.queue_family;
    info.Queue = static_cast<VkQueue>(o.queue);
    info.DescriptorPoolSize = IMGUI_IMPL_VULKAN_MINIMUM_SAMPLED_IMAGE_POOL_SIZE;
    info.MinImageCount = std::max<uint32_t>(2, o.min_images);
    info.ImageCount = std::max(info.MinImageCount, o.images);
    info.UseDynamicRendering = true;
    info.PipelineInfoMain.PipelineRenderingCreateInfo = VkPipelineRenderingCreateInfo{};
    info.PipelineInfoMain.PipelineRenderingCreateInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
    info.PipelineInfoMain.PipelineRenderingCreateInfo.colorAttachmentCount = 1;
    info.PipelineInfoMain.PipelineRenderingCreateInfo.pColorAttachmentFormats = &g_format;
    info.CheckVkResultFn = check_vk;
    if (!ImGui_ImplVulkan_Init(&info)) return;
    vulkan_backend_ = true;
    ok_ = true;
    hint_until_ = SDL_GetTicks() + 10000;
}

Menu::~Menu() {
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
    if (apply_) apply_(s_);
}

bool Menu::handle(const SDL_Event& e) {
    if (!ok_) return false;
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
    if (lost_focus) {
        menu_shortcut_.clear();
        preview_input_.clear();
    }
    const bool sync_backend = e.type == SDL_EVENT_MOUSE_BUTTON_UP || e.type == SDL_EVENT_WINDOW_MOUSE_ENTER ||
                              e.type == SDL_EVENT_WINDOW_MOUSE_LEAVE || e.type == SDL_EVENT_WINDOW_FOCUS_GAINED ||
                              e.type == SDL_EVENT_WINDOW_FOCUS_LOST;
    if (sync_backend) ImGui_ImplSDL3_ProcessEvent(&e);
    if (e.type == SDL_EVENT_WILL_ENTER_BACKGROUND || e.type == SDL_EVENT_DID_ENTER_BACKGROUND)
        ImGui::GetIO().AddFocusEvent(false);
    if (e.type == SDL_EVENT_GAMEPAD_REMOVED || e.type == SDL_EVENT_GAMEPAD_REMAPPED)
        menu_shortcut_.remove(e.gdevice.which);
    if (e.type == SDL_EVENT_WINDOW_FOCUS_LOST && s_.pause_unfocused) pause_for("Paused: another window took the focus.");
    if (e.type == SDL_EVENT_GAMEPAD_REMOVED && s_.pause_controller_lost) pause_for("Paused: a controller was disconnected.");

    bool pad_shortcut = false;
    if ((e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || e.type == SDL_EVENT_GAMEPAD_BUTTON_UP) &&
        (e.gbutton.button == SDL_GAMEPAD_BUTTON_BACK || e.gbutton.button == SDL_GAMEPAD_BUTTON_START)) {
        pad_shortcut = menu_shortcut_.button(e.gbutton.which, e.gbutton.button == SDL_GAMEPAD_BUTTON_START,
                                             e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN, open_,
                                             !peek_ && !preview_input_.waiting() && capture_ < 0 && capture_pad_ < 0);
    }
    if ((capture_ >= 0 || capture_pad_ >= 0) && lost_focus) {
        capture_ = capture_pad_ = -1;
        note_ = "Binding cancelled: the window lost focus.";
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
                if (!e.key.repeat && e.key.scancode == SDL_SCANCODE_ESCAPE) capture_pad_ = -1, note_ = "Unchanged.";
                return true;
            case SDL_EVENT_KEY_UP:
            case SDL_EVENT_TEXT_INPUT:
            case SDL_EVENT_GAMEPAD_BUTTON_UP: return true;
            case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
            case SDL_EVENT_GAMEPAD_AXIS_MOTION:
                if (SDL_GetTicks() >= capture_until_) capture_pad_ = -1, note_ = "Nothing was pressed: unchanged.";
                else if (const int input = pad_input(e); input >= 0 && pad_armed_) bind_pad(platform::Control(input));
                else if (pad_armed_ && e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN)  // the guide, a paddle, a touchpad: said, not passed over
                    note_ = "That button isn't one an Xbox controller has, so it can't be used. Press another, or Esc to cancel.";
                return true;
            default: break;
        }
    }
    // Setting a control's key: the next key pressed (Escape gives up).
    if (capture_ >= 0 && e.type == SDL_EVENT_KEY_DOWN) {
        if (SDL_GetTicks() >= capture_until_) {
            capture_ = -1;
            note_ = "Nothing was pressed: unchanged.";
            return true;
        }
        if (!e.key.repeat) {
            const char* name = SDL_GetScancodeName(e.key.scancode);
            if (e.key.scancode == SDL_SCANCODE_ESCAPE) {
                capture_ = -1, note_ = "Unchanged.";
            } else if (name && *name && platform::key_reserved(name)) {
                // Said, rather than the press doing nothing at all: the wait goes on for another key.
                note_ = std::string(name) + " is kept for the program (F1: this menu, F3: frame times, F9: a capture, F11: full screen). "
                        "Press another key, or Esc to cancel.";
            } else if (name && *name) {
                const std::string key = name;
                note_.clear();
                // In any case, as the keys are read ("a = space" written by
                // hand was left on A, and Space then pressed both).
                const auto same = [&](const std::string& k) {
                    return std::ranges::equal(k, key, [](char x, char y) { return std::tolower(uint8_t(x)) == std::tolower(uint8_t(y)); });
                };
                for (uint32_t c = 0; c < platform::kControlCount; ++c) {  // a key presses one control
                    auto& list = s_.keys[c];
                    if (std::erase_if(list, same) && int(c) != capture_)
                        note_ = key_label(key) + " moved here from " + platform::control_label(platform::Control(c)) + ".";
                }
                s_.keys[capture_].push_back(key);
                capture_ = -1;
                changed();
            } else {
                // A key SDL has no name for can't be written to the file or
                // read back: said, rather than the press doing nothing.
                note_ = "That key can't be used (it has no name to keep it by). Press another key, or Esc to cancel.";
            }
        }
        return true;
    }
    switch (e.type) {
        case SDL_EVENT_KEY_DOWN:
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
            if (!e.key.repeat && e.key.key == SDLK_F3) {  // the frame rate counter, kept in the settings
                s_.performance_overlay = !s_.performance_overlay;
                if (!platform::save_settings(folder_, s_))
                    settings_not_saved();
                return true;
            }
            // F11 and Alt+Enter are the window's (full screen), the menu open
            // or not: taken as the menu's keys while it was up, they did
            // nothing there, though its Full screen box names them.
            if (!e.key.repeat && (e.key.key == SDLK_F11 || (e.key.key == SDLK_RETURN && (e.key.mod & SDL_KMOD_ALT)))) return false;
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
    if (!sync_backend && (open_ || e.type == SDL_EVENT_GAMEPAD_ADDED || e.type == SDL_EVENT_GAMEPAD_REMOVED))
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

void Menu::bind_pad(platform::Control input) {
    const int c = capture_pad_;
    capture_pad_ = -1;
    pad_settling_ = true;
    note_.clear();
    // One input to a control: the one that had it takes this control's old one.
    for (uint32_t other = 0; other < platform::kControlCount; ++other) {
        if (int(other) == c || s_.pad[other] != input) continue;
        s_.pad[other] = s_.pad[c];
        note_ = std::string(platform::pad_input_label(input)) + " moved here from " + platform::control_label(platform::Control(other)) +
                ", which has " + platform::pad_input_label(s_.pad[other]) + " now.";
    }
    s_.pad[c] = input;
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
        for (int b = 0; b < SDL_GAMEPAD_BUTTON_COUNT && !held; ++b) held = SDL_GetGamepadButton(g, SDL_GamepadButton(b));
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
        if (there && !direct_there_[port] && !SDL_HasGamepad() && s_.pause_controller_lost)
            pause_for("Paused: a controller was disconnected.");
        if (!direct_there_[port] || !focused) now = PadInputs{};  // (without the focus, as let go)
        const PadInputs was = std::exchange(direct_[port], now);
        const uint32_t id = 0xFFFFFFF0u + port;  // apart from SDL's joystick ids (counted up from 1)
        if (!direct_there_[port]) {
            menu_shortcut_.remove(id);
            continue;
        }
        const bool allowed = !peek_ && !preview_input_.waiting() && capture_ < 0 && capture_pad_ < 0;
        for (const Control c : {kCtlBack, kCtlStart}) {  // Back first: both in one look are the pair
            const bool down = now[c] >= kDown;
            if (down != (was[c] >= kDown) && menu_shortcut_.button(id, c == kCtlStart, down, open_, allowed)) toggle_wanted = true;
        }
        bool pressed = false;
        for (uint32_t k = 0; k < kControlCount && !pressed; ++k) pressed = now[k] >= kFar && was[k] < kFar;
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

void Menu::toggle() {
    if (open_) {
        close();
        return;
    }
    open_ = true;
    focus_next_ = true;  // (see draw: the window is focused at each visit's first frame)
    sound_devices_ = platform::AudioOut::playback_devices();  // as they are now, for the Game page
    hint_until_ = 0;
    ImGui::GetIO().ClearEventsQueue();
    ImGui::GetIO().ClearInputKeys();
    ImGui::GetIO().ClearInputMouse();
}

// The menu opened for the player (pause_unfocused, pause_controller_lost).
void Menu::pause_for(const char* why) {
    if (!ok_ || open_) return;
    toggle();
    note_ = why;
}

void Menu::close() {
    // (Saved from the window as it was, a one-off --fullscreen became
    // fullscreen = on for every start after.)
    if (const bool full = window_.fullscreen(); full != window_full_) window_full_ = full, s_.fullscreen = full;
    if (!platform::save_settings(folder_, s_))
        settings_not_saved();
    if (open_) ImGui::SetWindowFocus(nullptr);
    open_ = peek_ = false;
    preview_input_.clear();
    capture_ = capture_pad_ = -1;
    pad_settling_ = false;
    note_.clear();
}

void Menu::tick() {
    // Full screen as last left with F11 or Alt+Enter, kept for the next
    // start (it was saved only when this menu was closed afterwards).
    if (bool full = false; window_.take_fullscreen_switch(&full) && full != s_.fullscreen) {
        s_.fullscreen = full;
        if (!open_ && !platform::save_settings(folder_, s_))
            settings_not_saved();
    }
    window_.keep_pointer(open_ && !peek_);
    if (!ok_) return;
    if (open_ && input_) input_->keep_rumbling();  // (Try it's end)
    const uint64_t now = SDL_GetTicks();
    if ((capture_ >= 0 || capture_pad_ >= 0) && now >= capture_until_)
        capture_ = capture_pad_ = -1, note_ = "Nothing was pressed: unchanged.";
    direct_pads();
    if (pad_settling_ && capture_pad_ < 0 && !pad_held()) pad_settling_ = false;
    // A capture takes what's pressed after everything held as it began is
    // let go (as Barbie's): a stick still pushed from moving to the button
    // was taken at once, as that stick's direction.
    if (capture_pad_ >= 0 && !pad_armed_ && !pad_held()) pad_armed_ = true, capture_until_ = now + 5000;
    const bool hint = !open_ && (now < hint_until_ || now < banner_until_);
    const bool counter = !open_ && s_.performance_overlay;
    const bool prompt = !open_ && skip_prompt_;
    if (!open_ && !hint && !counter && !prompt) {
        if (drawing_) renderer_.set_overlay({}), drawing_ = false;
        return;
    }
    drawing_ = true;
    // ImGui's textures, uploaded by the last frame's overlay at its present
    // (on the render thread), stay as they are until that's done.
    if (std::exchange(textures_waiting_, false)) renderer_.finish_overlay();
    ImGui_ImplVulkan_NewFrame();
    apply_menu_size(window_.sdl(), s_.menu_text_size);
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
    ImGui::NewFrame();
#if defined(QILIN_IOS)
    // Clear of the screen's rounded corners and the home indicator's strip:
    // everything here is placed in the main viewport's work area, which
    // keeps to the part of it inside the safe area (in the viewport's
    // coordinates).
    if (float x, y, w, h; platform::ios::safe_area(window_.sdl(), &x, &y, &w, &h)) {
        ImGuiViewport* vp = ImGui::GetMainViewport();
        const float x0 = std::max(vp->WorkPos.x, vp->Pos.x + x), y0 = std::max(vp->WorkPos.y, vp->Pos.y + y);
        const float x1 = std::min(vp->WorkPos.x + vp->WorkSize.x, vp->Pos.x + x + w);
        const float y1 = std::min(vp->WorkPos.y + vp->WorkSize.y, vp->Pos.y + y + h);
        if (x1 > x0 && y1 > y0) vp->WorkPos = ImVec2(x0, y0), vp->WorkSize = ImVec2(x1 - x0, y1 - y0);
    }
#endif
    if (counter) draw_frame_times();
    if (prompt) draw_skip_prompt();
    if (hint) draw_hint();
    else if (open_ && !peek_) draw_menu();
    ImGui::Render();
    // The frame's draw lists, copied: the overlay draws them at the present,
    // on the render thread (gfx::make_threaded), while this thread goes on to
    // the next frame. ImGui's textures are left out unless one has an upload
    // waiting; then the next frame waits for this one's present first.
    struct Snapshot {
        ImDrawData data;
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
        renderer_.set_overlay([snap](void* cmd) { ImGui_ImplVulkan_RenderDrawData(&snap->data, static_cast<VkCommandBuffer>(cmd)); });
    }
    if (close_asked_) close_asked_ = false, close();
}

// A settings file that can't be written (a full disk, the file held by a
// sync client or a virus scanner): said on screen too, not only on the
// console a player starting from the launcher never sees.
void Menu::settings_not_saved() {
    const std::string where = qilin::utf8_path(platform::settings_file(folder_));
    std::printf("qilin_run: the settings can't be saved to %s\n", where.c_str());
    banner("The settings couldn't be saved to " + where + ": they last until the game closes");
}

void Menu::banner(std::string text) {
    banner_ = std::move(text);
    banner_until_ = SDL_GetTicks() + 6000;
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
        ImGui::Text("worst %.1f ms", s.worst_ms);
        std::array<float, 240> samples;
        const auto recent = frame_times_.recent(samples);
        ImGui::PlotLines("##ft", recent.data(), int(recent.size()), 0, nullptr, 0.0f, 50.0f,
                         ImVec2(ImGui::GetFontSize() * 15.0f, ImGui::GetFontSize() * 3.0f));
    }
    for (const std::string& line : frame_details_) ImGui::TextUnformatted(line.c_str());
    ImGui::End();
}

void Menu::draw_hint() {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + 12, vp->WorkPos.y + vp->WorkSize.y - 12), ImGuiCond_Always, ImVec2(0, 1));
    ImGui::SetNextWindowBgAlpha(0.6f);
    ImGui::Begin("##hint", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                     ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoSavedSettings);
    // (Wrapped: a message naming a file ran off a small window's side.)
    ImGui::PushTextWrapPos(std::max(vp->WorkSize.x - 24 - 2 * ImGui::GetStyle().WindowPadding.x, 1.0f));
    ImGui::TextUnformatted(SDL_GetTicks() < banner_until_ ? banner_.c_str() : kHint);
    ImGui::PopTextWrapPos();
    ImGui::End();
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
    std::string words = "Skip the story";
    if (!SDL_HasGamepad() && direct_count() == 0) {
        if (!s_.keys[platform::kCtlA].empty()) words += " (" + key_label(s_.keys[platform::kCtlA][0]) + ")";
    } else if (s_.pad[platform::kCtlA] != platform::kCtlA) {
        words += std::string(" (") + platform::pad_input_label(s_.pad[platform::kCtlA]) + ")";
    }
    const char* text = words.c_str();
    const float size = r * 0.95f;
    const ImVec2 t = font->CalcTextSizeA(size, FLT_MAX, 0.0f, text);
    const ImVec2 tp(c.x - r * 1.5f - t.x, c.y - t.y * 0.5f);
    dl->AddRectFilled(ImVec2(tp.x - r * 0.4f, tp.y - r * 0.25f), ImVec2(c.x + r * 1.5f, tp.y + t.y + r * 0.25f), IM_COL32(0, 0, 0, 110), r * 0.4f);
    dl->AddText(font, size, ImVec2(tp.x + 2, tp.y + 2), IM_COL32(0, 0, 0, 200), text);
    dl->AddText(font, size, tp, IM_COL32(200, 235, 70, 255), text);
}

void Menu::draw_menu() {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);
    ImGui::SetNextWindowBgAlpha(0.88f);
    // close() clears ImGui's focus, and ImGui focuses a window by itself only when it is new or missed a frame:
    // with no frames between visits the window would open unfocused, and a controller or the keyboard can't move in it
    // (ToyCommander issue 11). So it is focused at the first frame of every visit.
    if (std::exchange(focus_next_, false)) ImGui::SetNextWindowFocus();
    ImGui::Begin("Settings", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
    const bool gamepad = (ImGui::GetIO().BackendFlags & ImGuiBackendFlags_HasGamepad) != 0;
    ImGui::TextUnformatted(gamepad ? "Grabbed by the Ghoulies - settings (the game is paused; shoulder buttons: pages)"
                                   : "Grabbed by the Ghoulies - settings (the game is paused)");
    // Close and Quit, top right on every page, as in the other recomps.
    const ImGuiStyle& st = ImGui::GetStyle();
    static constexpr const char* kClose = "Close (Esc or Start)";
    const float buttons = ImGui::CalcTextSize(kClose).x + ImGui::CalcTextSize("Quit the game").x +
                          4 * st.FramePadding.x + st.ItemSpacing.x;
    const float available = ImGui::GetContentRegionAvail().x;
    const float offset = available - buttons;
    if (offset >= ImGui::GetItemRectMax().x - ImGui::GetCursorScreenPos().x + st.ItemSpacing.x)
        ImGui::SameLine(ImGui::GetCursorPosX() + offset);
    if (ImGui::Button(kClose)) close_asked_ = true;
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
    static constexpr std::pair<const char*, void (Menu::*)()> kPages[] = {
        {"Controls", &Menu::controls_page}, {"Display", &Menu::display_page}, {"Game", &Menu::game_page}};
    constexpr int kPageCount = int(std::size(kPages));
    // A controller's shoulder buttons turn the pages: from a page's foot its
    // tabs were some fifty presses up. (Not while a slider or a list has
    // them, and `gamepad` is off while a button is being set.)
    if (gamepad && !ImGui::IsAnyItemActive() && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup)) {
        if (ImGui::IsKeyPressed(ImGuiKey_GamepadR1, false)) want_page_ = (page_ + 1) % kPageCount;
        if (ImGui::IsKeyPressed(ImGuiKey_GamepadL1, false)) want_page_ = (page_ + kPageCount - 1) % kPageCount;
    }
    const int want = std::exchange(want_page_, -1);
    // The note's room, at the foot: beside the settings' top it was out of
    // view from the rows it's about, and one line, cut off at the side.
    const float note_height =
        note_.empty() ? 0.0f : ImGui::CalcTextSize(note_.c_str(), nullptr, false, ImGui::GetContentRegionAvail().x).y + 2 * st.ItemSpacing.y;
    if (ImGui::BeginTabBar("pages")) {
        for (int k = 0; k < kPageCount; ++k) {
            if (!ImGui::BeginTabItem(kPages[k].first, nullptr, want == k ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None)) continue;
            if (page_ != k) {
                // What was said or waited for was the last page's: a key set
                // from there was taken unseen by the next one pressed here.
                page_ = k;
                note_.clear();
                capture_ = capture_pad_ = -1;
            }
            // Each page scrolls by itself, with a bar to say there's more and
            // to drag (a touch screen has no wheel); Close stays in view.
            if (ImGui::BeginChild(kPages[k].first, ImVec2(0, -note_height), ImGuiChildFlags_NavFlattened)) {
                ImGui::PushItemWidth(ImGui::GetContentRegionAvail().x * 0.45f);
                (this->*kPages[k].second)();
                ImGui::PopItemWidth();
            }
            ImGui::EndChild();
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
    if (!note_.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 0.85f, 0.4f, 1));
        ImGui::TextWrapped("%s", note_.c_str());
        ImGui::PopStyleColor();
    }
    ImGui::End();
}

// The picture's shape: the game's cameras widen to it (see host/aspect.cpp).
void Menu::aspect_combo() {
    struct Shape {
        uint32_t w, h;
        const char* name;
    };
    static const Shape kShapes[] = {
        {0, 0, "Auto (the screen's shape)"}, {4, 3, "4:3 (the original)"}, {16, 10, "16:10"},
        {16, 9, "16:9 (the console's widescreen)"}, {64, 27, "21:9 ultrawide"}, {32, 9, "32:9 super ultrawide"},
    };
    std::string current = std::to_string(s_.aspect_w) + ":" + std::to_string(s_.aspect_h);
    for (const Shape& k : kShapes)
        if (k.w == s_.aspect_w && k.h == s_.aspect_h) current = k.name;
    static const char* const kDistances[] = {"1x (original)", "2x", "4x", "8x", "16x"};
    int distance = std::countr_zero(s_.draw_distance);
    if (ImGui::Combo("Draw distance", &distance, kDistances, 5)) {
        s_.draw_distance = 1u << distance;
        changed();
    }
    if (ImGui::BeginCombo("Aspect ratio", current.c_str())) {
        for (const Shape& k : kShapes)
            if (ImGui::Selectable(k.name, k.w == s_.aspect_w && k.h == s_.aspect_h)) s_.aspect_w = k.w, s_.aspect_h = k.h, changed();
        ImGui::EndCombo();
    }
    aside("(wider: more at the sides)");

    // The render resolution, with the size it gives at the shape shown.
    const float aspect = renderer_.picture().aspect;
    auto size_of = [&](uint32_t lines) {
        platform::Settings t = s_;
        t.resolution = lines;
        uint32_t sx = 1, sy = 1;
        platform::resolution_scale(t, aspect, 480 * lines, &sx, &sy);
        return std::to_string(640 * sx) + "x" + std::to_string(480 * sy);
    };
    const std::string now = std::to_string(640 * renderer_.resolution_scale_x()) + "x" + std::to_string(480 * renderer_.resolution_scale_y());
    const std::string names[5] = {"Auto (the window's size: " + now + ")", "1x, " + size_of(1) + " (the original)", "2x, " + size_of(2),
                                  "3x, " + size_of(3), "4x, " + size_of(4)};
    {
        static const char* const kHud[] = {"At the screen's edges", "In the middle 4:3 (as on a 4:3 TV)", "Stretched (as the game draws it)"};
        int hud = int(s_.hud);
        if (ImGui::Combo("HUD (wider than 4:3)", &hud, kHud, 3)) s_.hud = platform::Settings::Hud(hud), changed();
    }
    if (ImGui::BeginCombo("Render resolution", names[std::min<uint32_t>(s_.resolution, 4)].c_str())) {
        for (uint32_t k = 0; k <= 4; ++k)
            if (ImGui::Selectable(names[k].c_str(), s_.resolution == k)) s_.resolution = k, changed();
        ImGui::EndCombo();
    }
}

// The characters' shadows on the floor (shadow_*). The game reads the
// settings themselves as it draws, so a change shows from its next frame.
void Menu::shadow_settings() {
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
    remark("Shadows update when play resumes.");
}

void Menu::display_page() {
    bool original = bool(s_.enhanced_display);
    if (ImGui::Checkbox("Original", &original)) {
        set_original_display(s_, original);
        changed();
    }
    if (original) {
        ImGui::TextWrapped("Resume the game to compare. Untick Original to use your display settings.");
        return;
    }
#if !defined(QILIN_IOS)  // iPadOS: always the whole screen
    ImGui::SeparatorText("Window");
    bool full = window_.fullscreen();
    if (ImGui::Checkbox("Full screen (F11 or Alt+Enter)", &full)) {
        // Saved only as the window is: a switch the system refused isn't
        // kept as full screen for the next start.
        if (window_.set_fullscreen(full)) s_.fullscreen = full;
        else note_ = "The system refused the switch.";
    }
    if (ImGui::Checkbox("Pause when another window takes the focus", &s_.pause_unfocused)) changed();
#endif
    ImGui::SeparatorText("Picture");
    aspect_combo();
    int scaling = int(s_.scaling);
    bool any = false;
    any |= ImGui::RadioButton("Whole multiples (sharpest)", &scaling, int(platform::Settings::Scaling::Integer));
    same_line_if_fits(radio_width("Fit (keeps its shape)"));
    any |= ImGui::RadioButton("Fit (keeps its shape)", &scaling, int(platform::Settings::Scaling::Fit));
    same_line_if_fits(radio_width("Fill the window"));
    any |= ImGui::RadioButton("Fill the window", &scaling, int(platform::Settings::Scaling::Stretch));
    if (any) s_.scaling = platform::Settings::Scaling(scaling), changed();
    if (ImGui::Checkbox("Smooth (bilinear; off: sharp pixels)", &s_.smooth)) changed();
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
        if (s_.fsr3 != Fsr3::Off) {
            if (ImGui::Checkbox("FSR 3 frame generation", &s_.fsr3_fg)) changed();
            aside("(a frame made between each two; best with vsync)");
        }
    }
    if (ImGui::Checkbox("AMD FSR 1 upscaling", &s_.fsr)) changed();
    aside(s_.scaling == platform::Settings::Scaling::Integer ? "(not at whole multiples)"
                                                             : "(where the picture is shown larger than it's drawn)");
    if (s_.fsr || s_.fsr3 != platform::Settings::Fsr3::Off) {  // FSR 1's and FSR 3's
        int sharp = int(s_.sharpness);
        if (ImGui::SliderInt("FSR sharpness", &sharp, 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp)) s_.sharpness = uint32_t(sharp), changed();
    }
    int look = int(s_.look);
    any = ImGui::RadioButton("Plain", &look, int(platform::Settings::Look::Plain));
    ImGui::SameLine();
    any |= ImGui::RadioButton("CRT television", &look, int(platform::Settings::Look::Crt));
    if (any) s_.look = platform::Settings::Look(look), changed();
    if (s_.look == platform::Settings::Look::Crt) {
        int scan = int(s_.scanlines), mask = int(s_.mask);
        if (ImGui::SliderInt("Scanlines", &scan, 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp)) s_.scanlines = uint32_t(scan), changed();
        if (ImGui::SliderInt("Phosphor stripes", &mask, 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp)) s_.mask = uint32_t(mask), changed();
    }
    if (ImGui::Checkbox("Vsync (off: the lowest latency, may tear)", &s_.vsync)) changed();
    {
        const float hz = window_.refresh_rate();
        const std::string display = "The display's refresh rate" + (hz > 0 ? " (" + std::to_string(int(hz + 0.5f)) + " Hz)" : std::string());
        const char* const kRates[] = {"30 (original)", "60", display.c_str(), s_.vsync ? "Unlimited (with vsync: the display's)" : "Unlimited"};
        int rate = int(s_.frame_rate);
        if (ImGui::Combo("Frame rate", &rate, kRates, 4)) s_.frame_rate = platform::Settings::FrameRate(rate), changed();
    }
    if (ImGui::Checkbox("Low latency (with vsync: at most one frame waiting)", &s_.low_latency)) changed();
    if (ImGui::Checkbox("Frame times (F3)", &s_.performance_overlay)) changed();
    if (ImGui::Button("Look at the picture")) peek_ = true;
    aside("(any key or button comes back)");
    {
        static constexpr uint32_t kSizes[] = {75, 100, 125, 150, 175, 200};
        if (ImGui::BeginCombo("Menu text size", (std::to_string(s_.menu_text_size) + "%").c_str())) {
            for (const uint32_t size : kSizes)
                if (ImGui::Selectable((std::to_string(size) + "%").c_str(), s_.menu_text_size == size)) s_.menu_text_size = size, changed();
            ImGui::EndCombo();
        }
        aside("(as large as the window has room for)");
    }

    ImGui::SeparatorText("HUD");
    {
        static const char* const kPlacement[] = {"Original", "Custom"};
        int placement = int(s_.hud_placement);
        if (ImGui::Combo("HUD placement", &placement, kPlacement, 2))
            s_.hud_placement = platform::Settings::HudPlacement(placement), changed();
        if (s_.hud_placement == platform::Settings::HudPlacement::Custom) {
            int x = int(s_.hud_inset_x), y = int(s_.hud_inset_y);
            if (ImGui::SliderInt("Horizontal inset", &x, 0, 25, "%d%%", ImGuiSliderFlags_AlwaysClamp)) s_.hud_inset_x = uint32_t(x), changed();
            if (ImGui::SliderInt("Vertical inset", &y, 0, 25, "%d%%", ImGuiSliderFlags_AlwaysClamp)) s_.hud_inset_y = uint32_t(y), changed();
        }
        if (ImGui::Button("Reset to original")) {
            s_.hud_placement = platform::Settings::HudPlacement::Original;
            s_.hud_inset_x = s_.hud_inset_y = 0;
            changed();
        }
        remark("Corner HUD groups move together; central messages stay centred.");
        remark("Placement updates when play resumes.");
    }

    ImGui::SeparatorText("Shadows");
    shadow_settings();

    ImGui::SeparatorText("Enhancements");
    const uint32_t most = renderer_.max_anisotropy();
    if (most > 1) {
        // A level from the file past what this GPU does is drawn at the GPU's most: said so.
        std::string label = s_.anisotropy <= 1 ? std::string("Off (the console's)") : std::to_string(s_.anisotropy) + "x";
        if (s_.anisotropy > most) label += " (this GPU: " + std::to_string(most) + "x at most)";
        if (ImGui::BeginCombo("Anisotropic filtering", label.c_str())) {
            for (uint32_t level = 1; level <= most; level *= 2)
                if (ImGui::Selectable(level == 1 ? "Off (the console's)" : (std::to_string(level) + "x").c_str(), s_.anisotropy == level))
                    s_.anisotropy = level, changed();
            ImGui::EndCombo();
        }
    } else {
        ImGui::TextDisabled("Anisotropic filtering: this GPU doesn't have it.");
    }
    if (ImGui::Checkbox("Texture packs", &s_.texture_packs)) changed();
    ImGui::SameLine();
    if (ImGui::Button("Reload")) reload_textures_ = true, note_ = "Texture packs are read again when play resumes.";
    same_line_if_fits(radio_width("Save the textures drawn"));
    if (ImGui::Checkbox("Save the textures drawn", &s_.dump_textures)) changed();
    remark("(textures/load and textures/dump in the data folder: <width>x<height>_<hash>.png)");
    ImGui::SeparatorText("Graphics device");
    ImGui::TextDisabled("In use: %s.", renderer_.device_name().c_str());
}

// The controllers, each with the port it plays as (Input's), and what's
// connected but isn't used, with why. `count`: those whose buttons can be set.
void Menu::controller_list(int* count) {
    SDL_JoystickID* ids = SDL_GetJoysticks(nullptr);
    bool unknown = false;
    if (input_)
        for (uint32_t port = 0; port < platform::Input::kPorts; ++port)
            if (const std::string name = input_->pad_name(port); !name.empty()) ImGui::BulletText("Controller %u: %s", port + 1, name.c_str());
    for (int i = 0; ids && ids[i]; ++i) {
        const char* name = SDL_GetJoystickNameForID(ids[i]);
        if (!name) name = "A controller";
        if (SDL_IsGamepad(ids[i])) {
            ++*count;
            if (!input_) ImGui::BulletText("%s", name);
            else if (!input_->uses(ids[i])) ImGui::BulletText("%s: not used (the Xbox has four ports)", name);
        } else {
            unknown = true;
            remark((std::string(name) + ": connected, but its buttons aren't known. A gamecontrollerdb.txt with its mapping, in the settings "
                    "file's folder, makes it work.").c_str());
        }
    }
    SDL_free(ids);
    // (SDL takes a controller up as its mapping comes: no new start needed.)
    if (unknown && input_ && ImGui::Button("Read gamecontrollerdb.txt again")) {
        const int read = input_->add_mappings(folder_ / "gamecontrollerdb.txt");
        note_ = read < 0 ? "There is no gamecontrollerdb.txt that can be read in the settings file's folder."
                         : "gamecontrollerdb.txt read: " + std::to_string(read) + (read == 1 ? " controller mapping" : " controller mappings") + " for this system.";
    }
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
    if (ImGui::Checkbox("Rumble", &s_.rumble)) changed();
    if (s_.rumble) {
        if (input_ && n > 0) {
            ImGui::SameLine();
            if (ImGui::Button("Try it")) input_->test_rumble();
        }
        int strength = int(s_.rumble_strength);
        if (ImGui::SliderInt("Rumble strength", &strength, 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp))
            s_.rumble_strength = uint32_t(strength), changed();
    }
    int zone = int(s_.stick_deadzone);
    if (ImGui::SliderInt("Stick dead zone", &zone, 0, 50, "%d%%", ImGuiSliderFlags_AlwaysClamp)) s_.stick_deadzone = uint32_t(zone), changed();
    aside("(0: the game's own only)");
    ImGui::SeparatorText("Keys and buttons");
    ImGui::TextWrapped("Controllers use the Xbox controller's layout (Black and White are the shoulder buttons). "
                       "The keyboard is controller 1; choose Add to give a control another key, or choose a key to remove it. "
                       "Choose a control's controller button (a click, or A on a controller), then press the button, trigger or "
                       "stick direction to use for it.");
    remark("Back and Start are View and Menu on newer Xbox controllers, Create (or Share) and Options on PlayStation's, "
           "- and + on Nintendo's.");
    // A key on two controls (a hand edit; the menu moves a key it's given)
    // presses both: said here, not only in the log.
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 0.85f, 0.4f, 1));
    for (const std::string& shared : platform::shared_keys(s_))
        ImGui::TextWrapped("%s (choose it under one of them to remove it there).", shared.c_str());
    ImGui::PopStyleColor();
    if (ImGui::BeginTable("keys", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH)) {
        ImGui::TableSetupColumn("Control", ImGuiTableColumnFlags_WidthFixed, ImGui::GetContentRegionAvail().x * 0.25f);
        ImGui::TableSetupColumn("Keys");
        ImGui::TableSetupColumn("Controller", ImGuiTableColumnFlags_WidthFixed, ImGui::GetContentRegionAvail().x * 0.3f);
        ImGui::TableHeadersRow();
        for (uint32_t c = 0; c < platform::kControlCount; ++c) {
            ImGui::PushID(int(c));
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::TextUnformatted(platform::control_label(platform::Control(c)));
            ImGui::TableSetColumnIndex(1);
            auto& list = s_.keys[c];
            for (size_t k = 0; k < list.size(); ++k) {
                ImGui::PushID(int(k));
                // Chosen (a click, Enter, or the controller's A) or right-clicked: removed. Right-click
                // alone left a player on the keyboard or a controller no way to take a key off.
                // Shown as the keyboard's layout names the key (AZERTY's "Z"
                // for the key saved by its US position, "W"); saved as before.
                const std::string shown = key_label(list[k]);
                if (k) same_line_if_fits(small_button_width(shown.c_str()));  // (else under it: past the column they couldn't be reached)
                const bool chosen = ImGui::SmallButton((shown + "##key").c_str());
                ImGui::SetItemTooltip("Remove %s from %s", shown.c_str(), platform::control_label(platform::Control(c)));
                if (chosen || ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
                    list.erase(list.begin() + long(k));
                    changed();
                    ImGui::PopID();
                    break;
                }
                ImGui::PopID();
            }
            if (!list.empty()) same_line_if_fits(small_button_width(capture_ == int(c) ? "Press a key (Esc: cancel)" : "Add"));
            if (capture_ == int(c)) {
                ImGui::TextColored(ImVec4(1, 0.85f, 0.4f, 1), "Press a key (Esc: cancel)");
            } else if (ImGui::SmallButton("Add")) {
                capture_ = int(c);
                capture_pad_ = -1;
                capture_until_ = SDL_GetTicks() + 5000;
                note_.clear();
            }
            ImGui::TableSetColumnIndex(2);
            if (capture_pad_ == int(c)) {
                ImGui::TextColored(ImVec4(1, 0.85f, 0.4f, 1), pad_armed_ ? "Press a button (Esc: cancel)" : "Let go of the controller");
            } else if (ImGui::SmallButton(platform::pad_input_label(s_.pad[c]))) {
                if (n == 0) {
                    // Nothing could be pressed: said, rather than five seconds' wait for it.
                    note_ = "No controller is listed above: connect one first (its buttons are set by pressing them).";
                } else {
                    capture_pad_ = int(c);
                    pad_armed_ = false;
                    capture_ = -1;
                    capture_until_ = SDL_GetTicks() + 5000;
                    note_.clear();
                }
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    if (ImGui::Button("Back to the defaults")) {
        platform::default_keys(s_);
        platform::default_pad(s_);
        capture_ = capture_pad_ = -1;
        note_.clear();
        changed();
    }
    remark("F1 or Esc (controller: Back + Start): this menu. F3: frame times. F9: capture frames for a report. F11 or Alt+Enter: full screen.");
}

void Menu::game_page() {
    ImGui::SeparatorText("Sound and language");
    int volume = int(s_.volume);
    if (ImGui::SliderInt("Volume", &volume, 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp)) s_.volume = uint32_t(volume), changed();
    if (ImGui::Checkbox("Mute when another window has the focus", &s_.mute_unfocused)) changed();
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
                                     : missing ? s_.sound_device + " (not connected: the system's default plays)"
                                               : s_.sound_device;
    if (ImGui::BeginCombo("Sound device", device_label.c_str())) {
        if (ImGui::IsWindowAppearing()) sound_devices_ = platform::AudioOut::playback_devices();
        if (ImGui::Selectable("The system's default", s_.sound_device.empty())) s_.sound_device.clear(), changed();
        for (const std::string& name : sound_devices_)
            if (ImGui::Selectable(name.c_str(), s_.sound_device == name)) s_.sound_device = name, changed();
        ImGui::EndCombo();
    }
    const char* current = "English";
    for (const Language& l : kLanguages)
        if (l.value == s_.language) current = l.name;
    if (ImGui::BeginCombo("Language (from the next start)", current)) {
        for (const Language& l : kLanguages)
            if (s_.supports_language(l.value) && ImGui::Selectable(l.name, l.value == s_.language)) s_.language = l.value;
        ImGui::EndCombo();
    }

    ImGui::SeparatorText("About");
    ImGui::TextWrapped("Grabbed by the Ghoulies QilinRecomp %s: a static recompilation, the game's own code compiled for this computer.",
                       QILIN_VERSION);
    ImGui::TextWrapped("Graphics: Vulkan. Window, sound and input: SDL3 (zlib). Menu: Dear ImGui (MIT).");
    ImGui::TextWrapped("Settings file: %s", qilin::utf8_path(platform::settings_file(folder_)).c_str());
}

}  // namespace qilin::ui
