// The runtime's clock (see clock.hpp).
#include "clock.hpp"

#include <algorithm>
#include <atomic>
#include <limits>

namespace qilin::host::clock {

namespace {
std::atomic<bool> g_virtual{false};
std::atomic<uint32_t> g_rate{0};
std::atomic<int64_t> g_ns{0};  // virtual time: nanoseconds since it began
std::atomic<int64_t> g_ahead{0};  // the host's clock: moved on by so many (leap)
const Clock::time_point g_base = Clock::now();
using Nanoseconds = std::chrono::nanoseconds;
const int64_t kVirtualLimit = std::numeric_limits<int64_t>::max() -
                              std::max<int64_t>(0, std::chrono::duration_cast<Nanoseconds>(g_base.time_since_epoch()).count());
const Clock::time_point kLatestVirtualTime = g_base + std::chrono::duration_cast<Clock::duration>(Nanoseconds(kVirtualLimit));
// 2001-11-15 00:00 UTC in 100 ns since 1601.
constexpr int64_t kVirtualStart = 116444736000000000LL + 1005782400LL * 10000000;
}  // namespace

void use_virtual(uint32_t rate) { g_rate.store(rate), g_virtual.store(true); }
bool is_virtual() { return g_virtual.load(std::memory_order_relaxed); }
uint32_t virtual_rate() { return g_rate.load(std::memory_order_relaxed); }
bool is_virtual_console() { return is_virtual() && !virtual_rate(); }

Clock::time_point now() {
    if (!is_virtual()) return Clock::now() + std::chrono::duration_cast<Clock::duration>(ahead());
    return g_base + std::chrono::duration_cast<Clock::duration>(std::chrono::nanoseconds(g_ns.load(std::memory_order_relaxed)));
}

void leap(std::chrono::nanoseconds d) {
    if (!is_virtual() && d.count() > 0) g_ahead.fetch_add(d.count(), std::memory_order_relaxed);
}
std::chrono::nanoseconds ahead() { return std::chrono::nanoseconds(g_ahead.load(std::memory_order_relaxed)); }

void advance_to(Clock::time_point t) {
    if (!is_virtual() || t <= g_base) return;
    const int64_t ns = t >= kLatestVirtualTime ? kVirtualLimit : std::chrono::duration_cast<Nanoseconds>(t - g_base).count();
    int64_t cur = g_ns.load(std::memory_order_relaxed);
    while (ns > cur && !g_ns.compare_exchange_weak(cur, ns, std::memory_order_relaxed)) {
    }
}

void spend(std::chrono::nanoseconds d) {
    if (!is_virtual() || d.count() <= 0) return;
    int64_t cur = g_ns.load(std::memory_order_relaxed);
    while (cur < kVirtualLimit) {
        const int64_t next = cur + std::min<int64_t>(d.count(), kVirtualLimit - cur);
        if (g_ns.compare_exchange_weak(cur, next, std::memory_order_relaxed)) break;
    }
}

int64_t system_time() {
    if (is_virtual()) return kVirtualStart + g_ns.load(std::memory_order_relaxed) / 100;
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::system_clock::now().time_since_epoch()).count() / 100 +
           116444736000000000LL;
}

}  // namespace qilin::host::clock
