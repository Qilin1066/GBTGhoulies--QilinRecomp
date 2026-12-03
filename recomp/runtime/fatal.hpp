// What stopped the runtime, for a system that has to show it: on iPadOS
// nobody sees the log, so the stop is shown in a message before the app ends
// (platform/ios.cpp sets the hook). Elsewhere nothing is set, and a stop is
// only what it always was, a line in the log.
//
// Runtime code: no std::format.
#pragma once

namespace qilin {

inline void (*g_fatal_hook)(const char* message) = nullptr;

// Called just before the runtime ends the program over `message`.
inline void report_fatal(const char* message) {
    if (g_fatal_hook) g_fatal_hook(message);
}

}  // namespace qilin
