#include "clock.hpp"
#include "host.hpp"

#include <chrono>
#include <cstdio>

int main() {
    using namespace std::chrono_literals;
    using namespace qilin::host;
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
