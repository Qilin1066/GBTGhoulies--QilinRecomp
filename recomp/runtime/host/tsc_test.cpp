#include "clock.hpp"
#include "host.hpp"

#include <chrono>
#include <cstdio>

int main() {
    using namespace std::chrono_literals;
    using namespace qilin::host;
    // The computer asleep for ten seconds between two of the clock thread's
    // looks: all but a moment of it left out, once, whoever reads first; a
    // look a second later finds nothing more; in a pause it's the pause's.
    {
        const auto t = clock::now();
        if (game_clock_slept(t + 1h) != 0ns) return 10;  // (no look yet)
        game_clock_look(t - 10s);
        if (game_clock_stopped(t) != 9950ms || game_clock_slept(t) != 9950ms) return 11;
        game_clock_look(t + 1s);
        if (game_clock_slept(t + 1s) != 9950ms) return 12;
        game_clock_pause(true);
        game_clock_look(t + 20s);
        game_clock_pause(false);
        if (game_clock_slept(t + 20s) != 9950ms) return 13;
    }
    clock::use_virtual();
    clock::spend(1ms);
    game_clock_pause(true);
    clock::spend(2ms);
    if (tsc_now() != 0) return 1;
    clock::spend(1ms);
    if (tsc_now() != 0) return 2;
    game_clock_pause(false);
    if (tsc_now() != 0) return 3;
    clock::spend(1ms);
    if (tsc_now() != 733333) return 4;
    const auto before = tsc_now();
    if (qilin::rt::rdtsc(0) <= before || qilin::rt::rdtsc(0) <= before + 14) return 5;
    std::puts("tsc_test: passed");
}
