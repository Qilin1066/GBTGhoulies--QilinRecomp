// The Xbox's time-stamp counter, from the host's clock: what lifted `rdtsc`
// reads (XAPI's QueryPerformanceCounter, the engine's timers).
#include <atomic>
#include <chrono>
#include <mutex>

#include "clock.hpp"
#include "host.hpp"

namespace qilin::host {

namespace {
constexpr uint64_t kTscHz = 733333333;  // the console's processor clock
// The pauses: readers (every rdtsc) take the lock only while one is under way.
std::mutex g_lock;
std::atomic<bool> g_paused{false};
std::atomic<int64_t> g_skipped{0};        // ns the game stood still under the menu, pauses ended
clock::Clock::time_point g_paused_since;  // the pause under way (under the lock)
}  // namespace

void game_clock_pause(bool on) {
    std::lock_guard lk(g_lock);
    if (on == g_paused.load(std::memory_order_relaxed)) return;
    const auto t = clock::now();
    if (on) g_paused_since = t;
    else g_skipped.fetch_add(std::chrono::duration_cast<std::chrono::nanoseconds>(t - g_paused_since).count(), std::memory_order_relaxed);
    g_paused.store(on, std::memory_order_release);
}

std::chrono::nanoseconds game_clock_stopped(clock::Clock::time_point now) {
    if (!g_paused.load(std::memory_order_acquire)) return std::chrono::nanoseconds(g_skipped.load(std::memory_order_relaxed));
    std::lock_guard lk(g_lock);
    int64_t ns = g_skipped.load(std::memory_order_relaxed);
    if (g_paused.load(std::memory_order_relaxed) && now > g_paused_since)
        ns += std::chrono::duration_cast<std::chrono::nanoseconds>(now - g_paused_since).count();
    return std::chrono::nanoseconds(ns);
}

uint64_t tsc_now(std::chrono::nanoseconds work) {
    static const auto start = clock::now();
    // Establish the epoch before charging the first virtual counter read.
    if (work.count()) clock::spend(work);
    const auto t = clock::now();
    const uint64_t ns = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(t - start - game_clock_stopped(t)).count());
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
