// sched::precise_wait_until: the last stretch of a frame's wait, to the
// frame's time within a few microseconds (sched.hpp).
#include "sched.hpp"

#include <thread>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

namespace qilin::host::sched {

void precise_wait_until(Clock::time_point t) {
    using namespace std::chrono;
    // Most of it asleep (a high-resolution timer on Windows, whose ordinary
    // sleeps end on the system's timer tick), the last 2 ms spinning: the
    // timer's short waits still ended up to 1.7 ms late in the self test.
    constexpr auto kSpin = milliseconds(2);
#if defined(_WIN32)
    static thread_local HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (const auto left = t - kSpin - Clock::now(); timer && left > Clock::duration::zero()) {
        LARGE_INTEGER due;
        due.QuadPart = -std::max<long long>(1, duration_cast<nanoseconds>(left).count() / 100);  // relative, 100 ns units
        if (SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) WaitForSingleObject(timer, INFINITE);
    }
#else
    if (Clock::now() < t - kSpin) std::this_thread::sleep_until(t - kSpin);
#endif
    while (Clock::now() < t) std::this_thread::yield();
}

}  // namespace qilin::host::sched
