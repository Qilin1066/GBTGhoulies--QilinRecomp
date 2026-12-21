// Which build this is, in one line: "<title> QilinRecomp <version> (<system>
// <processor>)", such as "Grabbed by the Ghoulies QilinRecomp 0.52.5 (Linux
// x86-64)". It is the log's first line, and it comes again with every stop
// and crash report, so a log, or a report pasted on its own, names the
// release it came from. host::announce_build (host/crash.cpp, in the player
// kit's library with the project's version) makes it as the program starts.
// The same file in GBTGhoulies--QilinRecomp, BarbieWildHorseRescue--QilinRecomp
// and SimsponsRoadRage--QilinRecomp.
//
// Runtime code: no std::format.
#pragma once

#include <cstddef>
#include <cstdio>

namespace qilin {

// The system and processor the program was compiled for.
#if defined(_WIN32)
inline constexpr const char* kBuildSystem = "Windows";
#elif defined(__ANDROID__)
inline constexpr const char* kBuildSystem = "Android";
#elif defined(QILIN_IOS)
inline constexpr const char* kBuildSystem = "iOS";
#elif defined(__APPLE__)
inline constexpr const char* kBuildSystem = "macOS";
#elif defined(__linux__)
inline constexpr const char* kBuildSystem = "Linux";
#else
inline constexpr const char* kBuildSystem = "unknown system";
#endif
#if defined(__x86_64__) || defined(_M_X64)
inline constexpr const char* kBuildProcessor = "x86-64";
#elif defined(__aarch64__) || defined(_M_ARM64)
inline constexpr const char* kBuildProcessor = "ARM64";
#else
inline constexpr const char* kBuildProcessor = "unknown processor";
#endif

// The line, without its end; empty until announce_build. Made once, before
// any thread or fault handler reads it: a handler writes it as it is.
inline char g_build_line[256] = "";
inline size_t g_build_line_size = 0;

// The line and its end on `f` (stderr, before a stop's own line), if made.
inline void say_build_line(std::FILE* f) {
    if (g_build_line_size) std::fprintf(f, "%s\n", g_build_line);
}

}  // namespace qilin
