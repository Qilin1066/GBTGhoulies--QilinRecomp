#include "clock.hpp"
#include "sched.hpp"

#include <cstdio>
#include <thread>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

int main() {
    using qilin::host::sched::Clock;
    using qilin::host::sched::precise_wait_until;
    using namespace std::chrono_literals;

    auto wait = [] { precise_wait_until(Clock::now() + 5ms); };
    std::thread(wait).join();  // warm up the thread runtime before measuring
#ifdef _WIN32
    DWORD before = 0, after = 0;
    if (!GetProcessHandleCount(GetCurrentProcess(), &before)) return 1;
    for (int i = 0; i < 16; ++i) std::thread(wait).join();
    if (!GetProcessHandleCount(GetCurrentProcess(), &after) || after > before + 1) {
        std::fprintf(stderr, "frame waits kept thread timer handles: %lu before, %lu after\n",
                     static_cast<unsigned long>(before), static_cast<unsigned long>(after));
        return 1;
    }
#endif
    const auto deadline = Clock::now() + 5ms;
    precise_wait_until(deadline);
    if (Clock::now() < deadline) return 1;

    // Sparing the processor: never early, and the spin follows the lateness.
    qilin::host::sched::spare_processor(true);
    for (int i = 0; i < 8; ++i) {
        const auto end = Clock::now() + 5ms;
        precise_wait_until(end);
        if (Clock::now() < end) return 1;
    }
    qilin::host::sched::spare_processor(false);
    using qilin::host::sched::next_spin;
    auto spin = next_spin(2000us, 50us, 300us);
    if (spin >= 2000us || spin < 1800us) return 1;
    for (int i = 0; i < 200; ++i) spin = next_spin(spin, 50us, 300us);
    if (spin < 300us || spin > 320us) return 1;
    if (next_spin(spin, 700us, 300us) != 1400us || next_spin(spin, 9000us, 300us) != 2000us) return 1;

    // The clock moved on by itself: a wait's end is its time, and takes the host no longer.
    {
        namespace clock = qilin::host::clock;
        if (clock::ahead() != 0ns) return 1;
        const auto from = clock::now(), host = Clock::now();
        clock::leap(10s);
        clock::leap(-1s);  // never back
        if (clock::ahead() != 10s || clock::now() - from < 10s) return 1;
        const auto end = clock::now() + 5ms;
        precise_wait_until(end);
        if (clock::now() < end || Clock::now() - host > 5s) return 1;
    }

    qilin::host::clock::use_virtual();
    const auto virtual_now = qilin::host::clock::now();
    qilin::host::clock::leap(1s);
    if (qilin::host::clock::now() != virtual_now) return 1;
    const auto long_deadline = Clock::now() + 2s;
    precise_wait_until(long_deadline);
    if (Clock::now() >= long_deadline) return 1;
    return 0;
}
