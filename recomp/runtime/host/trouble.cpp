// What a report says besides the fault (trouble.hpp).
#include "trouble.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>

#include "guest.hpp"
#include "host.hpp"

namespace qilin::host {
namespace {

// Text into a caller's buffer with nothing a fault handler can't do.
struct Out {
    char* out;
    size_t size, n = 0;
    void text(std::string_view t) {
        const size_t take = std::min(t.size(), size - n);
        std::memcpy(out + n, t.data(), take);
        n += take;
    }
    void hex(uint32_t v) {
        char digits[8];
        for (int k = 0; k < 8; ++k) digits[k] = "0123456789ABCDEF"[(v >> (28 - 4 * k)) & 15u];
        text({digits, 8});
    }
    void number(uint64_t v) {
        char digits[20];
        size_t at = sizeof digits;
        do digits[--at] = char('0' + v % 10);
        while (v /= 10);
        text({digits + at, sizeof digits - at});
    }
};

struct Event {
    std::atomic<uint64_t> number{0};  // 1 for the first; 0 while it's written
    uint64_t frame = 0;
    uint32_t ms = 0;  // since the first event
    uint8_t length = 0;
    char text[104];
};
Event g_events[kEvents];
std::atomic<uint64_t> g_event_count{0};

// A word of RAM: anywhere else could fault again.
bool ram_word(const rt::Context& c, uint32_t a, uint32_t* v) {
    if (!c.mem || uint64_t(a) + 4 > std::min<uint64_t>(rt::g_ram_size, c.mem_size)) return false;
    std::memcpy(v, c.mem + a, 4);
    return true;
}

// Whether the bytes before `at` are a call instruction: E8 rel32, or FF /2
// with a register, a displacement or a table.
bool after_a_call(const rt::Context& c, uint32_t at) {
    uint8_t b[8];
    if (at < 8 || uint64_t(at) > std::min<uint64_t>(rt::g_ram_size, c.mem_size)) return false;
    std::memcpy(b, c.mem + at - 8, 8);
    if (b[3] == 0xE8) return true;
    for (const int length : {2, 3, 4, 6, 7})
        if (b[8 - length] == 0xFF && ((b[9 - length] >> 3) & 7) == 2) return true;
    return false;
}

}  // namespace

void note_event(std::string_view what, std::string_view detail) {
    static const auto start = std::chrono::steady_clock::now();
    const uint64_t number = g_event_count.fetch_add(1, std::memory_order_relaxed) + 1;
    Event& e = g_events[number % kEvents];
    e.number.store(0, std::memory_order_release);
    e.frame = frames_shown();
    e.ms = uint32_t(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count());
    Out o{e.text, sizeof e.text};
    o.text(what);
    if (!detail.empty()) o.text(" "), o.text(detail);
    e.length = uint8_t(o.n);
    e.number.store(number, std::memory_order_release);
}

size_t describe_run(char* out, size_t size) {
    Out o{out, size};
    o.text("  after "), o.number(frames_shown()), o.text(" frames");
    if (*last_disc_file()) o.text(", last disc file "), o.text(last_disc_file());
    if (const char* call = g_last_call.load(std::memory_order_relaxed)) o.text(", last call to the runtime "), o.text(call);
    if (t_thread_name) o.text(", on the thread \""), o.text(t_thread_name), o.text("\"");
    o.text("\n");
    if (*g_mods_in_use) o.text("  mods in use: "), o.text(g_mods_in_use), o.text("\n");
    return o.n;
}

size_t describe_calls(char* out, size_t size, const rt::Context& c, uint32_t esp, uint32_t base) {
    Out o{out, size};
    if (!g_guest_function_at) return 0;
    constexpr uint32_t kFar = 0x4000;  // a deep call's frames; older ones say little
    const uint64_t end = base > esp ? std::min<uint64_t>(base, uint64_t(esp) + kFar) : uint64_t(esp) + kFar;
    int found = 0;
    for (uint64_t a = esp & ~3u; a < end && found < 16; a += 4) {
        uint32_t v = 0;
        if (!ram_word(c, uint32_t(a), &v)) break;
        const uint32_t function = g_guest_function_at(v);
        if (!function || v == function || !after_a_call(c, v)) continue;
        if (!found++) o.text("  the game's calls, innermost first (from its stack: an old one may be among them):\n");
        o.text("    "), o.hex(v), o.text(" in "), o.hex(function), o.text("\n");
    }
    return o.n;
}

size_t describe_events(char* out, size_t size) {
    Out o{out, size};
    const uint64_t last = g_event_count.load(std::memory_order_acquire);
    if (!last) return 0;
    o.text("  the last events (seconds, frame):\n");
    for (uint64_t k = last > kEvents ? last - kEvents + 1 : 1; k <= last; ++k) {
        const Event& e = g_events[k % kEvents];
        if (e.number.load(std::memory_order_acquire) != k) continue;  // being written, or gone
        o.text("    "), o.number(e.ms / 1000), o.text("."), o.number(e.ms / 100 % 10), o.text(" "), o.number(e.frame), o.text(": ");
        o.text({e.text, std::min(size_t(e.length), sizeof e.text)}), o.text("\n");
    }
    return o.n;
}

std::string_view trouble_report() {
    static char text[8192];
    size_t n = describe_run(text, sizeof text);
    if (const rt::Context* c = current_context()) {
        uint32_t base = 0;
        if (c->fs_base) ram_word(*c, c->fs_base + 4, &base);  // the thread's StackBase (NT_TIB)
        n += describe_calls(text + n, sizeof text - n, *c, c->esp, base);
    }
    n += describe_events(text + n, sizeof text - n);
    return {text, n};
}

}  // namespace qilin::host
