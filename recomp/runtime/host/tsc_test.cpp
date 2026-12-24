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
        // The time away has the sleep in the pause as well, and another app in front; a sleep within that isn't twice in it.
        if (game_clock_away(t + 20s) != 9950ms + 18950ms) return 14;
        const auto from = game_clock_away(t + 20s);
        game_left(true);
        game_clock_look(t + 40s);
        game_left(false);
        const auto left = game_clock_away(t + 40s) - from;
        if (left < 0ns || left > 5s) return 15;
        // How often it slept: the two gaps above where the steady clock runs on in a sleep (in the pause too, but not
        // the one with another app in front); elsewhere the other clock alone tells, once for each.
        const auto slept = times_slept(t + 40s);
#if defined(__linux__)
        if (slept != 0) return 16;
#else
        if (slept != 2) return 16;
#endif
        game_clock_look(t + 41s, 100s);
        const auto from_here = times_slept(t + 41s);
        game_clock_look(t + 42s, 100s + 5ms);
        if (times_slept(t + 42s) != from_here) return 17;
        game_clock_look(t + 43s, 8h);
        game_clock_look(t + 44s, 8h);
        if (times_slept(t + 44s) != from_here + 1) return 18;
        if (!woke_lately(t + 80s) || woke_lately(t + 104s)) return 19;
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
