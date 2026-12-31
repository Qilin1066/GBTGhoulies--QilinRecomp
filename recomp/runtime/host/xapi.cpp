// Native replacements for the few XAPI functions that can't be lifted, by
// their address in this XBE (the rest of XAPI is lifted; qilin lift's
// kNative list says why each of these isn't). Each documents what it
// replaces; the XAPI originals were identified from their disassembly.
#include <cstdio>
#include <string>

#include "clock.hpp"
#include "host.hpp"

namespace qilin::host {
namespace {

// BOOL QueryPerformanceCounter(LARGE_INTEGER*) at 0x14C29C: XAPI reads rdtsc,
// the time-stamp counter (tsc.cpp: host time scaled to the Xbox's 733 MHz,
// less the time the game stood still under the settings menu; with virtual
// time, each read is a little work).
void query_performance_counter(rt::Context& c) {
    idle(c);
    const uint64_t ticks = tsc_now(clock::kRdtscCost);
    const rt::Mem m{c.mem, c.mem_size};
    const uint32_t out = arg(c, 0);
    rt::st32(m, out, uint32_t(ticks), 0);
    rt::st32(m, out + 4, uint32_t(ticks >> 32), 0);
    ret(c, 1, 4);
}

// VOID OutputDebugStringA(LPCSTR) at 0x14B924: XAPI hands the string to the
// kernel debugger (int 0x2D, BREAKPOINT_PRINT). The runtime prints it.
void output_debug_string_a(rt::Context& c) {
    const rt::Mem m{c.mem, c.mem_size};
    std::string text;
    for (uint32_t a = arg(c, 0); a && text.size() < 4096; ++a) {
        const char ch = char(rt::ld8(m, a, 0));
        if (!ch) break;
        text += ch;
    }
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.pop_back();
    std::fprintf(stderr, "[guest] %s\n", text.c_str());
    note_guest_message(text);
    ret(c, c.eax, 4);
}

// Bink's probe caches the CPU's MMX support (negative until probed).
// The Xbox's Pentium III has MMX. Bink's switch also honors flag 0x40000.
void bink_mmx_probe(rt::Context& c) {
    const rt::Mem m{c.mem, c.mem_size};
    const uint32_t cache = build_address("Bink MMX cache");
    uint32_t has = rt::ld32(m, cache, 0);
    if (int32_t(has) < 0) {
        has = 1;
        rt::st32(m, cache, has, 0);
    }
    rt::st32(m, build_address("Bink MMX switch"), has && !(arg(c, 0) & 0x40000u) ? 1u : 0u, 0);
    ret(c, has, 0);
}

}  // namespace

void register_xapi() {
    register_hle(build_address("Bink MMX probe"), "Bink's MMX probe", bink_mmx_probe);
    register_hle(build_address("QueryPerformanceCounter"), "QueryPerformanceCounter", query_performance_counter);
    register_hle(build_address("OutputDebugStringA"), "OutputDebugStringA", output_debug_string_a);
}

}  // namespace qilin::host
