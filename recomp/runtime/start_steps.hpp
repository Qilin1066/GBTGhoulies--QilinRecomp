// The start by steps, for a developer: QILIN_START_STEPS=1 logs each of them
// as it is reached, with the milliseconds since the program began and since
// the step before. Without it a step costs one test.
#pragma once

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <mutex>

namespace qilin {

inline bool start_steps() {
    static const bool on = [] {
        const char* e = std::getenv("QILIN_START_STEPS");
        return e && *e && *e != '0';
    }();
    return on;
}

// The milliseconds the program had been there before the first step
// (start_began.hpp), where the system says.
inline double g_start_before = 0;

inline void start_step(const char* name) {
    if (!start_steps()) return;
    static std::mutex lock;
    const std::lock_guard<std::mutex> hold(lock);
    using Clock = std::chrono::steady_clock;
    static const Clock::time_point began = Clock::now();
    static double last = 0;
    const double at = g_start_before + std::chrono::duration<double, std::milli>(Clock::now() - began).count();
    std::fprintf(stderr, "qilin: start: %8.1f ms (+%.1f) %s\n", at, at - last, name);
    last = at;
}

}  // namespace qilin
