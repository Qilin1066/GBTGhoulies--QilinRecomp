// A test program that falls says where: the last checks it had come to, by line
// (a helper's own come after its caller's), the last one's words, and the calls that led there by their functions' names. (On
// GitHub's machines the log is all there is of it, and "SegFault" with the
// last line printed left some eighty checks to choose from.) The runtime's own
// report, with the address, comes after it (crash.cpp).
//
// For tests alone. Runtime code: no std::format.
#pragma once

#include <atomic>
#include <csignal>
#include <cstdint>
#include <cstdio>

#include "host.hpp"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <dbghelp.h>
#else
#include <unistd.h>
#endif

// AddressSanitizer reports falls itself (GCC and MSVC say so by a macro, Clang by a feature).
#if defined(__SANITIZE_ADDRESS__)
#define QILIN_TEST_ASAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define QILIN_TEST_ASAN 1
#endif
#endif

namespace qilin::host::test {

inline std::atomic<int> g_lines[4];                     // of the checks begun last, on any thread
inline std::atomic<unsigned> g_checks{0};               // how many were begun
inline std::atomic<const char*> g_check{"(none yet)"};  // the last one's words
inline void at_check(int line, const char* words) {
    g_lines[g_checks.fetch_add(1, std::memory_order_relaxed) % 4].store(line, std::memory_order_relaxed);
    g_check.store(words, std::memory_order_relaxed);
}

inline void say_check() {
    char line[400];
    const unsigned at = g_checks.load();
    const int n = std::snprintf(line, sizeof line, "\nthe test fell at or after its checks in lines %d, %d, %d, %d: %.300s\n", g_lines[at % 4].load(),
                                g_lines[(at + 1) % 4].load(), g_lines[(at + 2) % 4].load(), g_lines[(at + 3) % 4].load(), g_check.load());
#if defined(_WIN32)
    std::fwrite(line, 1, size_t(n), stderr);
    std::fflush(stderr);
#else
    [[maybe_unused]] const ssize_t written = write(2, line, size_t(n));
#endif
}

#if defined(_WIN32)
inline LPTOP_LEVEL_EXCEPTION_FILTER g_report = nullptr;  // crash.cpp's
inline DWORD g_main_thread = 0;

inline void say_place(const char* what, uintptr_t at) {
    alignas(SYMBOL_INFO) char room[sizeof(SYMBOL_INFO) + 256] = {};
    auto* const symbol = reinterpret_cast<SYMBOL_INFO*>(room);
    symbol->SizeOfStruct = sizeof(SYMBOL_INFO), symbol->MaxNameLen = 255;
    DWORD64 past = 0;
    // (The place in the module as well: a file's own functions aren't among the
    // names, and one of them shows as the nearest public one before it.)
    HMODULE module = nullptr;
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCSTR>(at), &module);
    const unsigned long long offset = module ? at - reinterpret_cast<uintptr_t>(module) : at;
    if (SymFromAddr(GetCurrentProcess(), at, &past, symbol))
        std::fprintf(stderr, "  %s %s%s +0x%llX (module +0x%llX)\n", what, past >= 0x1000 ? "near " : "", symbol->Name, static_cast<unsigned long long>(past), offset);
    else
        std::fprintf(stderr, "  %s %p (module +0x%llX)\n", what, reinterpret_cast<void*>(at), offset);
}
inline LONG WINAPI fell(EXCEPTION_POINTERS* e) {
    static std::atomic<bool> said{false};
    if (!said.exchange(true)) {
        say_check();
        const DWORD thread = GetCurrentThreadId();
        std::fprintf(stderr, "  exception %08lX on %s\n", static_cast<unsigned long>(e->ExceptionRecord->ExceptionCode),
                     thread == g_main_thread ? "the tests' own thread" : "another thread than the tests' own");
        std::fflush(stderr);
        // (The names need more stack than a used-up one has left: crash.cpp's line would be lost.)
        if (e->ExceptionRecord->ExceptionCode == EXCEPTION_STACK_OVERFLOW) return g_report ? g_report(e) : EXCEPTION_CONTINUE_SEARCH;
        SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS);
        SymInitialize(GetCurrentProcess(), nullptr, TRUE);
        say_place("in", uintptr_t(e->ExceptionRecord->ExceptionAddress));
#if defined(_M_X64) || defined(__x86_64__)
        CONTEXT c = *e->ContextRecord;
        for (int k = 0; k < 24 && c.Rip; ++k) {
            DWORD64 image = 0;
            if (const PRUNTIME_FUNCTION f = RtlLookupFunctionEntry(c.Rip, &image, nullptr)) {
                void* handler = nullptr;
                DWORD64 frame = 0;
                RtlVirtualUnwind(UNW_FLAG_NHANDLER, image, c.Rip, f, &c, &handler, &frame, nullptr);
            } else if (DWORD64 back = 0; k == 0 && ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(c.Rsp), &back, sizeof back, nullptr)) {
                c.Rip = back, c.Rsp += 8;  // a call to a bad address, or a function without a frame
            } else {
                break;
            }
            if (c.Rip) say_place("called from", uintptr_t(c.Rip));
        }
#endif
        std::fflush(stderr);
    }
    return g_report ? g_report(e) : EXCEPTION_CONTINUE_SEARCH;
}
inline void tell_crashes() {
    host::report_crashes();
    g_main_thread = GetCurrentThreadId();
    g_report = SetUnhandledExceptionFilter(fell);
}
#else
inline struct sigaction g_report[NSIG] = {};  // crash.cpp's
inline void fell(int signal_number, siginfo_t* info, void* context) {
    static std::atomic<bool> said{false};
    if (!said.exchange(true)) say_check();
    g_report[signal_number].sa_sigaction(signal_number, info, context);
}
inline void tell_crashes() {
    host::report_crashes();
    for (const int s : {SIGSEGV, SIGBUS, SIGILL, SIGFPE}) {
        struct sigaction action {};
        action.sa_sigaction = fell;
        action.sa_flags = SA_SIGINFO | SA_ONSTACK;
        sigemptyset(&action.sa_mask);
        sigaction(s, &action, &g_report[s]);
    }
}
#endif

}  // namespace qilin::host::test
