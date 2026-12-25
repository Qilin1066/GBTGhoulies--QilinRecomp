// The session's end on Windows (session_end.hpp).
//
// A program that has loaded user32 is never sent CTRL_LOGOFF_EVENT or
// CTRL_SHUTDOWN_EVENT, and SDL answers neither window message: the process was
// ended where it stood, with what was played since the last save.
#include "session_end.hpp"

#include <atomic>
#include <cstdio>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace qilin::host {
namespace {
std::atomic<bool> g_ending{false};

#if defined(_WIN32)
constexpr wchar_t kClass[] = L"QilinSessionEnd";
std::atomic<HWND> g_window{nullptr};
std::atomic<void (*)()> g_ask{nullptr};
std::atomic<DWORD> g_limit{0};

LRESULT CALLBACK on_message(HWND window, UINT message, WPARAM w, LPARAM l) {
    switch (message) {
    case WM_QUERYENDSESSION: return TRUE;  // (another program may still refuse: nothing is done yet)
    case WM_ENDSESSION:
        if (w) {
            session_ends();
            if (void (*const ask)() = g_ask.load()) ask();
            // The system may end the process as soon as this returns. The
            // game's own thread ends it before, and this one with it.
            Sleep(g_limit.load());
        }
        return 0;
    case WM_CLOSE: return 0;  // (the game's window gets one too, and answers it)
    default: return DefWindowProcW(window, message, w, l);
    }
}

DWORD WINAPI wait_for_it(void*) {
    const HINSTANCE program = GetModuleHandleW(nullptr);
    WNDCLASSW kind{};
    kind.lpfnWndProc = on_message;
    kind.hInstance = program;
    kind.lpszClassName = kClass;
    // A top-level window (one for messages only isn't told), never shown: no
    // place in the taskbar, no focus.
    HWND window = nullptr;
    if (RegisterClassW(&kind)) window = CreateWindowExW(WS_EX_TOOLWINDOW, kClass, L"", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, program, nullptr);
    if (!window) {
        std::fprintf(stderr, "qilin: signing out of Windows won't be noticed (error %lu)\n", static_cast<unsigned long>(GetLastError()));
        return 0;
    }
    g_window = window;
    for (MSG message; GetMessageW(&message, nullptr, 0, 0) > 0;) DispatchMessageW(&message);
    return 0;
}
#endif
}  // namespace

bool session_ending() { return g_ending.load(); }
void session_ends() { g_ending.store(true); }

#if defined(_WIN32)
void watch_session_end(void (*ask)(), std::chrono::milliseconds limit) {
    g_limit = static_cast<DWORD>(limit.count());
    if (g_ask.exchange(ask)) return;
    if (const HANDLE thread = CreateThread(nullptr, 0, wait_for_it, nullptr, 0, nullptr)) CloseHandle(thread);
    else std::fprintf(stderr, "qilin: signing out of Windows won't be noticed (error %lu)\n", static_cast<unsigned long>(GetLastError()));
}
void* session_window() { return g_window.load(); }
#else
void watch_session_end(void (*)(), std::chrono::milliseconds) {}
void* session_window() { return nullptr; }
#endif

}  // namespace qilin::host
