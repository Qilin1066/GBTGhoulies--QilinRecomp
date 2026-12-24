// The Xbox's time-stamp counter, from the host's clock: what lifted `rdtsc`
// reads (XAPI's QueryPerformanceCounter, the engine's timers).
#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>
#if defined(__linux__)
#include <time.h>
#endif

#include "clock.hpp"
#include "host.hpp"

namespace qilin::host {

namespace {
constexpr uint64_t kTscHz = 733333333;  // the console's processor clock
// Pause transitions and effective counter readings share one clock snapshot.
std::mutex g_lock;
std::atomic<bool> g_paused{false};
std::atomic<int64_t> g_skipped{0};        // ns the game stood still under the menu, pauses ended
clock::Clock::time_point g_paused_since;  // the pause under way (under the lock)

// The computer asleep: Windows' and macOS's steady clocks count that time, so
// a game left running overnight woke to counters hours on (its vblank callback
// ran for every vblank of the night in one go, a movie ran to its end). The
// scheduler's clock thread looks each millisecond (game_clock_look): a gap
// this long between its looks is the computer's, not the game's, and is left
// out as the menu's time is. The sound leaves out the same (skip_sleep_locked).
constexpr int64_t kAsleep = 5'000'000'000;
// What a gap still counts for: more than the clock thread is ever late by, so
// no reader finds the time before one it read just ahead of the sleep.
constexpr int64_t kKept = 50'000'000;
std::atomic<int64_t> g_looked{0};  // the last look, ns on the clock; 0: none yet (or virtual time)
std::atomic<int64_t> g_slept{0};   // ns left out for sleep (in g_skipped too)
int64_t g_away = 0;                // ns asleep or left (game_left), in a pause too (under the lock, as the next)
int64_t g_left_since = 0;          // another app in front since then, ns on the clock; 0: none

// The sleeps themselves, for what is to happen after one (times_slept): how
// many, and when the last was over. Linux's and Android's steady clock stands
// still meanwhile, so there it is another clock of the system's that tells
// (boot_clock_ahead), and a gap between two looks is only a process held up.
#if defined(__linux__)
constexpr bool kSteadyRunsOn = false;
#else
constexpr bool kSteadyRunsOn = true;
#endif
std::atomic<uint32_t> g_sleeps{0};
std::atomic<int64_t> g_woke{0};     // ns on the clock; 0: never
std::atomic<int64_t> g_ahead{-1};   // boot_clock_ahead at the last look; -1: none yet
void note_sleep_locked(int64_t now) {
    if (g_left_since) return;  // (a phone's app out of the front: not the computer's sleep to the player)
    g_woke.store(now, std::memory_order_relaxed);
    g_sleeps.fetch_add(1, std::memory_order_release);
}

int64_t ns_of(clock::Clock::time_point t) {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(t.time_since_epoch()).count();
}
// Whether `now` is past a gap no one has taken off yet. Every reader asks,
// since one of them may be the first to run once the computer is awake.
bool gap_open(int64_t now) {
    const int64_t last = g_looked.load(std::memory_order_acquire);
    return last && now - last > kAsleep;
}
// Takes the gap off, under the lock. In a pause only the look moves on: the
// pause leaves its whole time out as it ends.
void close_gap_locked(int64_t now) {
    int64_t last = g_looked.load(std::memory_order_relaxed);
    while (last && now - last > kAsleep) {
        if (!g_looked.compare_exchange_weak(last, now, std::memory_order_acq_rel)) continue;
        if (!g_left_since) g_away += now - last - kKept;  // (else in the time it was left)
        if constexpr (kSteadyRunsOn) note_sleep_locked(now);
        if (!g_paused.load(std::memory_order_relaxed)) {
            g_slept.fetch_add(now - last - kKept, std::memory_order_relaxed);
            g_skipped.fetch_add(now - last - kKept, std::memory_order_relaxed);
        }
        return;
    }
}
void close_gap(clock::Clock::time_point now) {
    if (!gap_open(ns_of(now))) return;
    const std::lock_guard lock(g_lock);
    close_gap_locked(ns_of(now));
}

clock::Clock::time_point game_time() {
    const auto as_duration = [](int64_t ns) {
        return std::chrono::duration_cast<clock::Clock::duration>(std::chrono::nanoseconds(ns));
    };
    const auto skipped = g_skipped.load(std::memory_order_relaxed);
    if (!g_paused.load(std::memory_order_acquire)) {
        const auto now = clock::now();
        // Both checks are needed: a complete pause can occur between clock reads.
        if (!gap_open(ns_of(now)) && !g_paused.load(std::memory_order_acquire) && skipped == g_skipped.load(std::memory_order_relaxed))
            return now - as_duration(skipped);
    }
    const std::lock_guard lock(g_lock);
    auto now = clock::now();
    close_gap_locked(ns_of(now));
    if (g_paused.load(std::memory_order_relaxed)) now = g_paused_since;
    return now - as_duration(g_skipped.load(std::memory_order_relaxed));
}
}  // namespace

void game_clock_pause(bool on) {
    std::lock_guard lk(g_lock);
    if (on == g_paused.load(std::memory_order_relaxed)) return;
    const auto t = clock::now();
    close_gap_locked(ns_of(t));  // (before a pause begins: a sleep already over isn't in it)
    if (on) g_paused_since = t;
    else g_skipped.fetch_add(std::chrono::duration_cast<std::chrono::nanoseconds>(t - g_paused_since).count(), std::memory_order_relaxed);
    g_paused.store(on, std::memory_order_release);
}

bool game_clock_paused() { return g_paused.load(std::memory_order_relaxed); }

std::chrono::nanoseconds boot_clock_ahead() {
#if defined(__linux__)
    const auto read = [](clockid_t id) {
        timespec t{};
        clock_gettime(id, &t);
        return int64_t(t.tv_sec) * 1000000000 + t.tv_nsec;
    };
    const int64_t steady = read(CLOCK_MONOTONIC);
    return std::chrono::nanoseconds(std::max<int64_t>(read(CLOCK_BOOTTIME) - steady, 0));
#else
    return std::chrono::nanoseconds(0);
#endif
}

void game_clock_look(clock::Clock::time_point now, std::chrono::nanoseconds boot_ahead) {
    if (clock::is_virtual()) return;
    close_gap(now);
    // (Another reader may have moved the look on past `now` meanwhile: kept.)
    int64_t last = g_looked.load(std::memory_order_relaxed);
    if (last < ns_of(now)) g_looked.compare_exchange_strong(last, ns_of(now), std::memory_order_acq_rel);
    // (A second: more than lies between the readings of the two clocks.)
    if (const int64_t before = g_ahead.exchange(boot_ahead.count(), std::memory_order_relaxed); before >= 0 && boot_ahead.count() - before > 1'000'000'000) {
        const std::lock_guard lock(g_lock);
        note_sleep_locked(ns_of(now));
    }
}

std::chrono::nanoseconds game_clock_slept(clock::Clock::time_point now) {
    close_gap(now);
    return std::chrono::nanoseconds(g_slept.load(std::memory_order_relaxed));
}

uint32_t times_slept(clock::Clock::time_point now) {
    close_gap(now);
    return g_sleeps.load(std::memory_order_acquire);
}

bool woke_lately(clock::Clock::time_point now) {
    const int64_t woke = g_woke.load(std::memory_order_relaxed);
    return woke && ns_of(now) - woke < 60'000'000'000;
}

void game_left(bool on) {
    const std::lock_guard lock(g_lock);
    if (on == (g_left_since != 0)) return;
    const int64_t now = ns_of(clock::now());
    close_gap_locked(now);
    if (!on) g_away += now - g_left_since;
    g_left_since = on ? now : 0;
}

std::chrono::nanoseconds game_clock_away(clock::Clock::time_point now) {
    const std::lock_guard lock(g_lock);
    close_gap_locked(ns_of(now));
    return std::chrono::nanoseconds(g_away + (g_left_since ? std::max<int64_t>(ns_of(now) - g_left_since, 0) : 0));
}

std::chrono::nanoseconds game_clock_stopped(clock::Clock::time_point now) {
    close_gap(now);
    if (!g_paused.load(std::memory_order_acquire)) return std::chrono::nanoseconds(g_skipped.load(std::memory_order_relaxed));
    std::lock_guard lk(g_lock);
    int64_t ns = g_skipped.load(std::memory_order_relaxed);
    if (g_paused.load(std::memory_order_relaxed) && now > g_paused_since)
        ns += std::chrono::duration_cast<std::chrono::nanoseconds>(now - g_paused_since).count();
    return std::chrono::nanoseconds(ns);
}

uint64_t tsc_now(std::chrono::nanoseconds work) {
    // Start in game time, so a pause before the first read cannot underflow the counter.
    static const auto start = game_time();
    if (work.count()) clock::spend(work);
    const uint64_t ns = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(game_time() - start).count());
    return ns / 1000000000u * kTscHz + ns % 1000000000u * kTscHz / 1000000000u;
}

}  // namespace qilin::host

namespace qilin::rt {
// With virtual time each read is a little work, so a loop timing itself by
// the counter (XAPI's calibration against QueryPerformanceCounter) ends.
uint64_t rdtsc(uint32_t) {
    return host::tsc_now(host::clock::kRdtscCost);
}
}  // namespace qilin::rt
