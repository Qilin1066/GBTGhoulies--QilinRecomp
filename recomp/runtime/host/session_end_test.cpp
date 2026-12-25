// Signing out of Windows (session_end.hpp): the game is asked to quit only once
// the session does end, and is waited for.
#include "session_end.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <thread>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

int main() {
    namespace host = qilin::host;
    static std::atomic<int> asked{0};
    int failures = 0;
    const auto check = [&](bool good, const char* what) {
        if (!good) std::fprintf(stderr, "failed: %s\n", what), ++failures;
    };
    host::watch_session_end([] { ++asked; }, std::chrono::milliseconds(200));
#if defined(_WIN32)
    for (int k = 0; k < 500 && !host::session_window(); ++k) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    const HWND window = static_cast<HWND>(host::session_window());
    check(window != nullptr, "a window");
    check(!IsWindowVisible(window), "never seen");
    check(GetAncestor(window, GA_PARENT) == GetDesktopWindow(), "a top-level one (one for messages only isn't told)");
    check(SendMessageW(window, WM_QUERYENDSESSION, 0, 0) == TRUE, "the session may end");
    SendMessageW(window, WM_ENDSESSION, FALSE, 0);
    check(asked == 0 && !host::session_ending(), "another program refused: nothing is asked");
    const auto from = std::chrono::steady_clock::now();
    SendMessageW(window, WM_ENDSESSION, TRUE, 0);
    check(asked == 1 && host::session_ending(), "the session ends: asked once");
    check(std::chrono::steady_clock::now() - from >= std::chrono::milliseconds(150), "Windows is held meanwhile");
#else
    check(!host::session_window() && !host::session_ending() && asked == 0, "nothing to watch on other systems");
#endif
    if (!failures) std::printf("the session's end is heard of\n");
    return failures != 0;
}
