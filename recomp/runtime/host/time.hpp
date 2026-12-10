// Arithmetic shared by NT waits and timers (sched.cpp). A guest interval is
// in 100 ns ticks: negative is relative to now, positive a system time (100
// ns since 1601, clock::system_time()'s). Every step saturates instead of
// overflowing, so INT64_MIN or a due time centuries away waits "for ever"
// rather than wrapping into the past.
#pragma once
#include <chrono>
#include <cstdint>

namespace qilin::host::time {

using Clock = std::chrono::steady_clock;

// Ticks from now until `due`, given the system time now; 0 if it's past.
inline uint64_t interval_ticks(int64_t due, uint64_t system_now) {
    if (due < 0) return uint64_t{0} - uint64_t(due);  // INT64_MIN too: 2^63
    return uint64_t(due) > system_now ? uint64_t(due) - system_now : 0;
}
inline uint64_t add(uint64_t at, uint64_t ticks) { return ticks > UINT64_MAX - at ? UINT64_MAX : at + ticks; }
// `now` plus `ticks`, the clock's last instant if that is past it.
inline Clock::time_point deadline(Clock::time_point now, uint64_t ticks) {
    if (ticks > uint64_t(INT64_MAX) / 100) return Clock::time_point::max();
    const auto delta = std::chrono::duration_cast<Clock::duration>(std::chrono::nanoseconds(int64_t(ticks * 100)));
    return now > Clock::time_point::max() - delta ? Clock::time_point::max() : now + delta;
}
// A periodic timer's next due time after it fired at `due`: its phase kept,
// but the expirations missed while the host stalled run together into one
// rather than firing back to back.
inline uint64_t next_period(uint64_t due, uint64_t period, uint64_t now) {
    if (!period || due > now) return due;
    return add(now, period - (now - due) % period);
}

}  // namespace qilin::host::time
