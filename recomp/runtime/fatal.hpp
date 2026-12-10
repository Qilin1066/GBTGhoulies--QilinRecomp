// What stopped the runtime, for a system that has to show it: on iPadOS
// nobody sees the log, so the stop is shown in a message before the app ends
// (platform/ios.cpp sets the hook). Elsewhere nothing is set, and a stop is
// only what it always was, a line in the log.
//
// Runtime code: no std::format.
#pragma once

#include <cstddef>

namespace qilin {

inline void (*g_fatal_hook)(const char* message) = nullptr;
// Keeps a stop to show at the next start (iPadOS: a stop in a fault handler,
// or on a thread that can't show a message). Called from the fault handler,
// so the hook may only write(2) and the like: no allocation, no locks.
inline void (*g_keep_stop_hook)(const char* message, size_t length) = nullptr;

// Called just before the runtime ends the program over `message`.
inline void report_fatal(const char* message) {
    if (g_fatal_hook) g_fatal_hook(message);
}
// The same for a stop in a fault handler (guest_ram.cpp): `message` is
// `length` bytes, not terminated.
inline void keep_stop(const char* message, size_t length) {
    if (g_keep_stop_hook) g_keep_stop_hook(message, length);
}

}  // namespace qilin
