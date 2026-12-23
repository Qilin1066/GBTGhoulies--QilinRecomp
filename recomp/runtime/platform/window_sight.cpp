#include "window_sight.hpp"

#if defined(_WIN32)
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <shellapi.h>

#include <SDL3/SDL.h>

#include <cstdio>
#include <vector>
#endif

namespace qilin::platform {

const char* sight_text(Sight s) {
    switch (s) {
        case Sight::Unknown: return "the screen couldn't be looked at";
        case Sight::Dark: return "the picture itself has been black all along";
        case Sight::Covered: return "another window is over the game's";
        case Sight::Seen: return "the picture is on the screen";
        case Sight::Missing: return "the window holds a picture, but the screen is black where it is";
        case Sight::Exclusive:
            return "the graphics driver has the screen to itself: whether the picture is seen can't be told (if it isn't, set exclusive_fullscreen = off)";
        case Sight::Other: return "the window holds a picture, but the screen shows something else where it is";
    }
    return "";
}

#if defined(_WIN32)
namespace {

constexpr int kAcross = 96, kDown = 54;

HWND handle_of(::SDL_Window* window) {
    return static_cast<HWND>(SDL_GetPointerProperty(SDL_GetWindowProperties(window), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr));
}

// A bitmap to draw into, let go of with it.
struct Canvas {
    HDC dc = nullptr;
    HBITMAP bitmap = nullptr;
    HGDIOBJ was = nullptr;
    uint32_t* pixels = nullptr;
    Canvas(int w, int h) {
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof info.bmiHeader;
        info.bmiHeader.biWidth = w;
        info.bmiHeader.biHeight = -h;  // from the top
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        dc = CreateCompatibleDC(nullptr);
        void* bits = nullptr;
        if (dc) bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (bitmap) was = SelectObject(dc, bitmap), pixels = static_cast<uint32_t*>(bits);
    }
    ~Canvas() {
        if (bitmap) SelectObject(dc, was), DeleteObject(bitmap);
        if (dc) DeleteDC(dc);
    }
    Canvas(const Canvas&) = delete;
    Canvas& operator=(const Canvas&) = delete;
};

// `from`, at (x, y, w × h), in kAcross × kDown of its pixels.
bool sample(HDC from, int x, int y, int w, int h, std::vector<uint32_t>& out) {
    const Canvas small(kAcross, kDown);
    if (!small.pixels) return false;
    SetStretchBltMode(small.dc, COLORONCOLOR);  // (pixels left out, none mixed)
    if (!StretchBlt(small.dc, 0, 0, kAcross, kDown, from, x, y, w, h, SRCCOPY)) return false;
    GdiFlush();
    out.assign(small.pixels, small.pixels + kAcross * kDown);
    return true;
}
bool sample_screen(const RECT& r, std::vector<uint32_t>& out) {
    const HDC screen = GetDC(nullptr);
    if (!screen) return false;
    const bool ok = sample(screen, r.left, r.top, r.right - r.left, r.bottom - r.top, out);
    ReleaseDC(nullptr, screen);
    return ok;
}

// The window's picture as the desktop holds it, whatever is on the screen.
bool sample_window(HWND window, int w, int h, std::vector<uint32_t>& out) {
    constexpr UINT kContent = 1 | 2;  // PW_CLIENTONLY, PW_RENDERFULLCONTENT (Windows 8.1): what Vulkan presents, too
    const Canvas whole(w, h);
    return whole.pixels && PrintWindow(window, whole.dc, kContent) && sample(whole.dc, 0, 0, w, h, out);
}

bool cloaked(HWND window, DWORD* why) {
    // (dwmapi.dll is loaded already, by SDL.)
    using Get = HRESULT(WINAPI*)(HWND, DWORD, PVOID, DWORD);
    const HMODULE dwm = GetModuleHandleW(L"dwmapi.dll");
    const auto get = dwm ? reinterpret_cast<Get>(reinterpret_cast<void*>(GetProcAddress(dwm, "DwmGetWindowAttribute"))) : nullptr;
    constexpr DWORD kCloaked = 14;  // DWMWA_CLOAKED
    *why = 0;
    return get && SUCCEEDED(get(window, kCloaked, why, sizeof *why)) && *why;
}

// How the screen is connected, where that isn't by a cable: "virtual" for one
// a program made (a headset's, a remote desktop's), which nobody may be looking at.
const char* screen_kind(HMONITOR monitor) {
    MONITORINFOEXW info{};
    info.cbSize = sizeof info;
    UINT32 paths = 0, modes = 0;
    if (!GetMonitorInfoW(monitor, reinterpret_cast<MONITORINFO*>(&info)) ||
        GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &paths, &modes) != ERROR_SUCCESS)
        return "";
    std::vector<DISPLAYCONFIG_PATH_INFO> path(paths);
    std::vector<DISPLAYCONFIG_MODE_INFO> mode(modes);
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &paths, path.data(), &modes, mode.data(), nullptr) != ERROR_SUCCESS) return "";
    path.resize(paths);
    for (const DISPLAYCONFIG_PATH_INFO& p : path) {
        DISPLAYCONFIG_SOURCE_DEVICE_NAME name{};
        name.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
        name.header.size = sizeof name;
        name.header.adapterId = p.sourceInfo.adapterId;
        name.header.id = p.sourceInfo.id;
        if (DisplayConfigGetDeviceInfo(&name.header) != ERROR_SUCCESS || wcscmp(name.viewGdiDeviceName, info.szDevice)) continue;
        switch (uint32_t(p.targetInfo.outputTechnology)) {
            case 15: return "Miracast";
            case 16: return "indirect";  // a USB dock's or a driver's own
            case 17: return "virtual";
            default: return "";
        }
    }
    return "";
}

}  // namespace

Sight look_at(::SDL_Window* window, std::string* figures) {
    figures->clear();
    const HWND hwnd = handle_of(window);
    RECT r{};
    POINT corner{};
    if (!hwnd || !IsWindowVisible(hwnd) || IsIconic(hwnd) || !GetClientRect(hwnd, &r) || r.right <= 0 || r.bottom <= 0 ||
        !ClientToScreen(hwnd, &corner))
        return Sight::Unknown;
    OffsetRect(&r, corner.x, corner.y);
    const int w = r.right - r.left, h = r.bottom - r.top;
    // Its middle and four places round it: a small message in a corner covers nothing.
    int ours = 0;
    for (const auto& [x, y] : {std::pair{2, 2}, {1, 1}, {3, 1}, {1, 3}, {3, 3}}) {
        const HWND there = WindowFromPoint({r.left + w * x / 4, r.top + h * y / 4});
        ours += there && GetAncestor(there, GA_ROOT) == hwnd;
    }
    if (ours < 3) return Sight::Covered;
    std::vector<uint32_t> before, own, after;
    if (!sample_screen(r, before) || !sample_window(hwnd, w, h, own) || !sample_screen(r, after)) return Sight::Unknown;
    QUERY_USER_NOTIFICATION_STATE state{};
    const bool exclusive = SUCCEEDED(SHQueryUserNotificationState(&state)) && state == QUNS_RUNNING_D3D_FULL_SCREEN;
    char line[96];
    std::snprintf(line, sizeof line, "%.0f%% alike; lit: window %.0f%%, screen %.0f%%", 100 * std::max(alike(own, before), alike(own, after)),
                  100 * lit_share(own), 100 * std::max(lit_share(before), lit_share(after)));
    *figures = line;
    return judge_sight(own, before, after, exclusive);
}

std::string system_facts(::SDL_Window* window) {
    const HWND hwnd = handle_of(window);
    if (!hwnd) return {};
    char line[128];
    std::snprintf(line, sizeof line, "style %08lx, extended %08lx", static_cast<unsigned long>(GetWindowLongPtrW(hwnd, GWL_STYLE)),
                  static_cast<unsigned long>(GetWindowLongPtrW(hwnd, GWL_EXSTYLE)));
    std::string said = line;
    if (DWORD why = 0; cloaked(hwnd, &why)) said += ", hidden by the desktop (cloaked, " + std::to_string(why) + ")";
    said += GetForegroundWindow() == hwnd ? ", in front" : ", not in front";
    if (const char* kind = screen_kind(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST)); *kind) said += std::string(", on a screen that is ") + kind;
    return said;
}
#else
Sight look_at(::SDL_Window*, std::string* figures) { return figures->clear(), Sight::Unknown; }
std::string system_facts(::SDL_Window*) { return {}; }
#endif

}  // namespace qilin::platform
