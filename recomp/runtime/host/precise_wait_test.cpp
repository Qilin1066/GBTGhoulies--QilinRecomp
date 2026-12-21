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

    qilin::host::clock::use_virtual();
    const auto long_deadline = Clock::now() + 2s;
    precise_wait_until(long_deadline);
    if (Clock::now() >= long_deadline) return 1;
    return 0;
}
