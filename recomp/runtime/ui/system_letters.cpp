// The system's fonts for names the menu's own can't write (see system_letters.hpp).
#include "system_letters.hpp"

#include <SDL3/SDL_stdinc.h>

#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

#include "imgui.h"
#include "path.hpp"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace qilin::ui {
namespace {
namespace fs = std::filesystem;

// The small ones with Europe's alphabets first, then Japanese, Korean and Chinese.
std::vector<fs::path> system_fonts() {
#if defined(_WIN32)
    wchar_t windows[MAX_PATH];
    const UINT n = GetWindowsDirectoryW(windows, MAX_PATH);
    if (!n || n >= MAX_PATH) return {};
    const fs::path folder = fs::path(windows) / L"Fonts";
    return {folder / L"segoeui.ttf", folder / L"YuGothR.ttc", folder / L"malgun.ttf", folder / L"msyh.ttc"};
#elif defined(__APPLE__)
    return {"/System/Library/Fonts/Supplemental/Arial.ttf", "/System/Library/Fonts/Hiragino Sans GB.ttc", "/System/Library/Fonts/PingFang.ttc",
            "/System/Library/Fonts/AppleSDGothicNeo.ttc"};
#elif defined(__ANDROID__)
    return {"/system/fonts/Roboto-Regular.ttf", "/system/fonts/NotoSansCJK-Regular.ttc"};
#else
    return {"/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", "/usr/share/fonts/TTF/DejaVuSans.ttf", "/usr/share/fonts/dejavu/DejaVuSans.ttf",
            "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans.ttf", "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf",
            "/usr/share/fonts/noto/NotoSans-Regular.ttf", "/usr/share/fonts/google-noto/NotoSans-Regular.ttf",
            "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc", "/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc",
            "/usr/share/fonts/google-noto-sans-cjk-fonts/NotoSansCJK-Regular.ttc", "/usr/share/fonts/truetype/droid/DroidSansFallbackFull.ttf"};
#endif
}

bool lacks_a_letter(ImFont* font, std::string_view name) {
    const char* at = name.data();
    for (size_t left = name.size(); left;) {
        const Uint32 letter = SDL_StepUTF8(&at, &left);
        if (!letter) break;
        if (letter > 0xFF && letter <= 0xFFFF && !font->IsGlyphInFont(ImWchar(letter))) return true;
    }
    return false;
}

}  // namespace

void SystemLetters::need(ImFont* font, std::string_view name) {
    if (!font || !lacks_a_letter(font, name)) return;
    static const std::vector<fs::path> fonts = system_fonts();
    while (next_ < fonts.size()) {
        const fs::path& file = fonts[next_++];
        std::error_code ec;
        if (!fs::is_regular_file(file, ec)) continue;
        ImFontConfig config;
        config.MergeMode = true;
        config.DstFont = font;
        config.Flags = ImFontFlags_NoLoadError;
        if (ImGui::GetIO().Fonts->AddFontFromFileTTF(qilin::utf8_path(file).c_str(), 0.0f, &config) && !lacks_a_letter(font, name)) return;
    }
}

}  // namespace qilin::ui
