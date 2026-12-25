// The log on a thread of its own (log_thread.hpp).
//
// Every line used to be written by the thread that said it, and since stdout
// keeps nothing back (crash.cpp's announce_build: a game ended by force kept
// its last lines) Microsoft's runtime writes such a line a character at a
// time: 244 calls to the system for the sound log's, 7 to 60 ms on a busy
// computer, every 10 seconds, in one frame and under the sound's lock.
//
// The queue is the system's own pipe, so whatever writes to stdout or stderr
// goes through it, the graphics driver and SDL too, and a fault handler's
// plain write() as well; what is in it is safe from anything the game's
// threads do, a crash among them. The thread allocates nothing and takes no
// lock while it works: a crashed thread may hold any of them.
//
// Where stdout and stderr go to the same place (a phone's log.txt, a
// terminal, `> log.txt 2>&1`) they share one pipe, and their lines come out
// in the order they were said. Where they are two files, each has its own.
//
// Runtime code: no std::format.
#include "log_thread.hpp"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <future>
#include <memory>
#include <system_error>
#include <thread>

#include "fatal.hpp"
#include "threads.hpp"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <fcntl.h>
#include <io.h>
#else
#include <cerrno>
#include <ctime>

#include <fcntl.h>
#include <poll.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace qilin::host {
namespace {

enum class State : int { Off, On, Finishing };
std::atomic<State> g_state{State::Off};
std::atomic<bool> g_carrying{false};    // bytes out of a pipe and not yet where they go
std::atomic<uint32_t> g_carried{0};     // moves with every piece written
int g_slow_ms = 0;                      // QILIN_SLOW_LOG

void pause_ms(int ms) {
#if defined(_WIN32)
    Sleep(DWORD(ms));
#else
    timespec t{ms / 1000, long(ms % 1000) * 1'000'000};
    nanosleep(&t, nullptr);
#endif
}

// Until `ms` have gone by, whatever a pause really takes: asked for 1 ms,
// Windows may take 16. (Counted in pauses, three seconds were 47.) Not on the
// clock alone: the computer may have slept, or been too busy for the log's thread.
class Patience {
public:
    explicit Patience(uint64_t ms) : ms_(ms) {}
    bool left() const { return pauses_ < 100 || now() - began_ < ms_; }
    void pause() { pause_ms(1), ++pauses_; }
    void renew() { began_ = now(), pauses_ = 0; }

private:
    static uint64_t now() {  // (a fault handler may ask)
#if defined(_WIN32)
        return GetTickCount64();
#else
        timespec t{};
        clock_gettime(CLOCK_MONOTONIC, &t);
        return uint64_t(t.tv_sec) * 1000 + uint64_t(t.tv_nsec) / 1'000'000;
#endif
    }
    uint64_t ms_, began_ = now();
    int pauses_ = 0;
};

struct Pipe {
#if defined(_WIN32)
    HANDLE out = nullptr, to = nullptr;  // where the thread reads, and what it writes to
    OVERLAPPED asked{};
#else
    int out = -1, to = -1;
#endif
    bool gone = false;
};
Pipe g_pipes[2];
int g_pipe_count = 0;
int g_places[2] = {-1, -1};  // what stdout and stderr were, for finish: descriptors

char g_bytes[64 * 1024];  // the thread's alone

bool pipe_empty(const Pipe& p) {
#if defined(_WIN32)
    DWORD waiting = 0;
    return !PeekNamedPipe(p.out, nullptr, 0, nullptr, &waiting, nullptr) || waiting == 0;
#else
    pollfd look{p.out, POLLIN, 0};
    return poll(&look, 1, 0) <= 0 || !(look.revents & POLLIN);
#endif
}

// `n` bytes of g_bytes to where the pipe's go. A place that refuses them (a
// full disk, a reader gone) loses them, as it did when each line was written there.
void carry(const Pipe& p, size_t n) {
    if (g_slow_ms) pause_ms(g_slow_ms);
    for (size_t done = 0; done < n;) {
#if defined(_WIN32)
        DWORD written = 0;
        if (!WriteFile(p.to, g_bytes + done, DWORD(n - done), &written, nullptr) || !written) break;
#else
        const ssize_t written = write(p.to, g_bytes + done, n - done);
        if (written < 0 && errno == EINTR) continue;
        if (written < 0 && errno == EAGAIN) {  // a terminal another program made non-blocking
            pollfd room{p.to, POLLOUT, 0};
            poll(&room, 1, -1);
            continue;
        }
        if (written <= 0) break;
#endif
        done += size_t(written);
        g_carried.fetch_add(1);
    }
}

#if defined(_WIN32)
void run() {
    name_thread("log");
    for (;;) {
        HANDLE events[2];
        int waiting = 0;
        for (int k = 0; k < g_pipe_count; ++k) {
            Pipe& p = g_pipes[k];
            if (p.gone) continue;
            // A read of nothing ends when there is something: so g_carrying is
            // set before any byte leaves the pipe (settled()).
            if (!ReadFile(p.out, g_bytes, 0, nullptr, &p.asked) && GetLastError() != ERROR_IO_PENDING) {
                p.gone = true;
                continue;
            }
            events[waiting++] = p.asked.hEvent;
        }
        if (!waiting) return;
        WaitForMultipleObjects(DWORD(waiting), events, FALSE, INFINITE);
        for (int k = 0; k < g_pipe_count; ++k) {
            Pipe& p = g_pipes[k];
            if (p.gone) continue;
            DWORD none = 0;
            if (!GetOverlappedResult(p.out, &p.asked, &none, FALSE)) {
                if (GetLastError() == ERROR_IO_INCOMPLETE) CancelIo(p.out), GetOverlappedResult(p.out, &p.asked, &none, TRUE);
                else p.gone = true;
            }
            DWORD there = 0;
            while (!p.gone && PeekNamedPipe(p.out, nullptr, 0, nullptr, &there, nullptr) && there) {
                g_carrying.store(true);
                DWORD got = 0;
                const DWORD want = std::min<DWORD>(there, DWORD(sizeof g_bytes));
                const bool read = ReadFile(p.out, g_bytes, want, nullptr, &p.asked) || GetLastError() == ERROR_IO_PENDING;
                if (read && GetOverlappedResult(p.out, &p.asked, &got, TRUE)) carry(p, got);
                g_carrying.store(false);
                if (!read) p.gone = true;
            }
        }
    }
}

// Lines kept together by the C runtime (below) aren't kept for long.
void send_on() {
    name_thread("log, kept lines");
    for (;;) {
        Sleep(50);
        std::fflush(stdout);
        std::fflush(stderr);
    }
}

bool is_console(HANDLE h) {
    DWORD mode = 0;
    return GetConsoleMode(h, &mode) != 0;
}
bool same_place(HANDLE a, HANDLE b) {
    if (a == b) return true;
    const DWORD kind = GetFileType(a);
    if (kind != GetFileType(b)) return false;
    if (is_console(a) && is_console(b)) return true;
    if (kind == FILE_TYPE_DISK) {
        BY_HANDLE_FILE_INFORMATION x{}, y{};
        return GetFileInformationByHandle(a, &x) && GetFileInformationByHandle(b, &y) && x.dwVolumeSerialNumber == y.dwVolumeSerialNumber &&
               x.nFileIndexHigh == y.nFileIndexHigh && x.nFileIndexLow == y.nFileIndexLow;
    }
    using Compare = BOOL(WINAPI*)(HANDLE, HANDLE);  // (Windows 10)
    const HMODULE base = GetModuleHandleW(L"kernelbase.dll");
    const auto compare = base ? reinterpret_cast<Compare>(reinterpret_cast<void*>(GetProcAddress(base, "CompareObjectHandles"))) : nullptr;
    return compare && compare(a, b);
}

// `stream`'s descriptor made to name what `from` does. The system's own idea
// of the standard handles with it: guest_ram.cpp's fault handler writes there.
bool put_under(std::FILE* stream, int from) {
    const int fd = _fileno(stream);
    if (_dup2(from, fd) != 0) return false;
    SetStdHandle(stream == stdout ? STD_OUTPUT_HANDLE : STD_ERROR_HANDLE, reinterpret_cast<HANDLE>(_get_osfhandle(fd)));
    return true;
}

// One pipe for the `n` streams, which all go to the same place.
bool make_pipe(std::FILE* const* streams, int n, bool kept) {
    static int made = 0;
    Pipe& p = g_pipes[g_pipe_count];
    wchar_t name[64];
    swprintf_s(name, L"\\\\.\\pipe\\qilin-log-%lu-%d-%llu", GetCurrentProcessId(), made++, GetTickCount64());
    constexpr DWORD kRoom = 1u << 20;
    p.out = CreateNamedPipeW(name, PIPE_ACCESS_INBOUND | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
                             PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, 0, kRoom, 0, nullptr);
    if (p.out == INVALID_HANDLE_VALUE) return false;
    const HANDLE in = CreateFileW(name, GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    p.asked.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    const int mode = _setmode(_fileno(streams[0]), _O_TEXT);  // (how a line's end is written: asked by setting it)
    if (mode != -1) _setmode(_fileno(streams[0]), mode);
    const int fd = in == INVALID_HANDLE_VALUE || !p.asked.hEvent ? -1 : _open_osfhandle(intptr_t(in), mode == -1 ? _O_TEXT : mode);
    bool ok = fd >= 0;
    for (int k = 0; k < n && ok; ++k) {
        std::fflush(streams[k]);
        int& place = g_places[streams[k] == stdout ? 0 : 1];
        place = _dup(_fileno(streams[k]));
        ok = place >= 0 && put_under(streams[k], fd);
        if (ok && !k) p.to = reinterpret_cast<HANDLE>(_get_osfhandle(place));
    }
    if (fd >= 0) _close(fd);
    else if (in != INVALID_HANDLE_VALUE) CloseHandle(in);
    if (!ok) {
        for (int k = 0; k < n; ++k)
            if (const int place = g_places[streams[k] == stdout ? 0 : 1]; place >= 0) put_under(streams[k], place);
        CloseHandle(p.out);
        return false;
    }
    // Printed a character at a time into a pipe, a line is still hundreds of
    // calls: whole pieces instead, sent on by send_on. Not where the two
    // streams share a pipe that a program or a file is at the end of: kept
    // back, their lines would lose their order.
    if (kept)
        for (int k = 0; k < n; ++k) std::setvbuf(streams[k], nullptr, _IOFBF, 16 * 1024);
    ++g_pipe_count;
    return true;
}

bool make_pipes(bool& kept) {
    const auto place = [](std::FILE* f) {
        const int fd = _fileno(f);
        const HANDLE h = fd < 0 ? INVALID_HANDLE_VALUE : reinterpret_cast<HANDLE>(_get_osfhandle(fd));
        return h == INVALID_HANDLE_VALUE || h == reinterpret_cast<HANDLE>(intptr_t(-2)) ? nullptr : h;
    };
    const HANDLE out = place(stdout), err = place(stderr);  // (a program without a console may have neither)
    std::FILE* both[2] = {stdout, stderr};
    if (out && err && same_place(out, err)) return make_pipe(both, 2, kept = is_console(out));
    kept = true;
    const bool first = out && make_pipe(both, 1, true);
    const bool second = err && make_pipe(both + 1, 1, true);
    return first || second;
}
#else
void run() {
    name_thread("log");
    for (;;) {
        pollfd waiting[2];
        for (int k = 0; k < g_pipe_count; ++k) waiting[k] = {g_pipes[k].gone ? -1 : g_pipes[k].out, POLLIN, 0};
        if (poll(waiting, nfds_t(g_pipe_count), -1) < 0) {
            if (errno == EINTR) continue;
            return;
        }
        bool any = false;
        for (int k = 0; k < g_pipe_count; ++k) {
            Pipe& p = g_pipes[k];
            if (!p.gone && waiting[k].revents) {
                g_carrying.store(true);  // before a byte leaves the pipe: settled()
                const ssize_t got = read(p.out, g_bytes, sizeof g_bytes);
                if (got > 0) carry(p, size_t(got));
                else if (got == 0 || errno != EINTR) p.gone = true;  // every end to write to is closed (finish)
                g_carrying.store(false);
            }
            any = any || !p.gone;
        }
        if (!any) return;
    }
}

bool same_place(int a, int b) {
    struct stat x {}, y {};
    return fstat(a, &x) == 0 && fstat(b, &y) == 0 && x.st_dev == y.st_dev && x.st_ino == y.st_ino;
}

bool make_pipe(std::FILE* const* streams, int n) {
    Pipe& p = g_pipes[g_pipe_count];
    int ends[2];
    if (pipe(ends) != 0) return false;
    // A program started from here gets the pipe as its stdout, not the rest.
    fcntl(ends[0], F_SETFD, FD_CLOEXEC);
    fcntl(ends[1], F_SETFD, FD_CLOEXEC);
#if defined(F_SETPIPE_SZ)
    fcntl(ends[1], F_SETPIPE_SZ, 1 << 20);  // (refused, it stays 64 KB: some 200 lines)
#endif
    bool ok = true;
    for (int k = 0; k < n && ok; ++k) {
        std::fflush(streams[k]);
        int& place = g_places[streams[k] == stdout ? 0 : 1];
        place = fcntl(fileno(streams[k]), F_DUPFD_CLOEXEC, 3);
        ok = place >= 0 && dup2(ends[1], fileno(streams[k])) >= 0;
        if (ok && !k) p.to = place;
    }
    close(ends[1]);
    if (!ok) {
        for (int k = 0; k < n; ++k)
            if (const int place = g_places[streams[k] == stdout ? 0 : 1]; place >= 0) dup2(place, fileno(streams[k]));
        close(ends[0]);
        return false;
    }
    p.out = ends[0];
    ++g_pipe_count;
    return true;
}

bool make_pipes() {
    const bool out = fcntl(STDOUT_FILENO, F_GETFD) != -1, err = fcntl(STDERR_FILENO, F_GETFD) != -1;
    std::FILE* both[2] = {stdout, stderr};
    if (out && err && same_place(STDOUT_FILENO, STDERR_FILENO)) return make_pipe(both, 2);
    const bool first = out && make_pipe(both, 1);
    const bool second = err && make_pipe(both + 1, 1);
    return first || second;
}
#endif

// Until all that went into the pipes is where it goes; false once three
// seconds bring nothing further.
bool settled() {
    uint32_t seen = g_carried.load();
    for (Patience idle(3000); idle.left();) {
        // In this order: a byte is in its pipe, then g_carrying is set, then it is out of the pipe.
        bool empty = true;
        for (int k = 0; k < g_pipe_count; ++k) empty = empty && pipe_empty(g_pipes[k]);
        if (empty && !g_carrying.load()) return true;
        idle.pause();
        if (const uint32_t now = g_carried.load(); now != seen) seen = now, idle.renew();
    }
    return false;
}

void finish(bool in_handler) {
#if defined(_WIN32)
    in_handler = false;  // its fault handlers may print, and lines kept together have no other way out
#endif
    if (!in_handler) std::fflush(stdout), std::fflush(stderr);
    State on = State::On;
    if (!g_state.compare_exchange_strong(on, State::Finishing)) {
        for (Patience other(3000); other.left() && g_state.load() == State::Finishing;) other.pause();  // another thread is at it
        return;
    }
    if (settled()) {
        for (int k = 0; k < 2; ++k) {
            if (g_places[k] < 0) continue;
#if defined(_WIN32)
            std::FILE* const stream = k ? stderr : stdout;
            put_under(stream, g_places[k]);
            std::setvbuf(stream, nullptr, _IONBF, 0);  // each line at once again
#else
            dup2(g_places[k], k ? STDERR_FILENO : STDOUT_FILENO);
#endif
        }
        settled();  // what another thread said meanwhile
    }
    g_state.store(State::Off);
}

}  // namespace

bool start_log_thread() {
    const char* const wanted = std::getenv("QILIN_LOG_THREAD");
    if ((wanted && std::strcmp(wanted, "0") == 0) || g_pipe_count) return false;
    if (const char* const slow = std::getenv("QILIN_SLOW_LOG")) g_slow_ms = std::clamp(std::atoi(slow), 0, 1000);
    // The thread first, waiting for the word: with the pipes made and none to
    // be had, nobody would empty them. Without it each line is written where it's said.
    auto word = std::make_shared<std::promise<bool>>();
    try {
        std::thread([made = word->get_future().share()] {
            if (made.get()) run();
        }).detach();
    } catch (const std::system_error&) {
        return false;
    }
#if defined(_WIN32)
    bool kept = false;
    const bool made = make_pipes(kept);
#else
    const bool made = make_pipes();
#endif
    word->set_value(made);
    if (!made) return false;
#if defined(_WIN32)
    if (kept) try {
        std::thread(send_on).detach();
    } catch (const std::system_error&) {  // (then none are kept together)
        std::setvbuf(stdout, nullptr, _IONBF, 0);
        std::setvbuf(stderr, nullptr, _IONBF, 0);
    }
#endif
    g_state.store(State::On);
    g_finish_log = finish;
    std::atexit([] { qilin::finish_log(); });
    return true;
}

}  // namespace qilin::host
