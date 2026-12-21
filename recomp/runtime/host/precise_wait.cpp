// sched::precise_wait_until: the last stretch of a frame's wait, to the
// frame's time within a few microseconds (sched.hpp).
#include "sched.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>

#include "clock.hpp"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

namespace {
struct WaitTimer {
    HANDLE handle = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                          TIMER_MODIFY_STATE | SYNCHRONIZE);
    ~WaitTimer() { if (handle) CloseHandle(handle); }
};
}
#endif

namespace qilin::host::sched {

void precise_wait_until(Clock::time_point t) {
    using namespace std::chrono;
    // Virtual time moves only as the guest does: nothing to wait for here.
    if (clock::is_virtual()) return;
    // Most of it asleep (a high-resolution timer on Windows, whose ordinary
    // sleeps end on the system's timer tick), the last 2 ms spinning: the
    // timer's short waits still ended up to 1.7 ms late in the self test.
    constexpr auto kSpin = milliseconds(2);
#if defined(_WIN32)
    if (const auto left = t - kSpin - Clock::now(); left > Clock::duration::zero()) {
        static thread_local WaitTimer timer;
        LARGE_INTEGER due;
        due.QuadPart = -std::max<long long>(1, duration_cast<nanoseconds>(left).count() / 100);  // relative, 100 ns units
        if (!timer.handle || !SetWaitableTimer(timer.handle, &due, 0, nullptr, nullptr, FALSE) ||
            WaitForSingleObject(timer.handle, INFINITE) != WAIT_OBJECT_0)
            std::this_thread::sleep_until(t - kSpin);
    }
    // The spin keeps the processor, at a raised priority, rather than
    // yielding it at each look at the clock: on a machine busy with other
    // programs a yielded thread got no boost back, and waited for its turn
    // for up to 2.8 s (the system's rescue of starved threads comes after
    // about 4 s). At most kSpin of it.
    if (Clock::now() < t) {
        const HANDLE self = GetCurrentThread();
        const int was = GetThreadPriority(self);
        const bool raised = was != THREAD_PRIORITY_ERROR_RETURN && was < THREAD_PRIORITY_HIGHEST && SetThreadPriority(self, THREAD_PRIORITY_HIGHEST);
        while (Clock::now() < t) YieldProcessor();
        if (raised) SetThreadPriority(self, was);
    }
#else
    if (Clock::now() < t - kSpin) std::this_thread::sleep_until(t - kSpin);
    while (Clock::now() < t) std::this_thread::yield();
#endif
}

void run_above_background() {
#if defined(_WIN32)
    const char* e = std::getenv("QILIN_PRIORITY");
    if (e && std::strcmp(e, "normal") == 0) return;
    if (!SetPriorityClass(GetCurrentProcess(), ABOVE_NORMAL_PRIORITY_CLASS))
        std::fprintf(stderr, "qilin: the process's priority stays normal (error %lu)\n", (unsigned long)GetLastError());
#endif
}

}  // namespace qilin::host::sched
