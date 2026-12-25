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
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <initializer_list>
#include <new>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>

#include "build_line.hpp"
#include "fatal.hpp"
#include "host.hpp"
#include "kept_report.hpp"
#include "start_up.hpp"
#include "trouble.hpp"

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

constexpr const char* kClosing = "qilin: the game was closing, with the saves and settings written: nothing is lost, and it isn't reported as a crash\n";

// The process gone at once, no exit handler or library's end run (they
// could wait for the very thread that is stuck).
[[noreturn]] void end_process(int code) {
    qilin::finish_log(true);
#if defined(_WIN32)
    TerminateProcess(GetCurrentProcess(), UINT(code));
#endif
    std::_Exit(code);
}

// A piece of a report: to the log, and to the file kept for the next start.
void say(std::string_view text) {
#if defined(_WIN32)
    std::fwrite(text.data(), 1, text.size(), stderr);
    std::fflush(stderr);
#else
    [[maybe_unused]] const ssize_t written = write(2, text.data(), text.size());
#endif
    kept_report::add(text);
}
// The build's line, which the kept file has already.
void begin_report() {
    kept_report::begin();
#if defined(_WIN32)
    say_build_line(stderr);
#else
    [[maybe_unused]] const ssize_t build = write(2, g_build_line, g_build_line_size);
    [[maybe_unused]] const ssize_t end = write(2, "\n", g_build_line_size ? 1 : 0);
#endif
}
// One report at a time: a second thread falling over the same bad data mixed
// its lines with the first's, or ended the process halfway through it. True
// for the first. Another thread waits here for the first to end the process
// (ten seconds at most: the first may want what this one holds); a fall within
// the report, on its own thread, isn't told again. (From a signal handler.)
#if defined(_WIN32)
using ThreadId = DWORD;
ThreadId this_thread() { return GetCurrentThreadId(); }
void pause_100ms() { Sleep(100); }
#else
using ThreadId = pthread_t;
ThreadId this_thread() { return pthread_self(); }
void pause_100ms() { usleep(100 * 1000); }
#endif
std::atomic<ThreadId> g_reporting{ThreadId{}};
bool report_begins() {
    ThreadId first{};
    if (g_reporting.compare_exchange_strong(first, this_thread())) return true;
    if (first == this_thread()) return false;
    for (int k = 0; k < 100; ++k) pause_100ms();
    return false;
}

std::atomic<bool> g_told{false};  // the report is out: std::abort after it adds none

// An abort nobody has reported: a library's own check (the C library's of its
// memory, a driver's), or one of ours after its line. (From a signal handler.)
void gave_up(std::string_view line = "qilin: crashed: the program or a library in it gave up (abort)\n") {
    if (g_leaving.load() >= 0 || !report_begins() || g_told.exchange(true)) return;
    begin_report();
    say(line);
    say(trouble_report());
    qilin::keep_stop(line.data() + 7, line.size() - 8);
    settle_file_work();  // a save the game was writing keeps its history's copy
}

#if defined(_WIN32)
// The filter this one replaced: the C runtime's own. A C++ exception nobody
// caught reaches the filter first, as a Windows exception (Microsoft's code,
// or GCC's and Clang's "GCC" ones), and it is the runtime's filter that turns
// it into std::terminate, where terminated() below has its message. So that
// one is always called on, and a C++ exception is left to it without a line
// here (a filter that returned without it ended the program before
// std::terminate was reached).
LPTOP_LEVEL_EXCEPTION_FILTER g_runtime_filter = nullptr;

// The calls that led to a crash, innermost first: each as the module and the
// offset in it, and the game's function where it is one (the lifted code
// has unwind data like any other). Last in the report: a damaged stack can
// end the program here, with the rest said.
void say_calls([[maybe_unused]] const CONTEXT& from) {
#if defined(_M_X64) || defined(__x86_64__)
    CONTEXT c = from;
    say("  called from:\n");
    for (int k = 0; k < 24 && c.Rip; ++k) {
        DWORD64 image = 0;
        if (PRUNTIME_FUNCTION f = RtlLookupFunctionEntry(c.Rip, &image, nullptr)) {
            void* handler = nullptr;
            DWORD64 frame = 0;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, image, c.Rip, f, &c, &handler, &frame, nullptr);
        } else if (k == 0) {  // a function without a frame, or a call to a bad address: its caller is on the stack
            DWORD64 back = 0;
            SIZE_T read = 0;
            if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(c.Rsp), &back, sizeof back, &read) || read != sizeof back) break;
            c.Rip = back;
            c.Rsp += 8;
        } else {
            break;
        }
        if (!c.Rip) break;
        HMODULE module = nullptr;
        char path[MAX_PATH] = "?";
        const char* base = path;
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCSTR>(c.Rip),
                               &module) && module && GetModuleFileNameA(module, path, MAX_PATH) < MAX_PATH)
            for (const char* p = path; *p; ++p)
                if (*p == '\\' || *p == '/') base = p + 1;
        uintptr_t past = 0;
        const uint32_t fn = g_lifted_function_at ? g_lifted_function_at(uintptr_t(c.Rip), &past) : 0;
        char line[MAX_PATH + 96];
        std::snprintf(line, sizeof line, "    %s+0x%llX", base, static_cast<unsigned long long>(c.Rip - uintptr_t(module)));
        say(line);
        if (fn) std::snprintf(line, sizeof line, " (the game's %08X +0x%llX)", fn, static_cast<unsigned long long>(past)), say(line);
        say("\n");
    }
#endif
}

LONG WINAPI crashed(EXCEPTION_POINTERS* e) {
    const DWORD code = e->ExceptionRecord->ExceptionCode;
    const bool cpp_exception = code == 0xE06D7363 || (code & 0x20FFFFFF) == 0x20474343;
    // Read first: what the calls below find may take a while.
    const int leaving = g_leaving.load();
    if (!cpp_exception && report_begins()) {
        qilin::finish_log(true);  // what was said before this comes before it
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
        begin_report();
        char line[MAX_PATH + 256];
        std::snprintf(line, sizeof line, "qilin: crashed: exception %08lX%s at %p (%s+0x%llX), thread %lu\n", static_cast<unsigned long>(code),
                      access, at, name, offset, static_cast<unsigned long>(GetCurrentThreadId()));
        say(line);
        char where[512];
        say({where, describe_fault(where, sizeof where, uintptr_t(at))});
        say(trouble_report());
        settle_file_work();   // a save the game was writing keeps its history's copy
        std::fflush(stdout);  // the log's last lines: the system ends the process without the C runtime's exit
        if (leaving >= 0) std::fputs(kClosing, stderr);
        if (code != EXCEPTION_STACK_OVERFLOW) say_calls(*e->ContextRecord);  // (no room for it then)
    }
    if (!cpp_exception && leaving >= 0) end_process(leaving);
    return g_runtime_filter ? g_runtime_filter(e) : EXCEPTION_CONTINUE_SEARCH;
}
#else
// Only what a signal handler may call: the line is put together by hand and
// written with write(). The signal's own handling is put back before
// returning, which runs the instruction again, and the system ends the program
// as it would have (with its core dump or crash report). Not SA_RESETHAND: a
// second thread falling meanwhile has to come here and wait.
void crashed(int sig, siginfo_t* info, void* context) {
    if (!report_begins()) {
        if (const int leaving = g_leaving.load(); leaving >= 0) end_process(leaving);
        signal(sig, SIG_DFL);
        return;
    }
    qilin::finish_log(true);  // what was said before this comes before it
    begin_report();
    char line[160];
    size_t n = 0;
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
         : sig == SIGTRAP ? " (hex, SIGTRAP: a check of the program's or the system's own)"
                         : " (hex)");
    text(" at host address ");
    hex(reinterpret_cast<unsigned long long>(info ? info->si_addr : nullptr), 16);
    text("\n");
    say({line, n});
    // The address above is the memory's (or the instruction's, for SIGILL
    // and SIGFPE); the code's, and the game's function, are what find it.
    char where[512];
    say({where, describe_fault(where, sizeof where, fault_pc(context))});
    say(trouble_report());
    if (g_leaving.load() < 0) qilin::keep_stop(line + 7, n - 8);  // (iPadOS: from "crashed", less the line's end)
    settle_file_work();  // a save the game was writing keeps its history's copy
    if (const int leaving = g_leaving.load(); leaving >= 0) {
        [[maybe_unused]] const ssize_t closing = write(2, kClosing, std::char_traits<char>::length(kClosing));
        end_process(leaving);
    }
    // guest_ram.cpp's handler calls this one for a fault outside guest
    // memory and returns: the default taken back here, so the fault, coming
    // again, ends the process instead of coming back here.
    signal(sig, SIG_DFL);
}

// std::abort, or a library's: the log's last lines first (the thread that
// writes them ends with the process), then a report, as for a crash. abort()
// ends it after this returns, but for a game that is closing: a driver's or
// the C library's own check failing in the tear-down loses nothing either
// (as crashed() has it).
void aborted(int) {
    qilin::finish_log(true);
    gave_up();
    if (const int leaving = g_leaving.load(); leaving >= 0) {
        [[maybe_unused]] const ssize_t closing = write(2, kClosing, std::char_traits<char>::length(kClosing));
        end_process(leaving);
    }
}
#endif

// An exception nobody caught (a std::filesystem error, no memory): what it
// says, before the program ends as it would have.
[[noreturn]] void terminated() {
    const bool first = report_begins();
    qilin::finish_log();
    if (first) begin_report();
    std::string what = "std::terminate was called";
    if (const std::exception_ptr e = std::current_exception()) {
        try {
            std::rethrow_exception(e);
        } catch (const std::bad_alloc&) {
            what = "stopped: the computer ran out of memory for the game: close other programs";
        } catch (const std::exception& x) {
            // (A file error names the file by its whole path.)
            what = "stopped by an exception nobody caught: " + log_text(x.what());
        } catch (...) {
            what = "stopped by an exception nobody caught";
        }
    }
    if (first) say("qilin: " + what + "\n"), say(trouble_report());
    g_told = true;
    if (first && g_leaving.load() < 0) qilin::keep_stop(what.data(), what.size());
    std::fflush(nullptr);
    settle_file_work();  // a save the game was writing keeps its history's copy
    if (const int leaving = g_leaving.load(); leaving >= 0) {
        std::fputs(kClosing, stderr);
        std::fflush(stderr);
        end_process(leaving);
    }
#if defined(_MSC_VER)
    std::signal(SIGABRT, SIG_DFL);  // (said already: not again by aborted())
#endif
    std::abort();
}

#if defined(_WIN32)
// Microsoft's runtime keeps std::set_terminate's handler for each thread by
// itself, so an exception nobody caught on any thread but the first ended the
// program without a word. Its std::terminate aborts, and that signal is the
// whole program's.
void aborted(int) {
#if defined(_MSC_VER)
    if (std::current_exception()) terminated();
#endif
    qilin::finish_log();
    gave_up();
    if (const int leaving = g_leaving.load(); leaving >= 0) {  // (as crashed() has it)
        std::fputs(kClosing, stderr);
        std::fflush(stderr);
        end_process(leaving);
    }
}

// What Microsoft's runtime calls for a bad argument to one of its functions
// (a file closed already, a size past a buffer) and for a pure virtual call.
// Unhandled, the first ended the program with nothing said (a fast fail, which
// no exception filter sees); the second said only that something had aborted.
[[noreturn]] void library_stop(std::string_view line) {
    qilin::finish_log();
    gave_up(line);
    const int leaving = g_leaving.load();
    if (leaving >= 0) {
        std::fputs(kClosing, stderr);
        std::fflush(stderr);
    }
    end_process(leaving >= 0 ? leaving : 3);
}
void bad_argument(const wchar_t*, const wchar_t*, const wchar_t*, unsigned, uintptr_t) {
    library_stop("qilin: crashed: an invalid argument to the C library (a closed or null file, or a size past a buffer)\n");
}
#if defined(_MSC_VER)
void pure_call() { library_stop("qilin: crashed: a pure virtual function was called (an object used while it was being made or destroyed)\n"); }
#endif
#endif

// The renderer's stops (fatal.hpp).
void before_stop() {
    const std::string_view report = trouble_report();
    std::fwrite(report.data(), 1, report.size(), stderr);
    settle_file_work();
    qilin::finish_log();
}

}  // namespace

void begin_leaving(int exit_code, bool watch) {
    int not_yet = -1;
    if (!g_leaving.compare_exchange_strong(not_yet, exit_code)) return;  // begun already: the first one's code holds
    kept_report::end_freeze();
#if defined(_WIN32)
    // SDL_Quit frees Vulkan's loader, and with it a driver whose device the
    // renderer left (gfx/renderer.cpp's destroy), under that driver's
    // threads: kept for as long as the process lasts.
    HMODULE loader = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN, L"vulkan-1.dll", &loader);
#endif
    if (!watch) return;
    // The GPU's last work, the pipelines still compiling and the driver's
    // tear-down take a second or so; a driver stuck in them left the game's
    // window on the screen, not responding, until the task manager.
    try { std::thread([exit_code] {
        std::this_thread::sleep_for(std::chrono::seconds(30));
        std::fprintf(stderr, "qilin: the graphics driver hadn't let the game go after 30 s\n%s", kClosing);
        std::fflush(stderr);
        std::fflush(stdout);
        end_process(exit_code);
    }).detach(); } catch (const std::system_error&) {  // no thread to be had: unwatched
    }
}

void announce_build(const char* title) {
    g_before_stop = before_stop;
    if (g_build_line_size) return;
    const int n = std::snprintf(g_build_line, sizeof g_build_line, "%s QilinRecomp %s (%s %s)", title, QILIN_VERSION, kBuildSystem,
                                kBuildProcessor);
    g_build_line_size = n > 0 ? std::min(size_t(n), sizeof g_build_line - 1) : 0;
#if defined(QILIN_IOS)
    // Said once, by platform::ios::start, after it has put stdout where it
    // stays (log.txt, or the console with QILIN_LOG=console).
#else
    // Each line to the log as it's said: into a file stdout is written 4 KB
    // at a time, and a game ended in the task manager (or by a driver that
    // took the process with it) lost the lines a report needs, the last.
#if defined(_WIN32)
    std::setvbuf(stdout, nullptr, _IONBF, 0);  // (line buffering is full buffering there)
#else
    std::setvbuf(stdout, nullptr, _IOLBF, BUFSIZ);
#endif
    std::printf("%s\n", g_build_line);
    std::fflush(stdout);
    say_build_line(stderr);
#endif
}

void report_crashes() {
    std::set_terminate(terminated);
    std::signal(SIGABRT, aborted);
#if defined(_WIN32)
    const LPTOP_LEVEL_EXCEPTION_FILTER before = SetUnhandledExceptionFilter(crashed);
    if (before != crashed) g_runtime_filter = before;
    _set_invalid_parameter_handler(bad_argument);
#if defined(_MSC_VER)
    _set_purecall_handler(pure_call);
#endif
#else
    struct sigaction action {};
    action.sa_sigaction = crashed;
    // On the thread's alternate stack (guard_thread_stack): a stack overflow
    // faults with no room left on the thread's own stack to run the handler.
    action.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigemptyset(&action.sa_mask);
    for (const int sig : {SIGSEGV, SIGBUS, SIGILL, SIGFPE}) sigaction(sig, &action, nullptr);
#if defined(__APPLE__) || defined(__aarch64__)
    sigaction(SIGTRAP, &action, nullptr);  // (how Apple's libraries and an ARM processor stop at a failed check)
#endif
    // Whoever read the output gone (a terminal's `| tee`): the line is lost, not the
    // game with its unsaved progress. libdbus sees to that only where it is connected.
    std::signal(SIGPIPE, SIG_IGN);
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
