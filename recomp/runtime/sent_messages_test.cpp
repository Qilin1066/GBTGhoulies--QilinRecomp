// A graphics driver's message to the window, sent from the render thread while
// the window's thread waits for that thread: answered from the wait, not held
// up until the wait is over (sent_messages.hpp). Windows'; elsewhere the wait alone.
#include "sent_messages.hpp"

#include <cstdio>
#include <thread>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

int main() {
    std::mutex m;
    std::condition_variable done;
    bool ready = false;
    int answered = 0;
    constexpr int kSent = 3;
#if defined(_WIN32)
    const HWND window = CreateWindowExW(0, L"STATIC", L"window", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
#endif
    std::thread other([&] {
        int said = 0;
        for (int k = 0; k < kSent; ++k) {
#if defined(_WIN32)
            DWORD_PTR length = 0;
            said += SendMessageTimeoutW(window, WM_GETTEXTLENGTH, 0, 0, SMTO_NORMAL, 2000, &length) != 0 && length == 6;
#else
            ++said;
#endif
        }
        const std::lock_guard<std::mutex> hold(m);
        answered = said, ready = true;
        done.notify_all();
    });
    {
        std::unique_lock<std::mutex> hold(m);
        qilin::wait_answering(done, hold, [&] { return ready; });
    }
    other.join();
#if defined(_WIN32)
    if (window) DestroyWindow(window);
#endif
    std::printf("the window's messages: %d of %d answered during the wait\n", answered, kSent);
    return answered == kSent ? 0 : 1;
}
