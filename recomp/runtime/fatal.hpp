// What stopped the runtime, for a system that has to show it: on iPadOS
// nobody sees the log, so the stop is shown in a message before the app ends
// (platform/ios.cpp sets the hook). Elsewhere nothing is set, and a stop is
// only what it always was, a line in the log.
//
// Runtime code: no std::format.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdio>
#include <string_view>

namespace qilin {

inline void (*g_fatal_hook)(const char* message) = nullptr;
// Keeps a stop to show at the next start (iPadOS: a stop in a fault handler,
// or on a thread that can't show a message). Called from the fault handler,
// so the hook may only write(2) and the like: no allocation, no locks. A
// freeze is kept too (kFroze, host/kept_report.cpp); a length of 0: it is over.
inline void (*g_keep_stop_hook)(const char* message, size_t length) = nullptr;

inline constexpr std::string_view kFroze = "the game froze";

// Called just before a stop outside the host's own code (the renderer's, over
// a lost GPU) ends the program: the host's part of the report, and the time
// a save being written needs (set in host/crash.cpp).
inline void (*g_before_stop)() = nullptr;

// Set while a thread of its own writes the log (host/log_thread.cpp).
inline void (*g_finish_log)(bool in_handler) = nullptr;
// All that stdout and stderr were given is where it goes, and what they are
// given from now on goes there at once: before a stop's or a crash's report,
// and before an end without exit's handlers. `in_handler`: from a signal
// handler, where only the system may be called. A place that takes nothing
// for three seconds isn't waited for.
inline void finish_log(bool in_handler = false) {
    if (g_finish_log) g_finish_log(in_handler);
    else if (!in_handler) std::fflush(stdout);
}

// The run's exit code once the game is closing and what the player keeps
// (saves, settings) is written, -1 before (host::shutdown_player sets it).
// Only the graphics driver's tear-down and the process's end are left then,
// and a program that falls there, or never comes back, ends with this code:
// nothing was lost, and the launcher would say that the game had stopped.
inline std::atomic<int> g_leaving{-1};

// What the log says of this thread's stop beside the message (rt::trap's
// registers), for a report kept elsewhere; set just before report_fatal.
inline thread_local std::string_view g_stop_details;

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
