// A crash in native code, or an exception nobody caught, leaves a line on
// stderr (the launcher's run.log) saying what it was and where, before the
// system ends the program as it would have. From ApbArcade--QilinRecomp's
// app/crash.cpp (itself Toy Commander's and Metropolis Street Racer's) and
// Ridge Racer 7's fault reports.
//
// A fault in guest memory isn't one of these: guest_ram.cpp's handler stops
// the run over it, naming the guest address, before anything here sees it
// (on Windows its vectored handler runs first; elsewhere it passes a fault
// outside guest memory on to the handler installed before it, this one).
//
// Each of those lines comes after the build's (build_line.hpp), so the end
// of run-errors.log, pasted on its own, names the release; announce_build
// makes that line first thing.
//
// Runtime code: no std::format.
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <initializer_list>

#include "build_line.hpp"
#include "host.hpp"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <signal.h>
#include <unistd.h>

#include <cstddef>
#include <vector>
#endif

#ifndef QILIN_VERSION
#error "QILIN_VERSION: the project's version (CMakeLists.txt's project())"
#endif

namespace qilin::host {
namespace {

#if defined(_WIN32)
// The filter this one replaced: the C runtime's own. A C++ exception nobody
// caught reaches the filter first, as a Windows exception (Microsoft's code,
// or GCC's and Clang's "GCC" ones), and it is the runtime's filter that turns
// it into std::terminate, where terminated() below has its message. So that
// one is always called on, and a C++ exception is left to it without a line
// here (a filter that returned without it ended the program before
// std::terminate was reached).
LPTOP_LEVEL_EXCEPTION_FILTER g_runtime_filter = nullptr;
std::atomic<bool> g_crashed{false};

LONG WINAPI crashed(EXCEPTION_POINTERS* e) {
    const DWORD code = e->ExceptionRecord->ExceptionCode;
    const bool cpp_exception = code == 0xE06D7363 || (code & 0x20FFFFFF) == 0x20474343;
    if (!cpp_exception && !g_crashed.exchange(true)) {
        // Where, as the module and the offset in it (what a debugger or the
        // build's PDB turns into a function), and for an access violation the
        // address it read or wrote. A stack overflow runs this on the stack's
        // guarantee (guard_thread_stack): nothing here needs much.
        void* const at = e->ExceptionRecord->ExceptionAddress;
        HMODULE module = nullptr;
        char name[MAX_PATH] = "?";
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, static_cast<LPCSTR>(at),
                               &module) &&
            module) {
            char path[MAX_PATH];
            if (const DWORD n = GetModuleFileNameA(module, path, MAX_PATH); n > 0 && n < MAX_PATH) {
                const char* base = path;
                for (const char* p = path; *p; ++p)
                    if (*p == '\\' || *p == '/') base = p + 1;
                std::snprintf(name, sizeof name, "%s", base);
            }
        }
        const unsigned long long offset = module ? static_cast<unsigned long long>(uintptr_t(at) - uintptr_t(module)) : 0;
        char access[96] = "";
        // What the code is, for the common ones (a player pasting the line
        // can't look a number up): the access's kind and address for an
        // access violation.
        if (code == EXCEPTION_STACK_OVERFLOW) std::snprintf(access, sizeof access, " (stack overflow)");
        else if (code == EXCEPTION_INT_DIVIDE_BY_ZERO) std::snprintf(access, sizeof access, " (integer division by zero)");
        else if (code == EXCEPTION_ILLEGAL_INSTRUCTION) std::snprintf(access, sizeof access, " (illegal instruction)");
        else if (code == EXCEPTION_IN_PAGE_ERROR) std::snprintf(access, sizeof access, " (a mapped file's page couldn't be read)");
        if (code == EXCEPTION_ACCESS_VIOLATION && e->ExceptionRecord->NumberParameters >= 2) {
            const ULONG_PTR kind = e->ExceptionRecord->ExceptionInformation[0];
            std::snprintf(access, sizeof access, " (%s host address %p)", kind == 0 ? "reading" : kind == 1 ? "writing" : "executing",
                          reinterpret_cast<void*>(e->ExceptionRecord->ExceptionInformation[1]));
        }
        say_build_line(stderr);
        std::fprintf(stderr, "qilin: crashed: exception %08lX%s at %p (%s+0x%llX), thread %lu\n", static_cast<unsigned long>(code),
                     access, at, name, offset,
                     static_cast<unsigned long>(GetCurrentThreadId()));
        char where[512];
        std::fwrite(where, 1, describe_fault(where, sizeof where, uintptr_t(at)), stderr);
        std::fflush(stderr);
        settle_file_work();   // a save the game was writing keeps its history's copy
        std::fflush(stdout);  // the log's last lines: the system ends the process without the C runtime's exit
    }
    return g_runtime_filter ? g_runtime_filter(e) : EXCEPTION_CONTINUE_SEARCH;
}
#else
// Only what a signal handler may call: the line is put together by hand and
// written with write(). The handler is taken off as it's entered
// (SA_RESETHAND), so returning runs the instruction again and the system
// ends the program as it would have (with its core dump or crash report).
void crashed(int sig, siginfo_t* info, void* context) {
    [[maybe_unused]] const ssize_t build = write(2, g_build_line, g_build_line_size);
    char line[160] = "\n";  // the build line's end (nothing written before announce_build)
    size_t n = g_build_line_size ? 1 : 0;
    const auto text = [&](const char* t) {
        while (*t && n < sizeof line - 1) line[n++] = *t++;
    };
    const auto hex = [&](unsigned long long v, int digits) {
        for (int k = digits - 1; k >= 0 && n < sizeof line - 1; --k) line[n++] = "0123456789ABCDEF"[(v >> (4 * k)) & 15u];
    };
    text("qilin: crashed: signal ");
    hex(static_cast<unsigned>(sig), 2);
    // Its name, which a player pasting the line can't look up for a number
    // (SIGBUS is 7 on Linux and 10 on macOS).
    text(sig == SIGSEGV ? " (hex, SIGSEGV: a bad memory access)"
         : sig == SIGBUS ? " (hex, SIGBUS: a bad memory access)"
         : sig == SIGILL ? " (hex, SIGILL: an illegal instruction)"
         : sig == SIGFPE ? " (hex, SIGFPE: an arithmetic error)"
                         : " (hex)");
    text(" at host address ");
    hex(reinterpret_cast<unsigned long long>(info ? info->si_addr : nullptr), 16);
    text("\n");
    [[maybe_unused]] const ssize_t written = write(2, line, n);
    // The address above is the memory's (or the instruction's, for SIGILL
    // and SIGFPE); the code's, and the game's function, are what find it.
    char where[512];
    [[maybe_unused]] const ssize_t place = write(2, where, describe_fault(where, sizeof where, fault_pc(context)));
    settle_file_work();  // a save the game was writing keeps its history's copy
    // guest_ram.cpp's handler calls this one for a fault outside guest
    // memory and returns: the default taken back here, so the fault, coming
    // again, ends the process instead of coming back here.
    signal(sig, SIG_DFL);
}
#endif

// An exception nobody caught (a std::filesystem error, no memory): what it
// says, before the program ends as it would have.
[[noreturn]] void terminated() {
    say_build_line(stderr);
    if (const std::exception_ptr e = std::current_exception()) {
        try {
            std::rethrow_exception(e);
        } catch (const std::exception& x) {
            std::fprintf(stderr, "qilin: stopped by an exception nobody caught: %s\n", x.what());
        } catch (...) {
            std::fprintf(stderr, "qilin: stopped by an exception nobody caught\n");
        }
    } else {
        std::fprintf(stderr, "qilin: std::terminate was called\n");
    }
    std::fflush(nullptr);
    settle_file_work();  // a save the game was writing keeps its history's copy
    std::abort();
}

}  // namespace

void announce_build(const char* title) {
    if (g_build_line_size) return;
    const int n = std::snprintf(g_build_line, sizeof g_build_line, "%s QilinRecomp %s (%s %s)", title, QILIN_VERSION, kBuildSystem,
                                kBuildProcessor);
    g_build_line_size = n > 0 ? std::min(size_t(n), sizeof g_build_line - 1) : 0;
#if defined(QILIN_IOS)
    // Said once, by platform::ios::start, after it has put stdout where it
    // stays (log.txt, or the console with QILIN_LOG=console).
#else
    std::printf("%s\n", g_build_line);
    std::fflush(stdout);
    say_build_line(stderr);
#endif
}

void report_crashes() {
    std::set_terminate(terminated);
#if defined(_WIN32)
    const LPTOP_LEVEL_EXCEPTION_FILTER before = SetUnhandledExceptionFilter(crashed);
    if (before != crashed) g_runtime_filter = before;
#else
    struct sigaction action {};
    action.sa_sigaction = crashed;
    // On the thread's alternate stack (guard_thread_stack): a stack overflow
    // faults with no room left on the thread's own stack to run the handler.
    action.sa_flags = SA_SIGINFO | SA_RESETHAND | SA_ONSTACK;
    sigemptyset(&action.sa_mask);
    for (const int sig : {SIGSEGV, SIGBUS, SIGILL, SIGFPE}) sigaction(sig, &action, nullptr);
#endif
    guard_thread_stack();
}

void guard_thread_stack() {
#if defined(_WIN32)
    // Room for the filter's line when the thread's stack is used up: without
    // it a stack overflow ends the process with nothing said.
    ULONG size = 64 * 1024;
    SetThreadStackGuarantee(&size);
#else
    // The same elsewhere: an alternate signal stack for this thread, which
    // the crash handler and guest_ram.cpp's fault handler (both SA_ONSTACK)
    // run on, so a stack overflow is still reported in run-errors.log.
    // Released when the thread ends.
    struct AltStack {
        std::vector<char> memory;
        bool installed = false;
        AltStack() : memory(size_t(64) * 1024) {
            stack_t ss{};
            ss.ss_sp = memory.data();
            ss.ss_size = memory.size();
            installed = sigaltstack(&ss, nullptr) == 0;
        }
        ~AltStack() {
            if (!installed) return;
            stack_t ss{};
            ss.ss_flags = SS_DISABLE;
            sigaltstack(&ss, nullptr);
        }
        AltStack(const AltStack&) = delete;
        AltStack& operator=(const AltStack&) = delete;
    };
    thread_local AltStack alt;
    (void)alt;
#endif
}

}  // namespace qilin::host
