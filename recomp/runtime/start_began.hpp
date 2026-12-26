// The start's first step (start_steps.hpp), for the source file with main: on
// Windows its loading by the system is part of the start.
#pragma once

#include "start_steps.hpp"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace qilin {

inline void start_began() {
    if (!start_steps()) return;
#if defined(_WIN32)
    FILETIME made{}, ended{}, kernel{}, user{}, now{};
    if (GetProcessTimes(GetCurrentProcess(), &made, &ended, &kernel, &user)) {
        GetSystemTimeAsFileTime(&now);
        const auto ticks = [](const FILETIME& t) { return double((unsigned long long)(t.dwHighDateTime) << 32 | t.dwLowDateTime); };
        g_start_before = (ticks(now) - ticks(made)) / 1e4;
    }
#endif
    start_step("main");
}

}  // namespace qilin
